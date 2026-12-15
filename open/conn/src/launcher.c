/*
 * 6620_launcher -- configure the MediaTek connectivity combo chip through
 * /dev/stpwmt, power it on and answer the driver's commands.
 *
 * Replacement for the closed /system/bin/6620_launcher.  Behaviour is
 * described, with blob addresses, in launcher/SPEC.md.  Started by init as
 *
 *     service conn_launcher /system/bin/6620_launcher -p /system/etc/firmware/
 *
 * The firmware goes up from the kernel, but the kernel does not know the file
 * names: when the chip is powered on, wmt_ctrl_patch_search() puts "srh_patch"
 * on /dev/stpwmt and waits two seconds for this program to hand the patch list
 * over (SET_PATCH_NUM / SET_PATCH_INFO) and to write "ok" back.  Without the
 * answer neither WiFi nor Bluetooth gets its ROM patch.
 */

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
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
#define WMT_IOCTL_LPBK_POWER_CTRL   _IOW(WMT_IOC_MAGIC, 7, int)
#define WMT_IOCTL_GET_CHIP_INFO     _IOR(WMT_IOC_MAGIC, 12, int)
#define WMT_IOCTL_SET_LAUNCHER_KILL _IOW(WMT_IOC_MAGIC, 13, int)
#define WMT_IOCTL_SET_PATCH_NUM     _IOW(WMT_IOC_MAGIC, 14, int)
#define WMT_IOCTL_SET_PATCH_INFO    _IOW(WMT_IOC_MAGIC, 15, char *)
#define WMT_IOCTL_PORT_NAME         _IOWR(WMT_IOC_MAGIC, 20, char *)
#define WMT_IOCTL_WMT_CFG_NAME      _IOWR(WMT_IOC_MAGIC, 21, char *)
#define WMT_IOCTL_WMT_QUERY_CHIPID  _IOR(WMT_IOC_MAGIC, 22, int)
#define WMT_IOCTL_WMT_TELL_CHIPID   _IOW(WMT_IOC_MAGIC, 23, int)
#define WMT_IOCTL_WMT_COREDUMP_CTRL _IOW(WMT_IOC_MAGIC, 24, int)
#define WMT_IOCTL_GET_APO_FLAG      _IOR(WMT_IOC_MAGIC, 28, int)

/* Arguments of GET_CHIP_INFO. */
#define CHIP_INFO_CHIPID    0
#define CHIP_INFO_FWVER     2

/* WMT_PATCH_INFO, conn_soc/core/include/wmt_lib.h:129-133 */
struct wmt_patch_info {
    uint32_t seq;               /* download order, from 1 */
    uint8_t addr[4];
    char name[256];             /* full path */
};

/* Patch file header: the version at 22, then one byte with the number of
 * patches (high nibble) and the place of this one (low nibble), then the rest
 * of the load address. */
#define PATCH_VERSION_OFFSET 22

/* Common-interface selection, wmt_lib_set_hif(): low nibble is the STP
 * interface, bits 4..7 are the FM strap. */
#define STP_MODE_UART_FULL  1
#define STP_MODE_SDIO       4
#define STP_MODE_BTIF_FULL  3
#define HIF_FM_COMM         (2 << 4)

#define WMT_READ_CHUNK      255
#define POWER_ON_RETRIES    20
#define CHIP_ID_RETRY_MS    300
#define OPEN_RETRY_MS       300
#define POLL_TIMEOUT_MS     2000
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

static void sig_handler(int sig)
{
    if (sig == SIGHUP) {
        printf("sig_hup...\n");
        return;
    }
    printf("sig_term...\n");
    g_terminate = 1;
    /* From here on the driver must not send through us any more. */
    ioctl(g_wmt_fd, WMT_IOCTL_SET_LAUNCHER_KILL, 1);
}

