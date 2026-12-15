/*
 * wmt_loader -- probe the MediaTek connectivity combo chip and hand its id to
 * the kernel, then let the kernel bring the connectivity drivers up.
 *
 * Replacement for the closed /system/bin/wmt_loader.  The behaviour was
 * reverse engineered from the blob and is described, with addresses, in
 * wmt_loader/SPEC.md.  Interface: a plain program, no arguments, exit status
 * is whatever the last property_set returned, exactly as the blob does.
 *
 * The kernel side is ref318 drivers/misc/mediatek/connectivity/common/
 * common_detect (the /dev/wmtdetect detect driver).  This program does not
 * load kernel modules: this kernel is built with -DMTK_WCN_REMOVE_KERNEL_MODULE
 * and COMBO_IOCTL_DO_MODULE_INIT runs the built-in driver init instead.
 */

#include <errno.h>
#include <fcntl.h>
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
#define LOG_TAG             "wmt_loader"

#define LOADER_DEV          "/dev/wmtdetect"
#define CHIP_ID_PROP        "persist.mtk.wcn.combo.chipid"
#define DRIVER_READY_PROP   "service.wcn.driver.ready"

/* ref318 .../common_detect/wmt_detect.h:81-90, magic 'w' */
#define WMT_IOC_MAGIC           'w'
#define COMBO_IOCTL_GET_CHIP_ID     _IOR(WMT_IOC_MAGIC, 0, int)
#define COMBO_IOCTL_SET_CHIP_ID     _IOW(WMT_IOC_MAGIC, 1, int)
#define COMBO_IOCTL_EXT_CHIP_DETECT _IOR(WMT_IOC_MAGIC, 2, int)
#define COMBO_IOCTL_GET_SOC_CHIP_ID _IOR(WMT_IOC_MAGIC, 3, int)
#define COMBO_IOCTL_DO_MODULE_INIT  _IOR(WMT_IOC_MAGIC, 4, int)
#define COMBO_IOCTL_MODULE_CLEANUP  _IOR(WMT_IOC_MAGIC, 5, int)
#define COMBO_IOCTL_EXT_CHIP_PWR_ON _IOR(WMT_IOC_MAGIC, 6, int)
#define COMBO_IOCTL_EXT_CHIP_PWR_OFF _IOR(WMT_IOC_MAGIC, 7, int)
#define COMBO_IOCTL_DO_SDIO_AUDOK   _IOR(WMT_IOC_MAGIC, 8, int)

/* The SOC revisions this platform family reports; the module family the
 * kernel knows for them is 0x6735 (CONFIG_MTK_COMBO_CHIP_CONSYS_6735). */
#define CHIP_ID_CONSYS_6735     0x6735
#define CHIP_ID_CONSYS_6755     0x6755
#define CHIP_ID_CONSYS_6797     0x6797
#define CHIP_ID_EXTERNAL_6630   0x6630

/* AID_SHELL / AID_SYSTEM, the numbers the blob passes literally. */
#define AID_SHELL   2000
#define AID_SYSTEM  1000

/* The ids the loader accepts from the property or from the detect driver. */
static const int known_chip_ids[] = {
    0x6620, 0x6628, 0x6630, 0x6572, 0x6582, 0x6592, 0x8127, 0x6571, 0x6752,
    0x6735, 0x0321, 0x0335, 0x0337, 0x8163, 0x6580, 0x6755, 0x0326, 0x6797,
    0x0279,
};

static int loader_fd = -1;

static int is_chip_id_valid(int chipid)
{
    size_t i;

    for (i = 0; i < sizeof(known_chip_ids) / sizeof(known_chip_ids[0]); i++) {
        if (known_chip_ids[i] == chipid) {
            ALOGI("is_chipId_vaild: %d :0x%x!", (int)i, chipid);
            return 0;
        }
    }
    return -1;
}

static int open_loader_dev(void)
{
    int fd;
    int count = 0;

    for (;;) {
        fd = open(LOADER_DEV, O_RDWR | O_NOCTTY);
        if (fd >= 0)
            return fd;
        count++;
        ALOGI("Can't open device node(%s) count(%d)", LOADER_DEV, count);
        usleep(300000);
    }
}

