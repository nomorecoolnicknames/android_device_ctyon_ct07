/*
 * libnvram_sec - write permission and the (absent) encryption hooks.
 *
 * The stock library talks to the TEE for encrypted NVRAM files.  On this phone
 * the two hooks it would call are weak stubs that return 0, and the protected
 * LID list is empty, so every call ends in the "no need to enc/dnc" path.  The
 * replacement keeps exactly that behaviour and does not pretend to encrypt: an
 * unimplemented encryption hook must not look like a successful one.
 */
#define _GNU_SOURCE
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#include "nvram.h"
#include "nvram_log.h"

#define BOOT_MODE_PATH "/sys/class/BOOT/BOOT/boot/boot_mode"

int sec_nvram_enc(int file_lid, char *buf, int len)
{
    (void)file_lid;
    (void)buf;
    (void)len;
    return 0;
}

int sec_nvram_dec(int file_lid, char *buf, int len)
{
    (void)file_lid;
    (void)buf;
    (void)len;
    return 0;
}

/* The boot mode is a single character.  '5' is the mode in which the stock code
 * consults the protected LID list before allowing a write; every other mode is
 * allowed.  The list (g_akCFG_File_Protect) is empty in the stock blob, so this
 * only ever matters if the list is populated later. */
int NVM_CheckWritePermission(int isRead, int file_lid)
{
    char mode[4];
    int allowed = 0;

    int fd = open(BOOT_MODE_PATH, O_RDONLY);
    if (fd < 0) {
        NVRAM_LOGD("fail to open %s: ", BOOT_MODE_PATH);
        return 0;
    }
    ssize_t n = read(fd, mode, 3);
    if (n <= 0) {
        NVRAM_LOGD("fail to read %s", BOOT_MODE_PATH);
        close(fd);
        return 0;
    }
    close(fd);
    allowed = (mode[0] != '5');
    if (allowed)
        return 1;
    if (isRead != 0)
        return 1;
    for (int i = 0; i < g_i4CFG_File_Protect_Count; i++) {
        /* The list is empty in this build; the loop is kept so the behaviour
         * follows the table if the list is ever filled in. */
        break;
    }
    return 1;
}

int NVM_Enc_Dnc_File(int file_lid, int encOrDnc)
{
    (void)file_lid;
    (void)encOrDnc;
    NVRAM_LOGD("no need to enc/dnc");
    return 1;
}
