/*
 * Identity records the binder agent must not write.
 *
 * The stock nvram_agent_binder lets any binder caller write any record in the
 * 74-entry table.  This replacement refuses every write whose target is one of
 * the records that carry per-unit identity data, and logs the refusal.  The
 * evidence for each LID is in spec/nvram_agent_binder.md:
 *
 *   1  /data/nvram/APCFG/APRDEB/BT_Addr          Bluetooth BD address
 *   53 /data/nvram/APCFG/APRDEB/WIFI             Wi-Fi MAC address and config
 *   59 /data/nvram/APCFG/APRDEB/PRODUCT_INFO     proinfo product/serial data
 *
 * The names "IMEI" and "Barcode" from aRecordCallerList are not table entries,
 * so NVM_GetLIDByName() cannot resolve them; they never reach a record write
 * through this agent.  Names are also checked for the three identity records
 * before the lookup so a refusal is logged even for a malformed name.
 */
#ifndef CT07_NVRAM_IDENTITY_H
#define CT07_NVRAM_IDENTITY_H

#include <string.h>

#define CT07_NVRAM_IDENTITY_LID_BT_ADDR      1
#define CT07_NVRAM_IDENTITY_LID_WIFI         53
#define CT07_NVRAM_IDENTITY_LID_PRODUCT_INFO 59

static inline int nvram_agent_is_identity_lid(int lid)
{
    return lid == CT07_NVRAM_IDENTITY_LID_BT_ADDR ||
           lid == CT07_NVRAM_IDENTITY_LID_WIFI ||
           lid == CT07_NVRAM_IDENTITY_LID_PRODUCT_INFO;
}

static inline int nvram_agent_is_identity_name(const char* name)
{
    if (!name || !name[0])
        return 0;
    if (strstr(name, "BT_Addr"))
        return 1;
    if (strstr(name, "PRODUCT_INFO"))
        return 1;
    if (strstr(name, "IMEI") || strstr(name, "Barcode"))
        return 1;
    if (strstr(name, "WIFI_CUSTOM"))
        return 0;
    if (strstr(name, "WIFI"))
        return 1;
    return 0;
}

#endif /* CT07_NVRAM_IDENTITY_H */
