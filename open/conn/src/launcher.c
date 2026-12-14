/*
 * 6620_launcher -- configure the MediaTek connectivity combo chip through
 * /dev/stpwmt and then drain the fd.
 *
 * Replacement for the closed /system/bin/6620_launcher.  Behaviour is
 * described, with blob addresses, in launcher/SPEC.md.  Started by init as
 *
 *     service conn_launcher /system/bin/6620_launcher -p /system/etc/firmware/
 *
 * This program does not power the chip, does not upload firmware and does not
 * speak STP: the kernel's wmt_dev.c and the consys platform code do all of
 * that.  The launcher only sets the HIF mode and the coredump policy.
 */

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/types.h>
#include <unistd.h>

#include <cutils/properties.h>
#include <log/log.h>

#ifdef LOG_TAG
#undef LOG_TAG
#endif
#define LOG_TAG "6620_launcher"

#define WMT_DEV             "/dev/stpwmt"
#define CHIP_ID_PROP        "persist.mtk.wcn.combo.chipid"
#define DRIVER_READY_PROP   "service.wcn.driver.ready"
#define COREDUMP_MODE_PROP  "service.wcn.coredump.mode"
#define BUILD_TYPE_PROP     "ro.build.type"

/* ref318 .../common/conn_soc/linux/pri/wmt_dev.c:73-88, magic 0xa0 */
#define WMT_IOC_MAGIC               0xa0
#define WMT_IOCTL_SET_PATCH_NAME    _IOW(WMT_IOC_MAGIC, 4, char *)
#define WMT_IOCTL_SET_STP_MODE      _IOW(WMT_IOC_MAGIC, 5, int)
#define WMT_IOCTL_SET_LAUNCHER_KILL _IOW(WMT_IOC_MAGIC, 13, int)
#define WMT_IOCTL_PORT_NAME         _IOWR(WMT_IOC_MAGIC, 20, char *)
#define WMT_IOCTL_WMT_CFG_NAME      _IOWR(WMT_IOC_MAGIC, 21, char *)
#define WMT_IOCTL_WMT_QUERY_CHIPID  _IOR(WMT_IOC_MAGIC, 22, int)
#define WMT_IOCTL_WMT_TELL_CHIPID   _IOW(WMT_IOC_MAGIC, 23, int)
#define WMT_IOCTL_WMT_COREDUMP_CTRL _IOW(WMT_IOC_MAGIC, 24, int)
#define WMT_IOCTL_GET_APO_FLAG      _IOR(WMT_IOC_MAGIC, 28, int)

/* Common-interface selection, wmt_lib_set_hif(): low nibble is the STP
 * interface, bits 4..7 are the FM strap. */
#define STP_MODE_UART_FULL  1
#define STP_MODE_SDIO       4
#define STP_MODE_BTIF_FULL  3
#define HIF_FM_COMM         (2 << 4)

#define WMT_READ_CHUNK      255
#define THREAD_NAME         "pwr_on_conn"

static int g_wmt_fd = -1;
static int g_stp_mode;
static char g_patch_folder[256];
static char g_patch_name[256];

/* Chip ids whose connectivity lives on the SOC itself.  Same set the loader
 * knows, minus the external combo ids. */
static int is_soc_chip_id(int chipid)
{
    switch (chipid) {
    case 0x6572:
    case 0x6582:
    case 0x6592:
    case 0x8127:
    case 0x6571:
    case 0x6752:
    case 0x6735:
    case 0x0321:
    case 0x0335:
    case 0x0337:
    case 0x8163:
    case 0x6580:
    case 0x6755:
    case 0x6797:
        return 1;
    default:
        return 0;
    }
}

static volatile sig_atomic_t g_terminate;

/* The handler only records the signal; all the work happens in main(), after
 * the wait loop.  The blob has one place that issues SET_LAUNCHER_KILL(1) and
 * it is reached once per stop (its handler also logs the reason string, which
 * is all this one prints). */
static void sig_handler(int sig)
{
    if (sig == SIGTERM)
        printf("sig_term...\n");
    else
        printf("sig_hup...\n");
    g_terminate = 1;
}

static void install_signals(void)
{
    struct sigaction sa;

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = sig_handler;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
}

/* wmt_loader sets this once the connectivity drivers answered.  There is no
 * timeout: a launcher that runs too early would program the HIF of a chip that
 * is not powered yet. */
