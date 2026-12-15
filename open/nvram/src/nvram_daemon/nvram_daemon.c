/*
 * nvram_daemon - start-up half of the NVRAM stack.
 *
 * Written from the stock /system/bin/nvram_daemon (Android 6.0, 32-bit ARM).
 * Function addresses below refer to that binary; see spec/nvram_daemon.md for
 * how they were established.
 *
 * The daemon is not a service that stays up: it copies the fstab, initialises
 * libnvram, pulls the calibration records once, pushes them into the hardware
 * through libhwm and the AUXADC character device, sleeps ten seconds, syncs
 * and exits 0.  init(8) starts it with `oneshot`-style semantics.
 */

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <fcntl.h>
#include <unistd.h>

#include "nvram.h"
#include "nvram_log.h"
#include "nvram_records.h"

/* The property API comes from libcutils; the blob uses 100 byte buffers. */
extern int property_get(const char *key, char *value, const char *default_value);
extern int property_set(const char *key, const char *value);

#define DAEMON_PROP_VALUE_MAX   100

/* --- the sensor calibration library (libhwm.so) ---------------------------- */
/*
 * These are the stock libhwm.so entry points, called exactly as the stock
 * daemon calls them: an out parameter for the handle, then a record buffer.
 * libhwm is not replaced by this tree; the daemon keeps using the blob.
 */
extern int gsensor_open(int *handle);
extern int gsensor_close(int handle);
extern int gsensor_read_nvram(void *record);
extern int gsensor_set_cali(int handle, void *record);
extern int gyroscope_open(int *handle);
extern int gyroscope_close(int handle);
extern int gyroscope_read_nvram(void *record);
extern int gyroscope_set_cali(int handle, void *record);
extern int alsps_open(int *handle);
extern int alsps_close(int handle);
extern int alsps_read_nvram(void *record);
extern int alsps_set_cali(int handle, void *record);
extern int alsps_set_threshold(int handle, void *record);

/* --- AUXADC calibration device -------------------------------------------- */
/*
 * drivers/misc/mediatek/auxadc/mt_auxadc.c:146-149 names the three ioctls the
 * daemon uses.  Each argument is a user pointer; the driver copies 36 bytes
 * for the first two and 4 bytes for the third (mt_auxadc.c:557-594).
 */
#define AUXADC_CALI_DEVICE      "/dev/mtk-adc-cali"
#define SET_ADC_CALI_SLOP       _IOW('k', 1, int)
#define SET_ADC_CALI_OFFSET     _IOW('k', 2, int)
#define SET_ADC_CALI_CAL        _IOW('k', 3, int)

/* AP_CFG_RDCL_FILE_AUXADC_LID record: nine slopes, nine offsets and one
 * "calibrated" flag, 76 bytes.  The blob keeps this template in .data at
 * 0x6054 and copies it in at 0x47ac.  Those 76 bytes are
 *   e8030000 x9  then 00000000 x10,
 * i.e. nine 1000s and nineteen zeroes: the last word is zero, not a flag value
 * - the flag is written into that word at run time (ADC_CALI_FLAG_DEFAULT).
 *
 * The name matters as much as the numbers: this object has the same name as
 * the AUXADC default in libcustom_nvram, both are exported, and the record the
 * library writes on a first boot came out with this array's last word in it.
 * Round 3 had 5 here with no evidence for it, and the resulting AUXADC record
 * in /nvdata was wrong - invisible until the stock daemon was run against the
 * blob's, which tests/run_daemon.sh now does. */
int stADCDefualt[19] = {
    1000, 1000, 1000, 1000, 1000, 1000, 1000, 1000, 1000,
    0, 0, 0, 0, 0, 0, 0, 0, 0,
    0
};

/* The flag the daemon hands to the driver when the record could not be read.
 * Stored over the template's last word at 0x17e4 before the read. */
#define ADC_CALI_FLAG_DEFAULT   10

#define BT_RADIO_RECORD_SIZE    64      /* ap_nvram_btradio_struct */
#define WIFI_5G_SUPPORT_OFFSET  197     /* 0x18e8 lseek argument */
#define WIFI_5G_ENABLE_OFFSET   262     /* 0x18f0 lseek argument */

#define DAEMON_THREAD_NUM       7

typedef void *(*thread_fn)(void *);

