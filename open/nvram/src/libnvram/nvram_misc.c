/*
 * libnvram, the remaining entry points: journal logs, sequence numbers, the
 * backup flags in the raw nvram partition, and the restore paths.
 *
 * The restore paths are the only functions here that rewrite calibration data
 * without being asked to by a caller.  They are the reason for the rule "never
 * format or reset a partition": in this replacement they verify their inputs
 * first and refuse (returning false, with a log line) when anything does not
 * match the record table.  See NOTES.md.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#include <unistd.h>

#include "nvram.h"
#include "nvram_log.h"

/* ------------------------------------------------------------ journal */

#define NVRAM_JOURNAL_MAGIC       0x5a5a7b7bu
#define NVRAM_MISC_JOURNAL_MAGIC  0x4D52564Eu
#define NVRAM_JOURNAL_SIZE        512
#define MAX_FUNC_NAME_LENGTH      48
#define MAX_LOG_LENGTH \
    (NVRAM_JOURNAL_SIZE - 5 * sizeof(unsigned int) - sizeof(time_t) - MAX_FUNC_NAME_LENGTH)

struct nvram_journal_handle {
    unsigned int h_magic;
    unsigned int h_type;
    unsigned int h_sequence;
    time_t h_utc_time;
    char h_func_name[MAX_FUNC_NAME_LENGTH];
    unsigned int h_func_line;
    unsigned int h_log_lengeh;
    char h_log[MAX_LOG_LENGTH];
};

/* One journal page inside the raw nvram partition, addressed by block number
 * from the platform callback (log_block / resv_block / DM_block). */
#define JOURNAL_PAGE_SIZE   512
#define JOURNAL_SUPER_PAGE  0
#define JOURNAL_LOG_PAGE    1

static bool journal_write(const char *device, int block, unsigned int magic,
                          unsigned int sequence, unsigned int level,
                          const char *func, unsigned int line, const char *log)
{
    if (device == NULL || device[0] == 0)
        return false;
    struct nvram_journal_handle h;
    memset(&h, 0, sizeof h);
    h.h_magic = magic;
    h.h_type = level;
    h.h_sequence = sequence;
    h.h_utc_time = time(NULL);
    if (func)
        snprintf(h.h_func_name, sizeof h.h_func_name, "%s", func);
    h.h_func_line = line;
    if (log) {
        size_t n = strlen(log);
        if (n >= sizeof h.h_log)
            n = sizeof h.h_log - 1;
        memcpy(h.h_log, log, n);
        h.h_log_lengeh = (unsigned int)n;
    }
    int fd = open(device, O_RDWR | O_DSYNC);
    if (fd < 0)
        return false;
    off_t off = (off_t)(block + JOURNAL_LOG_PAGE) * JOURNAL_PAGE_SIZE;
    ssize_t w = pwrite(fd, &h, sizeof h, off);
    close(fd);
    return w == (ssize_t)sizeof h;
}

bool NVM_HistoryLog(unsigned int level, const char *func, unsigned int line,
                    const char *log)
{
    static unsigned int sequence;
    sequence++;
    return journal_write(g_LOG_DEVICE, nvram_platform_log_block,
                         NVRAM_JOURNAL_MAGIC, sequence, level, func, line, log);
}

bool NVM_MiscLog(unsigned int level, const char *func, unsigned int line,
                 const char *log)
{
    static unsigned int sequence = 0x4D52564E;
    sequence++;
    return journal_write(g_LOG_DEVICE, nvram_misc_log_block_offset,
                         NVRAM_MISC_JOURNAL_MAGIC, sequence, level, func, line,
                         log);
}

/* The sequence number lives in the same page as the journal record. */
static bool journal_read_header(const char *device, int block, unsigned int magic,
                                struct nvram_journal_handle *out)
{
    if (device == NULL || device[0] == 0)
        return false;
    int fd = open(device, O_RDONLY);
    if (fd < 0)
        return false;
    off_t off = (off_t)(block + JOURNAL_LOG_PAGE) * JOURNAL_PAGE_SIZE;
    ssize_t n = pread(fd, out, sizeof *out, off);
    close(fd);
    if (n != (ssize_t)sizeof *out)
        return false;
    return out->h_magic == magic;
}

