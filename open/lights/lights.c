/*
 * lights HAL for the Ctyon CT07 (MT6737T, MT6328 PMIC).
 *
 * Behaviour-compatible replacement for the stock lights.mt6737t.so.  See
 * SPEC.md in this directory for the interface contract and for the evidence
 * behind every value written here.
 *
 * The module talks to the kernel through the leds-mt65xx class devices:
 *   /sys/class/leds/lcd-backlight/brightness      (led_mode 5, CUST_BLS_PWM)
 *   /sys/class/leds/keyboard-backlight/brightness (led_mode 3, PMIC/ISINK1)
 *   /sys/class/leds/button-backlight/brightness   (led_mode 3, PMIC/ISINK2)
 *   /sys/class/leds/{red,green,blue}/{brightness,trigger,delay_on,delay_off}
 * On this board red/green/blue/jogball are not registered by the kernel
 * (led_mode 0 = MT65XX_LED_MODE_NONE in the DTS), so those writes fail with
 * -ENOENT and the framework ignores the result.  The code is kept because the
 * framework does call the battery/notification/attention lights and because a
 * DTS change can make the LEDs appear.
 *
 * The three nodes that do exist are not writable as device-ct07 stands today:
 * the LED core creates every attribute 0644 root:root and the module is loaded
 * by a process running as uid system (android.hardware.light@2.0-service), so
 * the open() fails with EACCES until init chowns the brightness nodes - see
 * SPEC.md 5.2 and patches/0001-led-permissions.patch.  The blob gets the same
 * EACCES; this is a device-tree gap, not a difference between the two modules.
 */

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <hardware/hardware.h>
#include <hardware/lights.h>

#define LOG_TAG "lights"
#include <log/log.h>

static char const *const LCD_FILE       = "/sys/class/leds/lcd-backlight/brightness";
static char const *const KEYBOARD_FILE  = "/sys/class/leds/keyboard-backlight/brightness";
static char const *const BUTTON_FILE    = "/sys/class/leds/button-backlight/brightness";
static char const *const TRACKBALL_FILE = "/sys/class/leds/jogball-backlight/brightness";

static char const *const RED_LED_FILE         = "/sys/class/leds/red/brightness";
static char const *const RED_TRIGGER_FILE     = "/sys/class/leds/red/trigger";
static char const *const RED_DELAY_ON_FILE    = "/sys/class/leds/red/delay_on";
static char const *const RED_DELAY_OFF_FILE   = "/sys/class/leds/red/delay_off";

static char const *const GREEN_LED_FILE       = "/sys/class/leds/green/brightness";
static char const *const GREEN_TRIGGER_FILE   = "/sys/class/leds/green/trigger";
static char const *const GREEN_DELAY_ON_FILE  = "/sys/class/leds/green/delay_on";
static char const *const GREEN_DELAY_OFF_FILE = "/sys/class/leds/green/delay_off";

static char const *const BLUE_LED_FILE        = "/sys/class/leds/blue/brightness";
static char const *const BLUE_TRIGGER_FILE    = "/sys/class/leds/blue/trigger";
static char const *const BLUE_DELAY_ON_FILE   = "/sys/class/leds/blue/delay_on";
static char const *const BLUE_DELAY_OFF_FILE  = "/sys/class/leds/blue/delay_off";

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_once_t  g_once = PTHREAD_ONCE_INIT;

/* Set when /sys/class/leds/jogball-backlight/brightness exists.  The MT6735
 * leds driver only registers that node for a DTS entry with a non-zero
 * led_mode; CT07 has none, so this stays 0 and set_trackball() is unreachable. */
static int g_trackball_exists;
/* Level the attention light last asked for (its flashOnMS), read by the
 * trackball helper. */
static int g_attention_ms;
/* Last LCD brightness written, read by the trackball helper.  The stock module
 * initialises this to 0xff000000; no path on CT07 reads it before the first
 * set_light_backlight() overwrites it. */
static int g_backlight = (int)0xff000000u;
/* Last colour pushed to the buttons light.  Written, never read; kept for
 * parity with the blob. */