/* The table at .data 0x6000.  Order is the creation order; the join loop walks
 * it backwards.  Names are the rodata strings at 0x3c04.. and are only used to
 * pick one entry by name in init_productinfo_thread(). */
struct daemon_thread {
    const char *name;
    pthread_t tid;
    thread_fn fn;
};

static struct daemon_thread thread_list[DAEMON_THREAD_NUM];

static void *battery_thread(void *arg);
static void *bluetooth_thread(void *arg);
static void *wifi_thread(void *arg);
static void *accel_thread(void *arg);
static void *gyro_thread(void *arg);
static void *alsps_thread(void *arg);
static void *productinfo_thread(void *arg);

static void thread_list_init(void)
{
    static const struct {
        const char *name;
        thread_fn fn;
    } desc[DAEMON_THREAD_NUM] = {
        { "Battery",       battery_thread },
        { "Bluetooth",     bluetooth_thread },
        { "WIFI",          wifi_thread },
        { "HWMON_ACC",     accel_thread },
        { "HWMON_GYRO",    gyro_thread },
        { "HWMON_PS",      alsps_thread },
        { "PROUDCT_INFO",  productinfo_thread },
    };
    int i;

    for (i = 0; i < DAEMON_THREAD_NUM; i++) {
        thread_list[i].name = desc[i].name;
        thread_list[i].fn = desc[i].fn;
        thread_list[i].tid = 0;
    }
}

/*
 * 0x16cc: create every thread that has an entry point, then join them.  Any
 * creation failure aborts the whole set and returns false; the caller only
 * logs it.
 */
static int init_all_threads(void)
{
    int i;

    for (i = 0; i < DAEMON_THREAD_NUM; i++) {
        if (thread_list[i].fn == NULL)
            continue;
        if (pthread_create(&thread_list[i].tid, NULL, thread_list[i].fn,
                           NULL) != 0)
            return 0;
    }

    for (i = DAEMON_THREAD_NUM - 1; i >= 0; i--) {
        if (thread_list[i].fn == NULL)
            continue;
        if (pthread_join(thread_list[i].tid, NULL) != 0)
            return 0;
    }
    return 1;
}

/*
 * 0x172c: create and join only the PRODUCT_INFO thread.  Used on the encrypted
 * path, where the rest of the work waits for the framework.
 */
static int init_productinfo_thread(void)
{
    int i;

    for (i = 0; i < DAEMON_THREAD_NUM; i++) {
        if (strcmp(thread_list[i].name, "PROUDCT_INFO") != 0)
            continue;
        if (thread_list[i].fn == NULL)
            return 1;
        if (pthread_create(&thread_list[i].tid, NULL, thread_list[i].fn,
                           NULL) != 0)
            return 0;
        if (pthread_join(thread_list[i].tid, NULL) != 0)
            return 0;
        return 1;
    }
    NVRAM_LOGD("PROUDCT_INFO thread is not in init list");
    return 0;
}

/*
 * 0x17bc: read the AUXADC record and push it into the calibration driver.
 *
 * The record is copied into a 76 byte buffer, which is then overwritten by the
 * read; if the read comes up short the template (with its last word set to 10)
 * is what reaches the driver.
 */
static void *battery_thread(void *arg)
{
    unsigned char rec[sizeof(stADCDefualt)];
    int rec_size = 0;
    int rec_num = 0;
    int cal_flag = ADC_CALI_FLAG_DEFAULT;
    F_ID fid;
    int fd;
    ssize_t got;

    (void)arg;

    memcpy(rec, stADCDefualt, sizeof(rec));
    memcpy(&rec[sizeof(rec) - 4], &cal_flag, sizeof(cal_flag));

    NVRAM_LOGD("NVRAM AP_CFG_RDCL_FILE_AUXADC_LID:%d ", iFileAuxADCLID);

    fid = NVM_GetFileDesc(iFileAuxADCLID, &rec_size, &rec_num, false);
    got = read(fid.iFileDesc, rec, rec_size * rec_num);
    NVM_CloseFileDesc(fid);
    (void)got;

    memcpy(&cal_flag, &rec[sizeof(rec) - 4], sizeof(cal_flag));

    fd = open(AUXADC_CALI_DEVICE, O_RDWR);
    if (fd == -1)
        return NULL;

    /* 36 bytes each: nine ints of slope, nine of offset. */
    ioctl(fd, SET_ADC_CALI_SLOP, rec);
    ioctl(fd, SET_ADC_CALI_OFFSET, &rec[36]);
    ioctl(fd, SET_ADC_CALI_CAL, &cal_flag);
    close(fd);
    pthread_exit(NULL);
    return NULL;
}

