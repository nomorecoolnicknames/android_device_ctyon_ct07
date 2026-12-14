/*
 * Sensors HAL for the Ctyon CT07 (MT6737T).
 *
 * Replacement for the stock sensors.mt6737t.so, which is MTK's 124 KB generic
 * multi-sensor HAL.  On this board the kernel builds exactly one sensor driver
 * (CONFIG_MTK_MIR3DA, the DA226 accelerometer on I2C 0x26) and the stock module
 * advertises exactly one sensor, so this file implements exactly one: the
 * accelerometer, through the MediaTek "sensor standard" interface
 *
 *     /sys/class/misc/m_acc_misc/{accactive,accdelay,accdevnum}
 *     /dev/input/event<N>   (N read from accdevnum)
 *
 * with the accelerometer event layout of
 * drivers/misc/mediatek/accelerometer/accel.c: ABS_X/Y/Z, ABS_WHEEL (status)
 * and REL_X/REL_HWHEEL/REL_DIAL, one SYN_REPORT per sample.  The input core
 * drops an ABS value that did not change (drivers/input/input.c:241-248), so a
 * phone that is not moving sends no axis at all after the first sample: the
 * axes are kept here and re-published, which is what the stock module does
 * too (its template at +0x1050 is never wiped, only the timestamp field).
 *
 * The module and device ABI is the stock one: module API 1, HAL API 0, device
 * version SENSORS_DEVICE_API_VERSION_0_1 (activate/setDelay/poll only) and the
 * same sensor_t for handle 1.  See SPEC.md.
 */

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <poll.h>

#include <linux/input.h>

#include <hardware/hardware.h>
#include <hardware/sensors.h>

#define LOG_TAG "sensors"

#include <log/log.h>

/* The stock module advertises SENSORS_DEVICE_API_VERSION_0_1; the value it
 * actually stores is 0x01000001 (device dump in test/logs).  Spelled out
 * because the header macro is HARDWARE_DEVICE_API_VERSION(0,1) = 0x0001. */
#define SENSORS_DEV_VERSION_0_1 0x01000001u

#define ACCEL_HANDLE 1

#define MISC_DIR  "/sys/class/misc/m_acc_misc"
#define ACTIVE    MISC_DIR "/accactive"
#define DELAY     MISC_DIR "/accdelay"
#define DEVNUM    MISC_DIR "/accdevnum"

/* The kernel reports milli-g in ABS_X/Y/Z (mir3da_get_data) and the divisor is
 * the value in accactive: acc_show_active() prints acc_data.vender_div
 * (accel.c:337-346), which mir3da registers as 1000 (mir3da_cust.c:1602), and
 * the stock module sscanf()s that number straight into its divisor (0xac72).
 * So the published values are g.  1 is the constructor default (0xab88) and
 * stays if the attribute cannot be read. */
static int g_div = 1;

/* The stock module ignores every sample whose SYN_REPORT it processes less
 * than 350 000 000 ns after enable(): enable() stores getTimestamp() + 0x14dc9380
 * in mTimeStamp (0xa98a-0xa998) and readEvents skips the SYN while
 * elapsedRealtimeNano() < mTimeStamp (0xaf1e-0xaf24).  Reproduced so that the
 * first sample after activate() is dropped exactly as before. */
#define IGNORE_AFTER_ENABLE_NS 350000000LL

static const struct sensor_t g_sensor_list[] = {
    {
        .name = "ACCELEROMETER",
        .vendor = "MTK",
        .version = 3,
        .handle = ACCEL_HANDLE,
        .type = SENSOR_TYPE_ACCELEROMETER,
        .maxRange = 32.0f,
        .resolution = 0.00390625f,
        .power = 0.13f,
        .minDelay = 10000,
        .fifoReservedEventCount = 0,
        .fifoMaxEventCount = 0,
        .stringType = NULL,
        .requiredPermission = NULL,
        .maxDelay = 1000000,
        .flags = 0,
        .reserved = { 0, 0 },
    },
};

struct accel_dev {
    struct sensors_poll_device_t common;

    int data_fd;
    int enabled;
    int64_t ignore_until;      /* the 350 ms window after enable, see above */

    /* The last values the kernel reported.  They persist between samples: the
     * input core drops an EV_ABS whose value did not change (input.c:241-248),
     * so a still phone sends no axis at all after the first sample and the HAL
     * has to keep publishing what it has. */
    float x, y, z;
    int status;
    int64_t driver_ts;         /* REL_HWHEEL/REL_DIAL: acc_data_report's nt */
};