static int g_button_color;
/* Last level (0 off, 1 blink, 2 steady) pushed to each indicator LED. */
static int g_level_red, g_level_green, g_level_blue;
/* Last battery / notification requests. */
static struct light_state_t g_battery_state;
static struct light_state_t g_notification_state;

static int set_led_state(struct light_state_t const *state);

static int write_int(char const *path, int value)
{
    char buffer[20];
    int fd = open(path, O_RDWR);
    int bytes, amt;

    ALOGD("write_int open fd=%d\n", fd);
    if (fd < 0)
        return -errno;

    bytes = snprintf(buffer, sizeof(buffer), "%d\n", value);
    amt = write(fd, buffer, bytes);
    close(fd);

    return amt == -1 ? -errno : 0;
}

static int write_string(char const *path, char const *value)
{
    char buffer[20];
    int fd = open(path, O_WRONLY);
    int bytes, amt;

    if (fd < 0)
        return -errno;

    bytes = snprintf(buffer, sizeof(buffer), "%s", value);
    amt = write(fd, buffer, bytes);
    close(fd);

    return amt == -1 ? -errno : 0;
}

/* Sleep for `ms`, retrying on EINTR like the stock module. */
static void led_wait_delay(unsigned int ms)
{
    struct timespec ts;

    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR)
        ;
}

/*
 * Blink through the hardware timer trigger: brightness 0, trigger "timer",
 * then delay_off and delay_on.  The leds driver creates the delay attributes
 * just after the trigger changes, so probe for up to 55 ms first.
 *
 * settle_ms is the pause between switching brightness off and re-programming
 * the trigger.  The stock module waits 300 ms for the red LED and not at all
 * for green or blue (blob 0x1244 versus 0x1368 and 0x1484); the asymmetry is
 * kept because it is observable in the timing of the sysfs writes.
 */
static void led_blink(char const *led_file, char const *trigger_file,
                      char const *delay_on_file, char const *delay_off_file,
                      char const *missing_msg, int settle_ms, int on_ms,
                      int off_ms)
{
    int tries;

    write_int(led_file, 0);
    if (settle_ms)
        led_wait_delay((unsigned int)settle_ms);
    write_string(trigger_file, "timer");

    for (tries = 11; tries; tries--) {
        if (access(delay_off_file, F_OK) == 0 &&
            access(delay_off_file, R_OK | W_OK) == 0)
            break;
        if (tries == 1)
            break;
        ALOGD("%s", missing_msg);
        led_wait_delay(5);
    }

    write_int(delay_off_file, off_ms);
    write_int(delay_on_file, on_ms);
}

/*
 * level 0 = off, 1 = blink, 2 = steady at full brightness.  A level that was
 * already pushed to that LED is not sent again.
 */
static int set_led(char const *led_file, char const *trigger_file,
                   char const *delay_on_file, char const *delay_off_file,
                   char const *missing_msg, char const *blink_name,
                   int *last_level, int settle_ms, int value, int on_ms,
                   int off_ms)
{
    int level = value ? ((on_ms == 0 || off_ms == 0) ? 2 : 1) : 0;

    if (level == *last_level)
        return -1;

    /* The log carries the requested value, not the 0/1/2 classification. */
    ALOGD("%s level=%d, onMS=%d, offMS=%d\n", blink_name, value, on_ms, off_ms);

    if (level == 1) {
        led_blink(led_file, trigger_file, delay_on_file, delay_off_file,
                  missing_msg, settle_ms, on_ms, off_ms);
    } else if (level == 2) {
        write_string(trigger_file, "none");
        write_int(led_file, 0xff);
    } else {
        write_int(led_file, 0);
    }

    *last_level = level;
    return 0;
}

static int set_led_red(int value, int on_ms, int off_ms)
{
    return set_led(RED_LED_FILE, RED_TRIGGER_FILE, RED_DELAY_ON_FILE,
                   RED_DELAY_OFF_FILE,
                   "RED_DELAY_OFF_FILE doesn't exist or cannot write!!\n",
                   "blink_red,", &g_level_red, 300, value, on_ms, off_ms);
}