static void install_signals(void)
{
    struct sigaction sa;

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = SIG_IGN;
    sigaction(SIGCHLD, &sa, NULL);
    sigaction(SIGPIPE, &sa, NULL);
    sa.sa_handler = sig_handler;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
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

/*
 * One chip-id round, blob 0x231c: the id stored in the property is looked up
 * in the driver's own table first.  That table is searched with a binary
 * search over three entries and none of them is an id this phone or its
 * neighbours report (measured for 0x0321, 0x0335, 0x0337, 0x6735, 0x6755,
 * 0x6572, 0x8127 and 0), so the driver is asked.  Only an answer above zero is
 * written back to the property; 0 means the driver has not talked to the chip
 * yet and -1 that the WMT task is not up, and neither is stored.
 */
static int chip_id_round(const char *stored, int *stored_id)
{
    char value[PROPERTY_VALUE_MAX];
    int chip_id;
    int ret;

    ALOGI("key:(%s)-value:(%s),chipId:0x%04x", CHIP_ID_PROP, stored,
          *stored_id);

    chip_id = ioctl(g_wmt_fd, WMT_IOCTL_WMT_QUERY_CHIPID, 0);
    if (chip_id <= 0)
        return chip_id;

    ALOGI("chip id is 0x%x", chip_id);
    ALOGI("chiId:0x%x, setting to property(%s)", chip_id, CHIP_ID_PROP);
    snprintf(value, sizeof(value), "0x%04x", chip_id);
    ret = property_set(CHIP_ID_PROP, value);
    if (ret)
        ALOGI("set property(%s) to %s failed,iRet:%d, errno:%d", CHIP_ID_PROP,
              value, ret, errno);
    else
        ALOGI("set property(%s) to %s succeed.", CHIP_ID_PROP, value);

    property_get(CHIP_ID_PROP, value, NULL);
    ALOGI("chipIdProp:key(%s)value(%s)", CHIP_ID_PROP, value);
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
            ALOGI("get coredump_mode property(%s) failed", COREDUMP_MODE_PROP);
            ALOGI("Connectivity coredump is disabled!");
        }
    } else {
        property_set(COREDUMP_MODE_PROP, "0");
        ALOGI("set property(%s) to %s succeed.", COREDUMP_MODE_PROP, "0");
        mode = 0;
    }

    ioctl(g_wmt_fd, WMT_IOCTL_WMT_COREDUMP_CTRL, mode);
}

/* The ROM patch family of a chip; NULL for a chip this program has no patches
 * for. */
static const char *patch_prefix(int chip_id)
{
    switch (chip_id) {
    case 0x6572:
    case 0x6582:
    case 0x6592:
        return "ROMv1_patch";
    case 0x8127:
    case 0x6571:
        return "ROMv2_patch";
    case 0x0321:
    case 0x0335:
    case 0x0337:
    case 0x0326:
    case 0x6735:
    case 0x6752:
    case 0x6755:
    case 0x6580:
    case 0x8163:
        return "ROMv2_lm_patch";
    case 0x6797:
        return "ROMv3_patch";
    default:
        return NULL;
    }
}

/*
 * Read the header of one patch file.  Returns the number of patches in the set
 * and fills *info, or 0 when the file is not for this firmware version.
 */
static int read_patch_info(const char *path, int fw_version,
                           struct wmt_patch_info *info)
{
    uint8_t ver[2], hdr[4];
    int count = 0;
    int fd = open(path, O_RDONLY);

    if (fd < 0) {
        ALOGI("open patch file(%s) failed", path);
        return 0;
    }
    if (lseek(fd, PATCH_VERSION_OFFSET, SEEK_SET) < 0) {
        ALOGE("seek failed");
        goto done;
    }
    /* Two reads, two messages, as in the blob (0x2b56 and 0x2b74). */
    if (read(fd, &ver[0], 1) != 1) {
        ALOGI("read patchVer1 failed!");
        goto done;
    }
    if (read(fd, &ver[1], 1) != 1) {
        ALOGI("read patchVer failed!");
        goto done;
    }
    ALOGI("fw Ver in patch: 0x%04x", ver[0] << 8 | ver[1]);
    /* Only the low byte has to agree, as in the stock program. */
    if (ver[1] != (fw_version & 0xff))
        goto done;

    if (read(fd, hdr, sizeof(hdr)) != (ssize_t)sizeof(hdr)) {
        ALOGI("read patchInfo failed!");
        goto done;
    }
    ALOGI("read patch info:0x%02x,0x%02x,0x%02x,0x%02x", hdr[0], hdr[1], hdr[2],
          hdr[3]);