static int64_t now_ns(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_BOOTTIME, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

/* Write a decimal value to a sysfs control attribute, as the stock module
 * does: O_RDWR, no trailing newline, exact byte count. */
static int write_attr(const char *path, const char *value)
{
    int fd = open(path, O_RDWR);
    size_t len = strlen(value);
    ssize_t n;

    if (fd < 0) {
        ALOGD("%s: open %s failed: %d\n", __func__, path, errno);
        return -errno;
    }
    n = write(fd, value, len);
    close(fd);

    return (n == (ssize_t)len) ? 0 : -errno;
}

/* The stock module opens accdevnum O_RDONLY and the divisor attribute O_RDWR,
 * so the flag is a parameter here. */
static int read_int_attr(const char *path, int flags)
{
    char buf[32];
    int fd = open(path, flags);
    ssize_t n;

    if (fd < 0)
        return -1;
    n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0)
        return -1;
    buf[n] = '\0';

    return atoi(buf);
}

/* Format "/dev/input/event<N>" from the devnum attribute, like FindDataFd. */
static int find_data_fd(void)
{
    char path[64];
    int n = read_int_attr(DEVNUM, O_RDONLY);

    if (n < 0) {
        ALOGE("accelerometer: cannot read %s\n", DEVNUM);
        return -1;
    }
    snprintf(path, sizeof(path), "/dev/input/event%d", n);

    return open(path, O_RDONLY);
}

static int accel_activate(struct sensors_poll_device_t *dev, int handle,
                          int enabled)
{
    struct accel_dev *d = (struct accel_dev *)dev;
    char value[2];

    /* The stock module answers 0 for a handle it does not know and changes
     * nothing; matched here so a framework bug cannot drive the wrong sensor. */
    if (handle != ACCEL_HANDLE)
        return 0;

    ALOGD("Accel ACC enable: handle:%d, en:%d\n", handle, enabled);

    value[0] = enabled ? '1' : '0';
    value[1] = '\0';
    if (write_attr(ACTIVE, value) < 0) {
        ALOGD("Accel no ACC enable control attr\n");
        return -1;
    }

    d->enabled = enabled;
    /* Only the window starts again.  The axes and the status stay: the input
     * core does not repeat a value it has already delivered, also not after the
     * sensor was off, so whatever is cleared here stays 0 until it changes -
     * for the status, which is always 3, that is for ever. */
    if (enabled)
        d->ignore_until = now_ns() + IGNORE_AFTER_ENABLE_NS;
    ALOGD("Accel ACC enable(%d) done\n", enabled);

    return 0;
}

static int accel_set_delay(struct sensors_poll_device_t *dev, int handle,
                           int64_t ns)
{
    char value[32];

    (void)dev;
    if (handle != ACCEL_HANDLE)
        return -EINVAL;

    ALOGD("Accel setDelay: (handle=%d, ns=%lld)\n", handle, (long long)ns);
    snprintf(value, sizeof(value), "%lld", (long long)ns);

    return write_attr(DELAY, value);
}

/*
 * Process one input_event.  Returns 1 when the event completed a sample that
 * must be published, 0 otherwise.
 *
 *   EV_ABS  ABS_X/Y/Z -> the axis (raw value / divisor), ABS_WHEEL -> status
 *   EV_REL  REL_HWHEEL/REL_DIAL -> the halves of the driver timestamp
 *           (acc_data_report's nt), REL_X is the data-ready marker
 *   EV_SYN  the sample: publish it, unless the 350 ms window after enable is
 *           still open
 */
static int process_event(struct accel_dev *d, const struct input_event *ev,
                         sensors_event_t *out)
{
    switch (ev->type) {
    case EV_ABS:
        switch (ev->code) {
        case ABS_X:
            d->x = (float)ev->value / (float)g_div;
            break;
        case ABS_Y:
            d->y = (float)ev->value / (float)g_div;
            break;
        case ABS_Z:
            d->z = (float)ev->value / (float)g_div;
            break;
        case ABS_WHEEL:
            /* acceleration.status is an int8_t at offset 36 (0x1074 in the
             * stock object), stored with a single strb at 0xadbc. */
            d->status = ev->value & 0xff;
            break;
        default:
            ALOGE("Accel: unhandled ABS code %d\n", ev->code);
            break;
        }
        break;
    case EV_REL:
        switch (ev->code) {
        case REL_HWHEEL:
            d->driver_ts = (d->driver_ts & 0xffffffffLL) |
                           ((int64_t)ev->value << 32);
            break;
        case REL_DIAL:
            d->driver_ts = (d->driver_ts & ~0xffffffffLL) |
                           (int64_t)(uint32_t)ev->value;
            break;
        default:
            break;          /* REL_X: data ready, no payload */
        }
        break;
    case EV_SYN:
        if (!d->enabled)
            break;
        if (now_ns() < d->ignore_until)
            break;
        memset(out, 0, sizeof(*out));
        out->version = (int32_t)sizeof(sensors_event_t);
        out->sensor = ACCEL_HANDLE;
        out->type = SENSOR_TYPE_ACCELEROMETER;
        /* The driver stamped the sample through REL_HWHEEL/REL_DIAL; the
         * clock is only a fallback when a sample carries no stamp. */
        out->timestamp = d->driver_ts ? d->driver_ts : now_ns();
        out->acceleration.x = d->x;
        out->acceleration.y = d->y;
        out->acceleration.z = d->z;
        out->acceleration.status = (int8_t)d->status;
        return 1;
    default:
        break;
    }

    return 0;
}

