/*
 * libnvram_daemon_callback - the hook nvram_daemon runs after its restore step.
 *
 * The stock library exports two functions: my_callback(), which logs and
 * returns 0, and init_callback(), which stores my_callback in the
 * callback_for_nvram_daemon variable that libcustom_nvram exports.
 */
#include "nvram.h"
#include "nvram_log.h"

int my_callback(void)
{
    NVRAM_LOGD("nvram daemon callback will run!!!");
    return 0;
}

int init_callback(void)
{
    callback_for_nvram_daemon = my_callback;
    return 0;
}