static int set_led_green(int value, int on_ms, int off_ms)
{
    return set_led(GREEN_LED_FILE, GREEN_TRIGGER_FILE, GREEN_DELAY_ON_FILE,
                   GREEN_DELAY_OFF_FILE,
                   "GREEN_DELAY_OFF_FILE doesn't exist or cannot write!!\n",
                   "blink_green,", &g_level_green, 0, value, on_ms, off_ms);
}

static int set_led_blue(int value, int on_ms, int off_ms)
{
    return set_led(BLUE_LED_FILE, BLUE_TRIGGER_FILE, BLUE_DELAY_ON_FILE,
                   BLUE_DELAY_OFF_FILE,
                   "BLUE_DELAY_OFF_FILE doesn't exist or cannot write!!\n",
                   "blink_blue,", &g_level_blue, 0, value, on_ms, off_ms);
}

/*
 * One logical colour request, one physical LED: red beats green beats blue.
 * A zero alpha byte switches every LED off whatever the RGB content is.
 */
static int set_led_state(struct light_state_t const *state)
{
    unsigned int color = state->color;
    unsigned int red = 0, green = 0, blue = 0;
    int on_ms = 0, off_ms = 0;

    if (state->flashMode == LIGHT_FLASH_TIMED) {
        on_ms = (int)state->flashOnMS;
        off_ms = (int)state->flashOffMS;
    }

    ALOGD("set_led_state colorRGB=%08X, onMS=%d, offMS=%d\n",
          color, on_ms, off_ms);

    /* Zero alpha means "no LED" even if the RGB bytes are set. */
    if (color >> 24) {
        red = (color >> 16) & 0xff;
        green = (color >> 8) & 0xff;
        blue = color & 0xff;
    }

    if (red) {
        set_led_green(0, 0, 0);
        set_led_blue(0, 0, 0);
        set_led_red(red, on_ms, off_ms);
    } else if (green) {
        set_led_red(0, 0, 0);
        set_led_blue(0, 0, 0);
        set_led_green(green, on_ms, off_ms);
    } else if (blue) {
        set_led_red(0, 0, 0);
        set_led_green(0, 0, 0);
        set_led_blue(blue, on_ms, off_ms);
    } else {
        set_led_red(0, 0, 0);
        set_led_green(0, 0, 0);
        set_led_blue(0, 0, 0);
    }

    return 0;
}

/*
 * Jogball backlight.  Only reachable on a board that registers
 * /sys/class/leds/jogball-backlight; CT07 does not.  The literal 7 is the
 * blob's maximum-level comparison, see SPEC.md section 7.
 */
static int set_trackball(void)
{
    if (g_attention_ms == 7) {
        if (g_backlight)
            g_attention_ms = 0;
    } else if (g_attention_ms == -1) {
        return 0;
    }

    return write_int(TRACKBALL_FILE, g_attention_ms);
}

/*
 * A battery indicator colour wins over the notification colour.  Otherwise the
 * notification state is pushed and then the (empty) battery state is pushed
 * after it, which switches the LEDs off again.  Both calls are in the stock
 * module and are kept: SPEC.md section 6.
 */
static int update_battery_led(void)
{
    if (g_battery_state.color & 0x00ffffff) {
        ALOGD("Allen:1\n");
    } else {
        ALOGD("Allen:2\n");
        set_led_state(&g_notification_state);
    }

    return set_led_state(&g_battery_state);
}

static int set_light_backlight(struct light_device_t *dev,
                               struct light_state_t const *state)
{
    unsigned int color = state->color;
    int brightness = ((77 * ((color >> 16) & 0xff)) +
                      (150 * ((color >> 8) & 0xff)) +
                      (29 * (color & 0xff))) >> 8;
    int err;

    (void)dev;

    pthread_mutex_lock(&g_lock);
    g_backlight = brightness;
    err = write_int(LCD_FILE, brightness);
    if (g_trackball_exists)
        err = set_trackball();
    pthread_mutex_unlock(&g_lock);

    return err;
}