    memset(info, 0, sizeof(*info));
    info->seq = hdr[0] & 0x0f;
    info->addr[1] = hdr[1];
    info->addr[2] = hdr[2];
    info->addr[3] = hdr[3];
    snprintf(info->name, sizeof(info->name), "%s", path);
    count = hdr[0] >> 4;
    /* The kernel stores the entry at index seq - 1 without a check
     * (wmt_dev.c:2155), so a broken header must not reach it. */
    if (info->seq < 1 || (int)info->seq > count) {
        ALOGE("%s: bad patch number %u of %d", path, info->seq, count);
        count = 0;
    }
done:
    close(fd);
    return count;
}

/* "srh_patch": tell the driver which patch files belong to this chip. */
static int cmd_search_patch(void)
{
    struct wmt_patch_info info;
    const char *prefix;
    const char *folder = g_patch_folder[0] ? g_patch_folder : "/etc/firmware";
    char path[sizeof(info.name)];
    struct dirent *de;
    DIR *dir;
    int chip_id, fw_version;
    int total = 0;

    /* Blob 0x2778: without a usable fd the handler refuses the command. */
    if (g_wmt_fd <= 0) {
        ALOGE("file descriptor is not valid");
        return -1;
    }

    chip_id = ioctl(g_wmt_fd, WMT_IOCTL_GET_CHIP_INFO, CHIP_INFO_CHIPID);
    if (chip_id == 0x0321 || chip_id == 0x0335 || chip_id == 0x0337)
        ALOGI("for denali chipid convert");
    else if (chip_id == 0x0326)
        ALOGI("for jade chipid convert");

    prefix = patch_prefix(chip_id);
    if (prefix == NULL)
        return 0;
    ALOGI("patch name pre-fix:%s", prefix);

    fw_version = ioctl(g_wmt_fd, WMT_IOCTL_GET_CHIP_INFO, CHIP_INFO_FWVER);
    ALOGI("fwVersion:0x%04x", fw_version);

    dir = opendir(folder);
    if (dir == NULL) {
        ALOGE("patch path cannot be opened");
        return -1;
    }
    while ((de = readdir(dir)) != NULL) {
        int count;

        if (strncmp(de->d_name, prefix, strlen(prefix)) != 0)
            continue;
        snprintf(path, sizeof(path), "%s/%s", folder, de->d_name);
        ALOGI("%s", path);
        count = read_patch_info(path, fw_version, &info);
        if (count == 0)
            continue;
        if (total == 0) {
            total = count;
            ALOGI("gpatchnum = [%d]", total);
            ioctl(g_wmt_fd, WMT_IOCTL_SET_PATCH_NUM, total);
        } else if ((int)info.seq > total) {
            ALOGE("%s: patch %u does not fit a set of %d", path, info.seq, total);
            continue;
        }
        ALOGI("gdwonseq = [%d]", info.seq);
        ioctl(g_wmt_fd, WMT_IOCTL_SET_PATCH_INFO, &info);
    }
    closedir(dir);
    return 0;
}

/* The serial line of the UART mode does not exist on this phone: there is
 * nothing to close, and reopening it is an error. */
static int cmd_close_stp(void) { return 0; }
static int cmd_rst_stp(void) { return -1; }

static const struct {
    const char *name;
    int (*run)(void);
} commands[] = {
    { "close_stp", cmd_close_stp },
    { "rst_stp", cmd_rst_stp },
    { "srh_patch", cmd_search_patch },
};

/* Read one command of the driver, run it and write the answer.  Anything but
 * "ok" fails the operation the driver is in (WMT_write, wmt_dev.c:1784). */
static void handle_command(void)
{
    char cmd[WMT_READ_CHUNK + 1];
    char resp[32];
    ssize_t n;
    size_t i;

    n = read(g_wmt_fd, cmd, WMT_READ_CHUNK);
    if (n <= 0) {
        ALOGI("POLLIN(%d) but read fail:%d", g_wmt_fd, (int)n);
        return;
    }
    cmd[n] = '\0';

    snprintf(resp, sizeof(resp), "cmd not found");
    for (i = 0; i < sizeof(commands) / sizeof(commands[0]); i++) {
        if (strncmp(cmd, commands[i].name, strlen(commands[i].name)) == 0) {
            int ret = commands[i].run();

            if (ret == 0)
                snprintf(resp, sizeof(resp), "ok");
            else
                snprintf(resp, sizeof(resp), "resp_%d", ret);
            break;
        }
    }
    ALOGI("cmd(%s) resp(%s)", cmd, resp);
    n = write(g_wmt_fd, resp, strlen(resp));
    if (n != (ssize_t)strlen(resp))
        ALOGE("write resp(%d) fail: len(%d), errno(%d)", g_wmt_fd, (int)n, errno);
}

