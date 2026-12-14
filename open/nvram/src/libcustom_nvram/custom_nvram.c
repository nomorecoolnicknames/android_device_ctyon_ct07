/*
 * libcustom_nvram - the NVRAM record table and the per-platform defaults.
 *
 * The table itself lives in records.c, which is generated from the stock blob.
 * This file holds the behaviour: the platform feature switches the rest of the
 * stack asks about, the two data conversion hooks named by the table, and the
 * BT-radio default record.
 *
 * Evidence for every function is in spec/libcustom_nvram.spec.md.
 */
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <cutils/properties.h>

#include "nvram_records.h"
#include "nvram_log.h"

/* The ten 64-byte BT radio defaults, one per combo chip, generated from the
 * stock blob.  nvram_bt_default_value() picks one by "persist.mtk.wcn.combo.chipid". */
struct bt_chip_default {
    int chip_id;
    const unsigned char *rec;
};
extern const struct bt_chip_default g_bt_chip_defaults[];
extern const int g_bt_chip_default_count;

/* Platform switches.
 *
 * nvram_emmc_support, nvram_evdo_support and nvram_new_partition_support are
 * `movs r0,#1; bx lr` in the stock blob (all three aliased at 0x194e);
 * nvram_md5_support, nvram_ecci_c2k_support and nvram_multi_storage_support are
 * `movs r0,#0; bx lr` (all three aliased at 0x1b98).  They ignore the property
 * values entirely, so the replacement returns constants as well.
 */
int nvram_emmc_support(void) { return 1; }
int nvram_evdo_support(void) { return 1; }
int nvram_new_partition_support(void) { return 1; }
int nvram_md5_support(void) { return 0; }
int nvram_ecci_c2k_support(void) { return 0; }
int nvram_multi_storage_support(void *platform)
{
    (void)platform;
    return 0;
}

/* Table entry 1 (BT_Addr) names this as its conversion function.  It is called
 * when the on-disk record was written by an older layout: oldid is the version
 * found on disk, newid the version the table expects.  The stock code only
 * handles "from version 0 to version 1", which copies the first 30 bytes of the
 * old ap_nvram_btradio_struct and zeroes the remaining 34 (0x1e..0x3f).
 */
int BT_ConvertFunc(int oldid, int newid, char *src, char *dst)
{
    if (src == NULL || dst == NULL)
        return 0;
    if (oldid != 0)
        return 0;
    if (newid != 1)
        return 0;

    memcpy(dst, src, 28);
    memcpy(dst + 28, src + 28, 2);
    memset(dst + 30, 0, 34);
    return 1;
}

/* Conversion function of table entry 25 (MD_SBP).  Version 0 -> 1 copies the
 * first two words of the old record and fills the new fields with the version
 * numbers.  Returns the new version, or 0 when it does not apply.
 */
int SBP_ConvertFunc(int oldid, int newid, char *src, char *dst)
{
    if (src == NULL || dst == NULL)
        return 0;
    if (oldid != 0)
        return 0;
    if (newid != 1)
        return 0;

    int s0 = *(int *)(src + 0);
    int s1 = *(int *)(src + 4);
    NVRAM_LOGD("SBP_ConvertFunc curid:%d, newid:%d, src[0]:%d, src[1]:%d",
               oldid, newid, s0, s1);

    *(int *)(dst + 0x00) = s0;
    *(int *)(dst + 0x04) = s1;
    *(int *)(dst + 0x08) = oldid;
    *(int *)(dst + 0x0c) = newid;
    *(int *)(dst + 0x10) = oldid;
    *(int *)(dst + 0x14) = newid;
    NVRAM_LOGD("SBP_ConvertFunc data[%d]:%d, data[%d]:%d", 0, s0, 1, s1);
    return newid;
}

/* Fill *dst with the 64-byte ap_nvram_btradio_struct that matches the combo
 * chip this phone has.  The chip id comes from a property, and the stock code
 * retries ten times with a 500 ms sleep before giving up, because the property
 * is set late by the connectivity init.  Returns 1 on success, 0 otherwise.
 */
int nvram_bt_default_value(void *dst)
{
    char value[PROPERTY_VALUE_MAX];
    int retry = 0;
    unsigned int chip = 0;

    for (;;) {
        int len = property_get("persist.mtk.wcn.combo.chipid", value, NULL);
        if (len > 0 && strcmp(value, "-1") != 0) {
            chip = (unsigned int)strtoul(value, NULL, 16);
            break;
        }
        if (++retry >= 10) {
            NVRAM_LOGD("Get combo chip id fails!");
            return 0;
        }
        usleep(500000);
    }
    NVRAM_LOGD("Combo chip id %x", chip);

    for (int i = 0; i < g_bt_chip_default_count; i++) {
        if ((unsigned int)g_bt_chip_defaults[i].chip_id == chip) {
            memcpy(dst, g_bt_chip_defaults[i].rec, 64);
            return 1;
        }
    }
    NVRAM_LOGD("Unknown combo chip id");
    return 0;
}