static int set_light_keyboard(struct light_device_t *dev,
                              struct light_state_t const *state)
{
    int onoff = (state->color & 0x00ffffff) ? 0xff : 0;
    int err;

    (void)dev;

    pthread_mutex_lock(&g_lock);
    err = write_int(KEYBOARD_FILE, onoff);
    pthread_mutex_unlock(&g_lock);

    return err;
}

static int set_light_buttons(struct light_device_t *dev,
                             struct light_state_t const *state)
{
    int onoff = (state->color & 0x00ffffff) ? 0xff : 0;
    int err;

    (void)dev;

    pthread_mutex_lock(&g_lock);
    g_button_color = state->color & 0x00ffffff;
    err = write_int(BUTTON_FILE, onoff);
    pthread_mutex_unlock(&g_lock);

    return err;
}

static int set_light_battery(struct light_device_t *dev,
                             struct light_state_t const *state)
{
    (void)dev;

    pthread_mutex_lock(&g_lock);
    g_battery_state = *state;
    if (g_trackball_exists)
        set_led_state(state);
    update_battery_led();
    pthread_mutex_unlock(&g_lock);

    return 0;
}

static int set_light_notifications(struct light_device_t *dev,
                                   struct light_state_t const *state)
{
    (void)dev;

    pthread_mutex_lock(&g_lock);
    g_notification_state = *state;
    if (g_trackball_exists)
        set_trackball();
    update_battery_led();
    pthread_mutex_unlock(&g_lock);

    return 0;
}

static int set_light_attention(struct light_device_t *dev,
                               struct light_state_t const *state)
{
    (void)dev;

    pthread_mutex_lock(&g_lock);
    if (state->flashMode == LIGHT_FLASH_HARDWARE)
        g_attention_ms = (int)state->flashOnMS;
    else if (state->flashMode == LIGHT_FLASH_NONE)
        g_attention_ms = 0;
    if (g_trackball_exists)
        set_trackball();
    pthread_mutex_unlock(&g_lock);

    return 0;
}

static int close_lights(struct hw_device_t *device)
{
    free(device);
    return 0;
}

static void init_globals(void)
{
    /* W_OK, not F_OK: the stock module probes writability. */
    g_trackball_exists = (access(TRACKBALL_FILE, W_OK) == 0);
}

static int open_lights(const struct hw_module_t *module, char const *name,
                       struct hw_device_t **device)
{
    int (*set_fn)(struct light_device_t *, struct light_state_t const *);
    struct light_device_t *dev;

    if (!strcmp(LIGHT_ID_BACKLIGHT, name))
        set_fn = set_light_backlight;
    else if (!strcmp(LIGHT_ID_KEYBOARD, name))
        set_fn = set_light_keyboard;
    else if (!strcmp(LIGHT_ID_BUTTONS, name))
        set_fn = set_light_buttons;
    else if (!strcmp(LIGHT_ID_BATTERY, name))
        set_fn = set_light_battery;
    else if (!strcmp(LIGHT_ID_NOTIFICATIONS, name))
        set_fn = set_light_notifications;
    else if (!strcmp(LIGHT_ID_ATTENTION, name))
        set_fn = set_light_attention;
    else
        return -EINVAL;

    pthread_once(&g_once, init_globals);

    dev = calloc(1, sizeof(*dev));
    if (!dev)
        return -ENOMEM;

    dev->common.tag = HARDWARE_DEVICE_TAG;
    dev->common.version = 0;
    dev->common.module = (struct hw_module_t *)module;
    dev->common.close = (int (*)(struct hw_device_t *))close_lights;
    dev->set_light = set_fn;

    *device = (struct hw_device_t *)dev;
    return 0;
}

static struct hw_module_methods_t lights_module_methods = {
    .open = open_lights,
};

struct hw_module_t HAL_MODULE_INFO_SYM = {
    .tag = HARDWARE_MODULE_TAG,
    .module_api_version = 0,
    .hal_api_version = 0,
    .id = LIGHTS_HARDWARE_MODULE_ID,
    .name = "MTK lights Module",
    .author = "MediaTek",
    .methods = &lights_module_methods,
};