/*
 * 0x187c: publish the Wi-Fi 5 GHz capability as a property, then touch both
 * Wi-Fi LIDs so that libnvram creates them if the phone has never booted this
 * image before.
 */
static void *wifi_thread(void *arg)
{
    unsigned char support_5g = 0;
    unsigned char enable_5g = 0;
    char value[DAEMON_PROP_VALUE_MAX];
    int rec_size = 0;
    int rec_num = 0;
    F_ID fid;
    int b_5gsupport;

    (void)arg;

    NVRAM_LOGD("[NVRAM Daemon]wifi lid %d ++", iFileWIFILID);
    fid = NVM_GetFileDesc(iFileWIFILID, &rec_size, &rec_num, true);
    if (fid.iFileDesc != -1) {
        lseek(fid.iFileDesc, WIFI_5G_SUPPORT_OFFSET, SEEK_SET);
        read(fid.iFileDesc, &support_5g, 1);
        lseek(fid.iFileDesc, WIFI_5G_ENABLE_OFFSET, SEEK_SET);
        read(fid.iFileDesc, &enable_5g, 1);
    }
    b_5gsupport = (support_5g != 0) && (enable_5g != 0);
    property_set("ro.wlan.mtk.wifi.5g", b_5gsupport ? "1" : "0");
    property_get("ro.wlan.mtk.wifi.5g", value, "");
    b_5gsupport = (strcmp(value, "1") == 0);
    NVRAM_LOGD("[wifi] wifi FD %d rec_size %d rec_num %d, ucSupport5GBand %d "
               "ucEnable5GBand %d, b_5Gsupport=%d",
               fid.iFileDesc, rec_size, rec_num, support_5g, enable_5g,
               b_5gsupport);
    NVM_CloseFileDesc(fid);

    rec_size = 0;
    rec_num = 0;
    NVRAM_LOGD("[NVRAM Daemon]wifi custom lid %d ++", iFileCustomWIFILID);
    fid = NVM_GetFileDesc(iFileCustomWIFILID, &rec_size, &rec_num, true);
    NVRAM_LOGD("[wifi] wifi custom FD %d rec_size %d rec_num %d",
               fid.iFileDesc, rec_size, rec_num);
    NVM_CloseFileDesc(fid);
    pthread_exit(NULL);
    return NULL;
}

/*
 * 0x1a04: read the Bluetooth radio record, log it, and replace an all-zero
 * record with the per-chip default.
 *
 * The replacement is written straight to the descriptor with write(2); the
 * stock daemon does not recompute the file checksum afterwards, so the record
 * and its trailer disagree until something rewrites the file.  That is stock
 * behaviour and it is kept, because other blobs read the bytes, not the
 * checksum.
 */