/*
 * One power-on / detect / power-off round.  Returns the chip id the kernel
 * reported and sets *no_ext_chip when no external combo chip answered.
 *
 * The stored chip id is passed to the power-on request: an empty property
 * parses to 0, which is why the "no id known yet" trace shows a zero argument
 * there and the 0x6630 trace shows 0x6630.
 */
static int probe_once(int fd, int chip_id, int *no_ext_chip, int *link_ok)
{
    int ret;

    ret = ioctl(fd, COMBO_IOCTL_EXT_CHIP_PWR_ON, chip_id);
    if (ret) {
        ALOGI("external combo chip power on failed");
        *no_ext_chip = 1;
    } else {
        ret = ioctl(fd, COMBO_IOCTL_EXT_CHIP_DETECT, 0);
        /* -1 on error, 0 when a chip answered, 1 when none did; the blob
         * treats any non-zero value as "absent". */
        *no_ext_chip = (ret != 0);
    }

    *link_ok = !*no_ext_chip;
    return chip_id;
}

static int do_kernel_module_init(int fd, int chip_id)
{
    int ret;

    if (fd < 0) {
        ALOGI("invalid gLoaderFd: %d", fd);
        return -1;
    }
    ret = ioctl(fd, COMBO_IOCTL_MODULE_CLEANUP, chip_id);
    if (ret) {
        ALOGI("do WMT-DETECT module cleanup failed: %d", ret);
        return -2;
    }
    ret = ioctl(fd, COMBO_IOCTL_DO_MODULE_INIT, chip_id);
    if (ret) {
        ALOGI("do kernel module init failed: %d", ret);
        return -3;
    }
    ALOGI("do kernel module init succeed: %d", ret);
    return 0;
}

/*
 * 0x0321 / 0x0335 / 0x0337 are the same silicon generation as 0x6735, 0x0326
 * is 0x6755 and 0x0279 is 0x6797.  The kernel only knows the module-family ids.
 */
static int to_module_family(int chip_id)
{
    if (chip_id == 0x0321)
        return CHIP_ID_CONSYS_6735;
    if ((chip_id & ~2) == 0x0335)         /* 0x0335 and 0x0337 */
        return CHIP_ID_CONSYS_6735;
    if (chip_id == 0x0326)
        return CHIP_ID_CONSYS_6755;
    if (chip_id == 0x0279)
        return CHIP_ID_CONSYS_6797;
    return chip_id;
}

