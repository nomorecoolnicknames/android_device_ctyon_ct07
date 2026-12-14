/*
 * libnvram_platform - the platform layout numbers.
 *
 * One exported function.  The stock blob (nvram_platform_callback at 0x71c)
 * stores three constants into the structure the caller passes and logs a line;
 * layout_version and header_offset are left alone.  It reads no property and no
 * file, so there is nothing platform-specific to query: the numbers are fixed
 * for this SoC family.
 */
#include "nvram.h"
#include "nvram_log.h"

int nvram_platform_callback(NVRAM_PLATFORM_T *platform)
{
    NVRAM_LOGD("nvram_layout_callback will run!!!");
    platform->log_block = 2;
    platform->resv_block = 2;
    platform->DM_block = 1;
    return 0;
}