static void *bluetooth_thread(void *arg)
{
    struct ap_nvram_btradio_struct {
        unsigned char bdaddr[6];
        unsigned char voice[2];
        unsigned char codec[4];
        unsigned char radio[6];
        unsigned char sleep[7];
        unsigned char bt_ftr[2];
        unsigned char tx_power_offset[3];
        unsigned char coex_adjust[6];
        unsigned char reserved[28];
    } rec;
    unsigned char zeros[BT_RADIO_RECORD_SIZE];
    int rec_size = 0;
    int rec_num = 0;
    F_ID fid;

    (void)arg;

    fid = NVM_GetFileDesc(iFileBTAddrLID, &rec_size, &rec_num, false);
    NVRAM_LOGD("FD %d rec_size %d rec_num %d",
               fid.iFileDesc, rec_size, rec_num);
    if (rec_num != 1) {
        NVRAM_LOGD("Unexpected record num %d", rec_num);
        NVM_CloseFileDesc(fid);
        pthread_exit(NULL);
    }
    if (rec_size != BT_RADIO_RECORD_SIZE) {
        NVRAM_LOGD("Unexpected record size %d ap_nvram_btradio_struct %d",
                   rec_size, BT_RADIO_RECORD_SIZE);
        NVM_CloseFileDesc(fid);
        pthread_exit(NULL);
    }
    if (read(fid.iFileDesc, &rec, rec_size) < 0) {
        NVRAM_LOGD("Read NVRAM fails %d", errno);
        NVM_CloseFileDesc(fid);
        pthread_exit(NULL);
    }

    /* The blob's format string is a wrapped source line and kept the
     * continuation indent: fifteen spaces before [Radio and before
     * [TxPWOffset (nvram_daemon .rodata, strings -a line 322).  Reproduced
     * byte for byte so the two daemons log the same text. */
    NVRAM_LOGD("Read NVRAM: [BDAddr %02x-%02x-%02x-%02x-%02x-%02x]"
               "[Voice %02x %02x][Codec %02x %02x %02x %02x]"
               "               [Radio %02x %02x %02x %02x %02x %02x]"
               "[Sleep %02x %02x %02x %02x %02x %02x %02x][BtFTR %02x %02x]"
               "               [TxPWOffset %02x %02x %02x]"
               "[CoexAdjust %02x %02x %02x %02x %02x %02x]",
               rec.bdaddr[0], rec.bdaddr[1], rec.bdaddr[2], rec.bdaddr[3],
               rec.bdaddr[4], rec.bdaddr[5],
               rec.voice[0], rec.voice[1],
               rec.codec[0], rec.codec[1], rec.codec[2], rec.codec[3],
               rec.radio[0], rec.radio[1], rec.radio[2], rec.radio[3],
               rec.radio[4], rec.radio[5],
               rec.sleep[0], rec.sleep[1], rec.sleep[2], rec.sleep[3],
               rec.sleep[4], rec.sleep[5], rec.sleep[6],
               rec.bt_ftr[0], rec.bt_ftr[1],
               rec.tx_power_offset[0], rec.tx_power_offset[1],
               rec.tx_power_offset[2],
               rec.coex_adjust[0], rec.coex_adjust[1], rec.coex_adjust[2],
               rec.coex_adjust[3], rec.coex_adjust[4], rec.coex_adjust[5]);

    memset(zeros, 0, sizeof(zeros));
    if (memcmp(&rec, zeros, sizeof(zeros)) == 0) {
        if (nvram_bt_default_value(&rec) != 0) {
            lseek(fid.iFileDesc, 0, SEEK_SET);
            if (write(fid.iFileDesc, &rec, rec_size) < 0)
                NVRAM_LOGD("Initialize NVRAM fails %d", errno);
        }
    }
    NVM_CloseFileDesc(fid);
    pthread_exit(NULL);
    return NULL;
}

/*
 * 0x1c20: open the product info record.  The stock thread never reads it; it
 * exists so that a first boot creates the file, and to log the geometry.
 */
static void *productinfo_thread(void *arg)
{
    int rec_size = 0;
    int rec_num = 0;
    F_ID fid;

    (void)arg;

    NVRAM_LOGD("[NVRAM Daemon]product info lid %d ++", iFilePRODUCT_INFOLID);
    fid = NVM_GetFileDesc(iFilePRODUCT_INFOLID, &rec_size, &rec_num, true);
    NVRAM_LOGD("[NVRAM Daemon] product info FID %d rec_size %d rec_num %d",
               fid.iFileDesc, rec_size, rec_num);
    if (!NVM_CloseFileDesc(fid))
        NVRAM_LOGD("[NVRAM Daemon] close product info error");
    pthread_exit(NULL);
    return NULL;
}

/* One sensor record: 12 bytes (HWMON_ACC, HWMON_GYRO and HWMON_PS are all
 * i4RecSize 12, i4RecNum 1) and the buffer libhwm reads into is 12 bytes -
 * measured, spec/libhwm.md.  The round 1 code used 64 on the assumption that
 * the largest record in the table was the right size; it was safe but wrong. */
#define HWMON_RECORD_SIZE 12