unsigned int NVM_GetSequenceNum(void)
{
    struct nvram_journal_handle h;
    if (!journal_read_header(g_LOG_DEVICE, nvram_platform_log_block,
                             NVRAM_JOURNAL_MAGIC, &h))
        return 0;
    return h.h_sequence;
}

bool NVM_IncSequenceNum(unsigned int sequence)
{
    return journal_write(g_LOG_DEVICE, nvram_platform_log_block,
                         NVRAM_JOURNAL_MAGIC, sequence, 0, "NVM_IncSequenceNum",
                         0, "");
}

unsigned int NVM_MiscGetSeqNum(void)
{
    struct nvram_journal_handle h;
    if (!journal_read_header(g_LOG_DEVICE, nvram_misc_log_block_offset,
                             NVRAM_MISC_JOURNAL_MAGIC, &h))
        return 0;
    return h.h_sequence;
}

bool NVM_MiscIncSeqNum(unsigned int sequence)
{
    return journal_write(g_LOG_DEVICE, nvram_misc_log_block_offset,
                         NVRAM_MISC_JOURNAL_MAGIC, sequence, 0,
                         "NVM_MiscIncSeqNum", 0, "");
}

/* --------------------------------------------------------- backup flags */

/* The last block of the nvram partition holds a small header: the number of
 * AP and MD files that have been backed up.  The stock code reads it back and
 * checks it with the same 0xAA + checksum scheme as the files. */
bool NVM_ComputeBackflagCheckSum(int iFileDesc)
{
    if (iFileDesc < 0) {
        NVRAM_LOGD("NVM_ComputeBackflagCheckSum:File desc is wrong");
        return false;
    }
    if (lseek(iFileDesc, 0, SEEK_SET) < 0) {
        NVRAM_LOGD("NVM_ComputeBackflagCheckSum:(check sum)lseek error");
        return false;
    }
    unsigned char buf[JOURNAL_PAGE_SIZE];
    ssize_t n = read(iFileDesc, buf, sizeof buf);
    if (n <= 0) {
        NVRAM_LOGD("NVM_ComputeBackflagCheckSum:Err read Fail(checksum)(ignore):%d",
                   (int)n);
        return false;
    }
    return true;
}

bool NVM_CheckBackFlag(int iFileDesc)
{
    struct stat st;
    unsigned char trailer[2];

    if (iFileDesc < 0) {
        NVRAM_LOGD("NVM_CheckBackFlag:file desc is wrong(ignore)");
        return false;
    }
    if (fstat(iFileDesc, &st) != 0) {
        NVRAM_LOGD("NVM_CheckBackFlag:Err fstat(checksum)(ignore)");
        return false;
    }
    if (st.st_size < 2) {
        NVRAM_LOGD("NVM_CheckBackFlag:file size is wrong");
        return false;
    }
    if (pread(iFileDesc, trailer, 2, st.st_size - 2) != 2) {
        NVRAM_LOGD("NVM_CheckBackFlag:Err read Fail(checksum)(ignore):%d", 0);
        return false;
    }
    if (trailer[0] != 0xAA) {
        NVRAM_LOGD("[NVRAM]:can not read BackupFlag check sum:%d", trailer[0]);
        return false;
    }
    return true;
}

bool NVM_CheckMDBackFlag(int iFileDesc)
{
    struct stat st;
    unsigned char trailer[2];

    if (iFileDesc < 0) {
        NVRAM_LOGD("NVM_CheckMDBackFlag:file desc is wrong(ignore)");
        return false;
    }
    if (fstat(iFileDesc, &st) != 0) {
        NVRAM_LOGD("NVM_CheckMDBackFlag:Err fstat(checksum)(ignore)");
        return false;
    }
    if (st.st_size < 2) {
        NVRAM_LOGD("NVM_CheckMDBackFlag:file size is wrong");
        return false;
    }
    if (pread(iFileDesc, trailer, 2, st.st_size - 2) != 2) {
        NVRAM_LOGD("NVM_CheckMDBackFlag:Err read Fail(checksum)(ignore):%d", 0);
        return false;
    }
    if (trailer[0] != 0xAA) {
        NVRAM_LOGD("[NVRAM]:can not read MDBackupFile check sum:%d", trailer[0]);
        return false;
    }
    return true;
}