static void wait_for_driver_ready(void)
{
    char value[PROPERTY_VALUE_MAX];

    for (;;) {
        if (property_get(DRIVER_READY_PROP, value, NULL) > 0 &&
            strcmp(value, "yes") == 0) {
            ALOGI("get property(%s) is %s", DRIVER_READY_PROP, value);
            return;
        }
        usleep(200000);
    }
}

static int query_chip_id(void)
{
    int chip_id = 0;
    int i;

    /* Two attempts: the driver answers 0 before it has talked to the chip. */
    for (i = 0; i < 2; i++) {
        chip_id = ioctl(g_wmt_fd, WMT_IOCTL_WMT_QUERY_CHIPID, 0);
        if (chip_id > 0)
            break;
    }
    return chip_id;
}

/*
 * Coredump policy.  "user" builds get it switched off and the property is
 * pinned to "0"; "eng" always uses the AEE dump; "userdebug" honours whatever
 * the property asks for.
 */
static void set_coredump_flag(void)
{
    char build[PROPERTY_VALUE_MAX];
    char value[PROPERTY_VALUE_MAX];
    int mode = 0;
    int len;

    if (g_wmt_fd < 0) {
        ALOGI("%s:invalid wmt fd", __func__);
        return;
    }

    len = property_get(BUILD_TYPE_PROP, build, NULL);
    if (len <= 0)
        return;
    ALOGI("key:(%s)-value:(%s)", BUILD_TYPE_PROP, build);

    if (strcmp(build, "eng") == 0) {
        mode = 1;
        ALOGI("Connectivity coredump set default aee mode: %d", mode);
    } else if (strcmp(build, "userdebug") == 0) {
        if (property_get(COREDUMP_MODE_PROP, value, NULL) > 0) {
            ALOGI("key:(%s)-value:(%s)", COREDUMP_MODE_PROP, value);
            if (strcmp(value, "1") == 0) {
                mode = 1;
                ALOGI("Connectivity coredump set aee mode: %d", mode);
            } else if (strcmp(value, "2") == 0) {
                mode = 2;
                ALOGI("Connectivity coredump set stp_dump mode: %d", mode);
            } else {
                mode = 0;
                ALOGI("Connectivity coredump is disabled!");
            }
        } else {
            mode = 1;
            ALOGI("Connectivity coredump set default aee mode: %d", mode);
        }
    } else {
        property_set(COREDUMP_MODE_PROP, "0");
        ALOGI("set property(%s) to %s succeed.", COREDUMP_MODE_PROP, "0");
        mode = 0;
    }

    ioctl(g_wmt_fd, WMT_IOCTL_WMT_COREDUMP_CTRL, mode);
}

/*
 * Nothing in the launcher writes to the device; this loop only keeps the fd
 * drained and counts the bytes that arrive.  The name is what the closed one
 * sets with pthread_setname_np.
 */
static void *pwr_on_conn(void *arg)
{
    char buf[WMT_READ_CHUNK];
    struct pollfd pfd;
    int ret;

    (void)arg;
    pthread_setname_np(pthread_self(), THREAD_NAME);

    pfd.fd = g_wmt_fd;

    for (;;) {
        pfd.events = POLLIN;
        pfd.revents = 0;
        ret = poll(&pfd, 1, -1);
        if (ret < 0) {
            ALOGI("poll error:%d errno:%d, %s", ret, errno, strerror(errno));
            if (errno == EINTR)
                continue;
            break;
        }
        if (!(pfd.revents & POLLIN))
            continue;
        ret = read(g_wmt_fd, buf, sizeof(buf));
        if (ret <= 0)
            ALOGI("POLLIN(%d) but read fail:%d", g_wmt_fd, ret);
    }
    return NULL;
}

static void usage(int consys)
{
    if (consys) {
        printf("Usage: consys_launcher -m mode -p patchfolderpath\n");
        printf("-m (BT/GPS/FM common interface mode selection)\n");
        printf("-1: UART mode (common interface: UART)\n");
        printf("-3: BTIF mode (common interface: BTIF)\n");
        printf("-4: SDIO mode (common interface: SDIO)\n");
        printf("-p (MTK WCN soc conssy chip firmware patch location)\n");
        printf("e.g. consys_launcher -m 3 -p /etc/firmware/\n");
    } else {
        printf("Usage: 6620_launcher -m mode -p patchfolderpath "
               "[-d uartdevicenode] [-b baudrate] [-c uartflowcontrol]\n");
        printf("-p (MTK WCN Combo chip firmware patch location)\n");
        printf("-e.g. /etc/firmware\n");
    }
}