/* Shared body of the three sensor threads: 0x1c9c, 0x1d60 and 0x1e24. */
static void *sensor_thread(const char *what, int *handle,
                           int (*open_fn)(int *), int (*close_fn)(int),
                           int (*read_fn)(void *), int (*cali_fn)(int, void *))
{
    unsigned char rec[HWMON_RECORD_SIZE];
    int ret;

    /* The blob ignores the return value and looks at the handle only. */
    open_fn(handle);
    if (*handle < 0) {
        /* gsensor and alsps print %p, gyroscope prints %d - measured:
         * "null gyroscope file handle pointer: %d!" in the blob's rodata. */
        if (strcmp(what, "gyroscope") == 0)
            NVRAM_LOGD("null %s file handle pointer: %d!", what, *handle);
        else
            NVRAM_LOGD("null %s file handle pointer: %p!", what,
                       (void *)*handle);
        NVRAM_LOGD("stop due to err");
        goto out;
    }

    memset(rec, 0, sizeof(rec));
    ret = read_fn(rec);
    if (ret != 0) {
        NVRAM_LOGD("read nvram fail: %d(%s)", errno, strerror(errno));
        goto out;
    }
    ret = cali_fn(*handle, rec);
    if (ret != 0) {
        NVRAM_LOGD("set calibration fail: %d(%s)", errno, strerror(errno));
        goto out;
    }
    NVRAM_LOGD("write calibration done");

out:
    if (*handle > 0)
        close_fn(*handle);
    return NULL;
}

static void *accel_thread(void *arg)
{
    int handle = -1;

    (void)arg;
    sensor_thread("gsensor", &handle, gsensor_open, gsensor_close,
                  gsensor_read_nvram, gsensor_set_cali);
    pthread_exit(NULL);
    return NULL;
}

static void *gyro_thread(void *arg)
{
    int handle = -1;

    (void)arg;
    sensor_thread("gyroscope", &handle, gyroscope_open, gyroscope_close,
                  gyroscope_read_nvram, gyroscope_set_cali);
    pthread_exit(NULL);
    return NULL;
}

/*
 * 0x1e24: the light/proximity thread also pushes the threshold, which is why
 * it has its own body rather than the shared one.
 */
static void *alsps_thread(void *arg)
{
    unsigned char rec[HWMON_RECORD_SIZE];
    int handle = -1;
    int ret;

    (void)arg;

    alsps_open(&handle);
    if (handle < 0) {
        NVRAM_LOGD("null alsps file handle pointer: %p!", (void *)handle);
        NVRAM_LOGD("stop due to err");
        goto out;
    }
    memset(rec, 0, sizeof(rec));
    ret = alsps_read_nvram(rec);
    if (ret != 0) {
        NVRAM_LOGD("read nvram fail: %d(%s)", errno, strerror(errno));
        goto out;
    }
    if (alsps_set_cali(handle, rec) != 0) {
        NVRAM_LOGD("set calibration fail: %d(%s)", errno, strerror(errno));
        goto out;
    }
    if (alsps_set_threshold(handle, rec) != 0) {
        NVRAM_LOGD("set calibration fail: %d(%s)", errno, strerror(errno));
        goto out;
    }
    NVRAM_LOGD("write calibration done");

out:
    if (handle > 0)
        alsps_close(handle);
    pthread_exit(NULL);
    return NULL;
}

/* The properties that gate the start-up order.  init.rc waits for
 * service.nvram_init. */
#define PROP_NVRAM_INIT     "service.nvram_init"
#define PROP_CRYPTO_STATE   "ro.crypto.state"
#define PROP_VOLD_DECRYPT   "vold.decrypt"

/*
 * 0x1160.  Sequence, with the addresses that establish it:
 *   0x11a4  system("cp fstab* -f /data/nvram/")
 *   0x11c0  system("chmod 644 /data/nvram/fstab*")
 *   0x11d2  NVM_Init(); 0 means nothing is configured, exit 1
 *   0x1200  nvram_emmc_support() && !Check_UpdateStatus()
 *   0x1218  FileOp_RecoveryData()
 *   0x122c  Check_FileVerinFirstBoot()
 *   0x1240  nvram_new_partition_support()
 *   0x1254  init_callback(); callback_for_nvram_daemon[0]()
 *   0x1284  the service.nvram_init / ro.crypto.state / vold.decrypt dance
 *   0x1462  sleep(10), sync(), exit(0)
 */