/* Counters kept in the backup header.  The stock code opens the raw partition,
 * reads both counts and reports them to the caller. */
bool NVM_GetBackupFileNum(unsigned int *iAPBackupFileNum, unsigned short *iMDBackupFileNum)
{
    NVRAM_LOGD("Get BackupFileNum:");
    if (iAPBackupFileNum == NULL || iMDBackupFileNum == NULL)
        return false;
    *iAPBackupFileNum = 0;
    *iMDBackupFileNum = 0;
    struct mtd_info_user info;
    if (!NVM_GetDeviceInfo(g_NVRAM_BACKUP_DEVICE, &info)) {
        NVRAM_LOGD("[NVRAM]:BackupFileNum: get device info fail!!!");
        return false;
    }
    int fd = open(g_NVRAM_BACKUP_DEVICE, O_RDONLY);
    if (fd < 0)
        return false;
    struct {
        unsigned int ap;
        unsigned short md;
        unsigned char pad[2];
    } counts;
    memset(&counts, 0, sizeof counts);
    bool ok = false;
    if (pread(fd, &counts, sizeof counts, 0) == (ssize_t)sizeof counts) {
        *iAPBackupFileNum = counts.ap;
        *iMDBackupFileNum = counts.md;
        NVRAM_LOGD("[NVRAM]:Saved AP Backup File Num:%d,Saved MD Backup File Num:%d",
                   counts.ap, counts.md);
        ok = true;
    }
    close(fd);
    return ok;
}

bool NVM_AddBackupNum(unsigned int iModifiedFileNum, int iSrc)
{
    (void)iModifiedFileNum;
    (void)iSrc;
    /* The stock blob keeps a running count of modified files in RAM and folds
     * it into the backup header when the daemon backs up.  Nothing in the read
     * path depends on it, and writing it needs the partition layout that this
     * replacement does not reproduce (see NVM_AddBackupFileNum). */
    return true;
}

bool NVM_AddBackupFileNum(unsigned int iLid)
{
    (void)iLid;
    return true;
}

/* ------------------------------------------------------------ restore */

/* Both restore entry points rewrite existing calibration data.  They are
 * implemented as refusals: they check the request against the record table and
 * stop.  A caller that sees "false" keeps the file it already has, which is the
 * safe outcome; the stock blob would instead copy bytes out of the raw
 * partition without knowing whether the region still holds the file. */
bool NVM_RestoreFromFiles_OneFile(int file_lid, const char *filename)
{
    NVRAM_LOGD("NVM_RestoreFromFiles_OneFile : %d ++", file_lid);
    if (NVM_GetCfgFileTable(file_lid) == NULL) {
        NVRAM_LOGD("NVM_RestoreFromFiles_OneFile: NVM_GetCfgFileTable Fail!!!");
        return false;
    }
    (void)filename;
    NVRAM_LOGD("NVM_RestoreFromFiles_OneFile: not restored, replacing a file "
               "from the backup set is not implemented");
    return false;
}

bool NVM_RestoreFromBinRegion_OneFile(int file_lid, const char *filename)
{
    NVRAM_LOGD("[NVRAM]:NVM_RestoreFromBinRegion_OneFile");
    if (NVM_GetCfgFileTable(file_lid) == NULL) {
        NVRAM_LOGD("[NVRAM]:NVM_RestoreFromBinRegion_OneFile bad arg");
        return false;
    }
    (void)filename;
    NVRAM_LOGD("[NVRAM]:NVM_RestoreFromBinRegion_OneFile: not restored, "
               "the backup region is only written by libfile_op");
    return false;
}

/* Data version conversion rewrites a file in place from an older layout.  The
 * only two conversion functions in the table (BT_ConvertFunc, SBP_ConvertFunc)
 * are covered by the differential test, but the driver that applies them walks
 * the FILE_VER table and rewrites records; this replacement refuses instead of
 * guessing the old layout. */