int main(int argc, char **argv)
{
    char chip_id_str[PROPERTY_VALUE_MAX] = { 0 };
    pthread_t thread;
    int chip_id;
    int opt;
    int ret;

    install_signals();

    wait_for_driver_ready();

    g_wmt_fd = open(WMT_DEV, O_RDWR | O_NOCTTY);
    if (g_wmt_fd < 0) {
        ALOGI("Can't open device node(%s) error:%d", WMT_DEV, errno);
        return 1;
    }
    ALOGE("open device node succeed.(Node:%s, fd:%d)", WMT_DEV, g_wmt_fd);

    property_get(CHIP_ID_PROP, chip_id_str, NULL);
    chip_id = (int)strtoul(chip_id_str, NULL, 16);
    ALOGI("key:(%s)-value:(%s),chipId:0x%04x", CHIP_ID_PROP, chip_id_str, chip_id);

    chip_id = query_chip_id();
    ALOGI("chip id is 0x%x", chip_id);
    ALOGI("chiId:0x%04x, setting to property(%s)", chip_id, CHIP_ID_PROP);
    snprintf(chip_id_str, sizeof(chip_id_str), "0x%04x", chip_id);
    ret = property_set(CHIP_ID_PROP, chip_id_str);
    if (ret)
        ALOGI("set property(%s) to %s failed,iRet:%d, errno:%d", CHIP_ID_PROP,
              chip_id_str, ret, errno);
    else
        ALOGI("set property(%s) to %s succeed.", CHIP_ID_PROP, chip_id_str);

    property_get(CHIP_ID_PROP, chip_id_str, NULL);
    ALOGI("chipIdProp:key(%s)value(%s)", CHIP_ID_PROP, chip_id_str);
    ALOGI("chiId:0x%04x", chip_id);

    if (is_soc_chip_id(chip_id)) {
        ALOGI("run SOC chip flow");
        /* BTIF carries BT, GPS and FM; WiFi goes over SDIO. */
        g_stp_mode = STP_MODE_BTIF_FULL;
    } else {
        ALOGI("run combo chip flow");
        g_stp_mode = STP_MODE_SDIO;
    }

    while ((opt = getopt(argc, argv, "m:d:b:c:p:n:?")) != -1) {
        switch (opt) {
        case 'm':
            g_stp_mode = atoi(optarg);
            ALOGI("stpmode[%d]", g_stp_mode);
            break;
        case 'p':
            snprintf(g_patch_folder, sizeof(g_patch_folder), "%s", optarg);
            break;
        case 'n':
            snprintf(g_patch_name, sizeof(g_patch_name), "%s", optarg);
            break;
        case 'd':
        case 'b':
        case 'c':
            /* UART-mode only; this phone runs the common interface over BTIF
             * and never configures a serial port. */
            break;
        default:
            usage(!is_soc_chip_id(chip_id));
            break;
        }
    }

    ioctl(g_wmt_fd, WMT_IOCTL_SET_PATCH_NAME, g_patch_name);
    /* HIF config word: STP interface in the low nibble, FM strap in bits 4-7. */
    ioctl(g_wmt_fd, WMT_IOCTL_SET_STP_MODE,
          (g_stp_mode & 0xf) | HIF_FM_COMM);

    set_coredump_flag();

    ioctl(g_wmt_fd, WMT_IOCTL_SET_LAUNCHER_KILL, 0);

    /* Drivers that do not have the "always power on" feature return an error
     * here (nr 28 is beyond this kernel's ioctl table); that is expected. */
    if (ioctl(g_wmt_fd, WMT_IOCTL_GET_APO_FLAG, 0) <= 0)
        ALOGI("no supported always power on");

    if (pthread_create(&thread, NULL, pwr_on_conn, NULL)) {
        ALOGI("create pwr on thread fail");
        return 1;
    }
    pthread_detach(thread);

    /* Wait for init's stop.  A signal can be delivered to any thread, so a
     * plain pause() can miss a SIGTERM that arrived between the test and the
     * call and then block for ever; polling the flag in bounded steps cannot. */
    while (!g_terminate)
        usleep(100000);

    ioctl(g_wmt_fd, WMT_IOCTL_SET_LAUNCHER_KILL, 1);
    close(g_wmt_fd);
    g_wmt_fd = -1;
    return 0;
}