/*
 * Power the chip on once at start-up, so that the patch is in before anybody
 * wants WiFi or Bluetooth.  It needs its own thread: the driver sends
 * "srh_patch" while this ioctl is still running.
 */
static void *pwr_on_conn(void *arg)
{
    int chip_id = (int)(intptr_t)arg;
    int retry;

    pthread_setname_np(pthread_self(), THREAD_NAME);
    ALOGI("enter power on connsys flow");
    for (retry = 0; retry < POWER_ON_RETRIES; retry++) {
        if (ioctl(g_wmt_fd, WMT_IOCTL_LPBK_POWER_CTRL, 1) == 0)
            break;
        ioctl(g_wmt_fd, WMT_IOCTL_LPBK_POWER_CTRL, 0);
        ALOGI("power on %x failed, retrying, retry counter:%d", chip_id, retry);
        usleep(1000000);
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

    /* Blob 0x11e8/0x120c: the node can be missing for a moment after the
     * loader asked the kernel to run the driver init, so this retries for
     * ever, 300 ms apart, and never gives up. */
    for (;;) {
        g_wmt_fd = open(WMT_DEV, O_RDWR | O_NOCTTY);
        if (g_wmt_fd >= 0)
            break;
        ALOGI("Can't open device node(%s) error:%d", WMT_DEV, errno);
        usleep(OPEN_RETRY_MS * 1000);
    }
    ALOGE("open device node succeed.(Node:%s, fd:%d)", WMT_DEV, g_wmt_fd);

    property_get(CHIP_ID_PROP, chip_id_str, NULL);
    chip_id = (int)strtoul(chip_id_str, NULL, 16);

    /* Blob 0x1230/0x1256: a round, and while the driver answers -1 sleep
     * 300 ms and ask it directly once more; any other answer, 0 included,
     * ends the wait and is used as it is. */
    for (;;) {
        int stored = chip_id;

        chip_id = chip_id_round(chip_id_str, &stored);
        if (chip_id >= 0)
            break;
        usleep(CHIP_ID_RETRY_MS * 1000);
        chip_id = ioctl(g_wmt_fd, WMT_IOCTL_WMT_QUERY_CHIPID, 0);
        ALOGI("chiId from kernel by ioctl:0x%04x", chip_id);
        if (chip_id != -1)
            break;
    }
    ALOGI("chiId:0x%04x", chip_id);

    if (chip_id == 0x0321 || chip_id == 0x0335 || chip_id == 0x0337) {
        ALOGI("for denali chipid convert");
        chip_id = 0x6735;
    } else if (chip_id == 0x0326) {
        ALOGI("for jade chipid convert");
        chip_id = 0x6755;
    }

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

    /* A driver that keeps the chip powered answers 0 here.  This kernel does
     * not know the request and fails it, and then the chip has to be powered on
     * from here. */
    if (ioctl(g_wmt_fd, WMT_IOCTL_GET_APO_FLAG, 0) != 0) {
        sigset_t stop, old;

        /* The stop signals belong to the main thread. */
        sigemptyset(&stop);
        sigaddset(&stop, SIGTERM);
        sigaddset(&stop, SIGINT);
        pthread_sigmask(SIG_BLOCK, &stop, &old);
        ret = pthread_create(&thread, NULL, pwr_on_conn,
                             (void *)(intptr_t)chip_id);
        pthread_sigmask(SIG_SETMASK, &old, NULL);
        if (ret) {
            ALOGE("create pwr on thread fail");
        } else {
            pthread_detach(thread);
            ALOGI("create pwr on thread ok");
        }
    } else {
        ALOGI("no supported always power on");
    }

    /* The timeout bounds the wait when a stop signal lands between the test and
     * the poll(). */
    while (!g_terminate) {
        struct pollfd pfd = { .fd = g_wmt_fd, .events = POLLIN };

        ret = poll(&pfd, 1, POLL_TIMEOUT_MS);
        if (ret < 0) {
            if (errno == EINTR)
                continue;
            ALOGI("poll error:%d errno:%d, %s", ret, errno, strerror(errno));
            break;
        }
        if (ret > 0 && (pfd.revents & POLLIN))
            handle_command();
    }

    close(g_wmt_fd);
    g_wmt_fd = -1;
    return 0;
}