static int accel_poll(struct sensors_poll_device_t *dev, sensors_event_t *data,
                      int count)
{
    struct accel_dev *d = (struct accel_dev *)dev;
    struct input_event ev[16];
    int produced = 0;

    if (count <= 0)
        return -EINVAL;
    if (d->data_fd < 0)
        return -ENODEV;
    if (count > (int)(sizeof(ev) / sizeof(ev[0])))
        count = (int)(sizeof(ev) / sizeof(ev[0]));

    /*
     * Wait for the next sample, then take everything else the device has
     * ready and stop.  Never wait for the array to fill: the phone is a
     * 10 ms sensor whose samples arrive one at a time, so a poll() that
     * waits for `count` of them returns up to a full array late, and after
     * the caller stops asking, nothing.
     *
     * The read is the blocking one - one read of at most (count - produced)
     * events, exactly like InputEventCircularReader::fill() (0x9a0a), which
     * issues a single read(fd, mHead, mFreeSpace * sizeof(input_event)).
     * Events beyond what this call returns stay queued in the device.
     */
    for (;;) {
        struct pollfd pfd;
        ssize_t n;
        int i, room = count - produced;

        if (produced > 0) {
            /* Events already handed over: only take more if they are there
             * right now, without blocking. */
            pfd.fd = d->data_fd;
            pfd.events = POLLIN;
            pfd.revents = 0;
            if (poll(&pfd, 1, 0) <= 0)
                return produced;
        }
        if (room <= 0)
            return produced;

        n = read(d->data_fd, ev, (size_t)room * sizeof(ev[0]));
        if (n < 0)
            return -errno;
        if (n == 0)
            return -ENODEV;   /* an empty read on evdev means removal */
        if (n % (ssize_t)sizeof(ev[0])) {
            /* A short record; the stock module rejects the same read with
             * -EINVAL (0x9a60). */
            ALOGE("Accel: short read, %d bytes\n", (int)n);
            return -EINVAL;
        }
        for (i = 0; i < (int)(n / (ssize_t)sizeof(ev[0])); i++) {
            if (process_event(d, &ev[i], &data[produced]))
                produced++;
        }
        if (produced >= count)
            return produced;
        /* produced may still be 0 (a sample split across reads, or the 350 ms
         * window): loop and wait for the rest of it. */
    }
}

static int accel_close(struct hw_device_t *dev)
{
    struct accel_dev *d = (struct accel_dev *)dev;

    if (d->data_fd >= 0)
        close(d->data_fd);
    free(d);

    return 0;
}

static int open_sensors(const struct hw_module_t *module, const char *name,
                        struct hw_device_t **device)
{
    struct accel_dev *d;
    int div;

    (void)name;

    d = calloc(1, sizeof(*d));
    if (!d)
        return -ENOMEM;

    d->common.common.tag = HARDWARE_DEVICE_TAG;
    d->common.common.version = SENSORS_DEV_VERSION_0_1;
    d->common.common.module = (struct hw_module_t *)module;
    d->common.common.close = accel_close;
    d->common.activate = accel_activate;
    d->common.setDelay = accel_set_delay;
    d->common.poll = accel_poll;

    d->data_fd = find_data_fd();
    if (d->data_fd < 0) {
        ALOGE("accelerometer: no input device\n");
        free(d);
        return -ENODEV;
    }

    /* Same (mis)read as the stock module; only a positive result is used. */
    div = read_int_attr(ACTIVE, O_RDWR);
    ALOGD("Accel read div buf(%s), mdiv %d\n", ACTIVE, div);
    if (div > 0)
        g_div = div;

    *device = &d->common.common;

    return 0;
}

static int get_sensors_list(struct sensors_module_t *module,
                            struct sensor_t const **list)
{
    (void)module;

    *list = g_sensor_list;

    return (int)(sizeof(g_sensor_list) / sizeof(g_sensor_list[0]));
}

static struct hw_module_methods_t sensors_module_methods = {
    .open = open_sensors,
};

struct sensors_module_t HAL_MODULE_INFO_SYM = {
    .common = {
        .tag = HARDWARE_MODULE_TAG,
        .module_api_version = 1,
        .hal_api_version = 0,
        .id = SENSORS_HARDWARE_MODULE_ID,
        .name = "MTK SENSORS Module",
        .author = "Mediatek",
        .methods = &sensors_module_methods,
    },
    .get_sensors_list = get_sensors_list,
};