int main(void)
{
    char nvram_init[DAEMON_PROP_VALUE_MAX] = { 0 };
    char crypto_state[DAEMON_PROP_VALUE_MAX] = { 0 };
    char decrypt[DAEMON_PROP_VALUE_MAX] = { 0 };
    char cmd[256];
    int max_lid;
    int ret;

    thread_list_init();

    memset(cmd, 0, sizeof(cmd));
    strcpy(cmd, "cp fstab* -f /data/nvram/");
    system(cmd);
    memset(cmd, 0, sizeof(cmd));
    strcpy(cmd, "chmod 644 /data/nvram/fstab*");
    system(cmd);

    max_lid = NVM_Init();
    NVRAM_LOGD("Total nvram Lid number is %d", max_lid);
    umask(0);
    if (max_lid == 0) {
        NVRAM_LOGD("Total nvram Lid number is 0");
        exit(1);
    }

    if (nvram_emmc_support() && !Check_UpdateStatus())
        NVRAM_LOGD("fail to check upgrade status in first boot");

    if (!FileOp_RecoveryData())
        NVRAM_LOGD("Bin Region Restore to NvRam Fail");

    if (!Check_FileVerinFirstBoot())
        NVRAM_LOGD("Check FILE_VER in first boot, and fail to generate FILE_VER");

    if (nvram_new_partition_support())
        NVRAM_LOGD("Begin excute customer callback!!!");

    init_callback();
    ret = callback_for_nvram_daemon ? callback_for_nvram_daemon() : -1;
    NVRAM_LOGD("Callback return %d", ret);

    property_get(PROP_NVRAM_INIT, nvram_init, "");
    if (property_get(PROP_CRYPTO_STATE, crypto_state, "") == 0) {
        /* No property service answer at all: fall back to Pre_Ready. */
        NVRAM_LOGD("ro.crypto.state property get fail");
        if (nvram_init[0] == '\0') {
            if (property_set(PROP_NVRAM_INIT, "Pre_Ready") == 0) {
                NVRAM_LOGD("Set Pre_Ready property success");
                if (!init_productinfo_thread())
                    NVRAM_LOGD("init Productinfo thread fail");
            } else {
                NVRAM_LOGD("Set Pre_Ready property failed, %s",
                           strerror(errno));
            }
        } else {
            NVRAM_LOGD("property error, nvram_init property cc=%s",
                       nvram_init);
        }
        goto sleep_and_exit;
    }

    if (strcmp(crypto_state, "unencrypted") == 0) {
        NVRAM_LOGD("enter unencrypted state");
        if (nvram_init[0] != '\0') {
            NVRAM_LOGD("nvram_init property cc=%s", nvram_init);
            goto sleep_and_exit;
        }
        if (property_set(PROP_NVRAM_INIT, "Ready") != 0) {
            NVRAM_LOGD("Set property failed, %s", strerror(errno));
            goto sleep_and_exit;
        }
        NVRAM_LOGD("Set property success");
        if (!init_all_threads())
            NVRAM_LOGD("init all threads fail");
        goto sleep_and_exit;
    }

    NVRAM_LOGD("enter encrypted state");
    property_get(PROP_VOLD_DECRYPT, decrypt, "");
    NVRAM_LOGD("state: %s", decrypt);

    if (strcmp(decrypt, "trigger_restart_framework") == 0) {
        if (property_set(PROP_NVRAM_INIT, "Ready") == 0) {
            NVRAM_LOGD("Set Ready property success");
            if (!init_all_threads())
                NVRAM_LOGD("init all threads fail");
        } else {
            NVRAM_LOGD("Set Ready property failed, %s", strerror(errno));
        }
    } else if (strcmp(decrypt, "trigger_restart_min_framework") == 0) {
        if (property_set(PROP_NVRAM_INIT, "Pre_Ready") == 0) {
            NVRAM_LOGD("Set Pre_Ready property success");
            if (!init_productinfo_thread())
                NVRAM_LOGD("init Productinfo thread fail");
        } else {
            NVRAM_LOGD("Set Pre_Ready property failed, %s", strerror(errno));
        }
    } else {
        if (property_set(PROP_NVRAM_INIT, "Ready") == 0) {
            NVRAM_LOGD("Set Ready property success");
            if (!init_all_threads())
                NVRAM_LOGD("init all threads fail");
        } else {
            NVRAM_LOGD("Set Ready property failed, %s", strerror(errno));
        }
    }

sleep_and_exit:
    NVRAM_LOGD("NVRAM daemon sleep !");
    sleep(10);
    NVRAM_LOGD("NVRAM daemon sync start !");
    sync();
    NVRAM_LOGD("NVRAM daemon sync end !");
    NVRAM_LOGD("NVRAM daemon exits !");
    return 0;
}