int main(void)
{
    char chip_id_str[PROPERTY_VALUE_MAX] = { 0 };
    char ready[PROPERTY_VALUE_MAX] = { 0 };
    int chip_id;
    int no_ext_chip = -1;
    int prop_len;
    int ret;

    loader_fd = open_loader_dev();

    prop_len = property_get(CHIP_ID_PROP, chip_id_str, NULL);
    chip_id = (int)strtoul(chip_id_str, NULL, 16);

    if (prop_len != 0 && is_chip_id_valid(chip_id) == 0) {
        ALOGI("key:(%s)-value:(%s),chipId:0x%04x,iRet(%d)", CHIP_ID_PROP,
              chip_id_str, chip_id, prop_len);

        if (chip_id == CHIP_ID_EXTERNAL_6630) {
            /* An external combo chip was recorded by a previous run.  Re-run
             * the probe up to ten times in case the last attempt was cut short
             * by an abnormal power off, so the link is powered and autok'd at
             * least once.  The stored id is never replaced here: if the chip
             * has gone away the loader keeps asking the kernel for 0x6630,
             * which is what the blob does.
             */
            int retry = 10;
            int link_ok;

            do {
                no_ext_chip = -1;
                probe_once(loader_fd, chip_id, &no_ext_chip, &link_ok);

                if (no_ext_chip) {
                    ALOGI("no external combo chip detected");
                } else {
                    ALOGI("external combo chip detected");
                    chip_id = ioctl(loader_fd, COMBO_IOCTL_GET_CHIP_ID, 0);
                    ALOGI("chipid (0x%x) detected", chip_id);
                }

                if (link_ok) {
                    ret = ioctl(loader_fd, COMBO_IOCTL_DO_SDIO_AUDOK, chip_id);
                    if (ret)
                        ALOGI("do SDIO3.0 autok failed");
                    else
                        ALOGI("do SDIO3.0 autok succeed");
                }

                ret = ioctl(loader_fd, COMBO_IOCTL_EXT_CHIP_PWR_OFF, 0);
                if (ret)
                    ALOGI("external combo chip power off failed");
                else
                    ALOGI("external combo chip power off succeed");

                if (!no_ext_chip && chip_id == -1) {
                    retry--;
                    ALOGI("chipId detect failed, retrying, left retryCounter:%d",
                          retry);
                    usleep(500000);
                } else {
                    break;
                }
            } while (retry > 0);

        }
    } else {
        int link_ok = 0;

        chip_id = probe_once(loader_fd, chip_id, &no_ext_chip, &link_ok);

        if (no_ext_chip) {
            ALOGI("no external combo chip detected, get current soc chipid");
            chip_id = ioctl(loader_fd, COMBO_IOCTL_GET_SOC_CHIP_ID, 0);
            ALOGI("soc chipid (0x%x) detected", chip_id);
        } else {
            ALOGI("external combo chip detected");
            chip_id = ioctl(loader_fd, COMBO_IOCTL_GET_CHIP_ID, 0);
            ALOGI("chipid (0x%x) detected", chip_id);
        }

        snprintf(chip_id_str, sizeof(chip_id_str), "0x%04x", chip_id);
        ret = property_set(CHIP_ID_PROP, chip_id_str);
        if (ret)
            ALOGI("set property(%s) to %s failed,iRet:%d, errno:%d",
                  CHIP_ID_PROP, chip_id_str, ret, errno);
        else
            ALOGI("set property(%s) to %s succeed.", CHIP_ID_PROP, chip_id_str);

        if (link_ok) {
            if (ioctl(loader_fd, COMBO_IOCTL_DO_SDIO_AUDOK, chip_id))
                ALOGI("do SDIO3.0 autok failed");
            else
                ALOGI("do SDIO3.0 autok succeed");
        }
        /* Blob 0x2c8x: the power-off result decides the message. */
        if (ioctl(loader_fd, COMBO_IOCTL_EXT_CHIP_PWR_OFF, 0))
            ALOGI("external combo chip power off failed");
        else
            ALOGI("external combo chip power off succeed");
    }

    ioctl(loader_fd, COMBO_IOCTL_SET_CHIP_ID, chip_id);

    ret = unlink("/dev/wmtWifi");
    ALOGI("remove wmtWifi returns:%d, errno:%d", ret, errno);

    ret = do_kernel_module_init(loader_fd, to_module_family(chip_id));
    if (loader_fd >= 0) {
        close(loader_fd);
        loader_fd = -1;
    }
    (void)ret;

    /* These three procfs entries are created by the connectivity driver and by
     * the thermal manager.  Missing entries are normal on Android 11. */
    if (chown("/proc/driver/wmt_dbg", AID_SHELL, AID_SYSTEM) == -1 ||
        chown("/proc/driver/wmt_aee", AID_SHELL, AID_SYSTEM) == -1)
        ALOGI("chown wmt_dbg or wmt_aee fail:%s", strerror(errno));
    if (chown("/proc/wmt_tm/wmt_tm", 0, AID_SYSTEM) == -1)
        ALOGI("chown wmt_tm fail:%s", strerror(errno));

    prop_len = property_get(DRIVER_READY_PROP, ready, NULL);
    if (prop_len <= 0 || strcmp(ready, "yes") == 0)
        ALOGI("get property(%s) failed iRet:%d or property is %s",
              DRIVER_READY_PROP, prop_len, ready);

    snprintf(ready, sizeof(ready), "%s", "yes");
    ret = property_set(DRIVER_READY_PROP, ready);
    if (ret)
        ALOGI("set property(%s) to %s failed iRet:%d", DRIVER_READY_PROP, ready, ret);
    else
        ALOGI("set property(%s) to %s succeed", DRIVER_READY_PROP, ready);

    return ret;
}