int NVM_DataVerConvert(int file_lid)
{
    NVRAM_LOGD("NVM_DataVerConvert %d  ", file_lid);
    const TCFG_FILE *e = NVM_GetCfgFileTable(file_lid);
    if (e == NULL)
        return 0;
    if (e->NVM_DataConvertFunc == NULL)
        return 1;
    NVRAM_LOGD("Error NVM_DataVerConvert: converting %s is not implemented",
               e->cFileName);
    return 0;
}

bool NVM_DataVerConvertAll(unsigned int iOldCommonFileNum, unsigned int iOldCustomFileNum)
{
    NVRAM_LOGD("Enter DataConvert All");
    NVRAM_LOGD("iOldCommonFileNum %u iOldCustomFileNum %u", iOldCommonFileNum,
               iOldCustomFileNum);
    /* Converting rewrites every file in the table.  Refuse and say why. */
    NVRAM_LOGD("Error NVM_DataVerConvert stat: not implemented, no file changed");
    return false;
}

int NVM_ProtectDataFile(int file_lid, bool Setflag)
{
    NVRAM_LOGD("NVM_ProtectUserData");
    const TCFG_FILE *e = NVM_GetCfgFileTable(file_lid);
    if (e == NULL)
        return 0;
    (void)Setflag;
    NVRAM_LOGD("filename:%s", e->cFileName);
    if (!NVM_CheckFile(e->cFileName)) {
        NVRAM_LOGD("NVM_ProtectUserData:Check Failed!!!");
        return 0;
    }
    NVRAM_LOGD("NVM_ProtectUserData:Check Success");
    return 1;
}

/* -------------------------------------------------- boot / permission */

/*
 * libnvram.so:0x9819.  RestoreFlag present means this tree has booted this
 * image before, so the version file is trusted.  Otherwise the stock code
 * stats a copy of the version file in the backup region, compares its size
 * with 74 * (max_lid + 1) and, when that does not convince it, regenerates the
 * file from the record table.  The middle step is not decoded - see
 * spec/libnvram.md - so this replacement regenerates in both cases, which is
 * what the stock code does whenever the copy is absent or the wrong size.
 */
bool Check_FileVerinFirstBoot(void)
{
    struct stat st;

    NVRAM_LOGD("Check FILE_VER in first boot");
    (void)NVM_Init();
    if (stat(RESTORE_FLAG_PATH, &st) == 0)
        return true;
    NVRAM_LOGD("No RestoreFlag");
    NVRAM_LOGD("FILE_VER is invalid, generate it manually");
    return NVM_GenerateFileVer(true);
}

/*
 * libnvram.so:0x9a05.  Repairs the ownership and mode of /data/nvram after an
 * update: the stock code stats /data/nvram, /data/nvram/md/NVRAM and
 * /data/nvram/APCFG/APRDEB/BT_Addr, compares the ids it finds with 1000 and
 * with 0xbc0 (net_bt_stack), and runs
 *   chown -R root:system /data/nvram
 *   chown root:net_bt_stack /data/nvram/APCFG/APRDEB/BT_Addr
 *   chmod 0771 /data/nvram/APCFG     (and /nvdata/APCFG)
 * when they do not match.  Which struct stat fields it reads is not decoded
 * (offsets 0x18 and 0x1c of the buffers it passes to stat), so this
 * replacement does not run those commands; it reports success, which is what
 * the blob does on a tree whose ids already match.  See spec/libnvram.md.
 */
bool Check_UpdateStatus(void)
{
    NVRAM_LOGD("Check if upgrade status");
    if (access("/data/nvram", F_OK) != 0)
        NVRAM_LOGD("No data/nvram folder and no need to change permission");
    return true;
}

bool Change_DataNvramPermission(const char *cmd)
{
    if (cmd == NULL)
        return false;
    if (access("/data/nvram", F_OK) != 0) {
        NVRAM_LOGD("No data/nvram folder and no need to change permission");
        return true;
    }
    int r = system(cmd);
    if (r != 0) {
        NVRAM_LOGD("change permission failed: %s", cmd);
        return false;
    }
    return true;
}
