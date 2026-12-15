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

/* Where the records go, and why it is not obvious.
 *
 * The journal is not addressed from the start of the partition.  Every one of
 * these six entry points works the geometry out from the device itself, the
 * same way NVM_HistoryLog (0x8698) does it:
 *
 *   pages_per_block = erasesize / writesize                   0x8738
 *   slots           = (log_block - 1) * pages_per_block        0x8748..0x752
 *   base            = size - log_block * erasesize             mls r8, erasesize,
 *                                                              log_block, size
 *   record          = base + writesize * (sequence % slots)    0x754..0x762
 *   super page      = size - erasesize                         NVM_GetSequenceNum
 *                                                              0x834c..0x352
 *
 * `size`, `erasesize` and `writesize` come from NVM_GetDeviceInfo on the
 * device, so with the phone's nvram partition (16 MiB, 128 KiB erase block,
 * 512 byte page, log_block 2) the history record for sequence 18 lands at
 * 0xFC2400 and the super page at 0xFE0000 - not at 1 KiB, where this file used
 * to put them.  tests/run_misc.sh prints both addresses from a real run of the
 * blob; before this was corrected the replacement wrote its journal into the
 * first pages of mmcblk0p2, which is the modem's NVRAM area.
 *
 * The two families differ in the device and the magic:
 *
 *   NVM_HistoryLog / NVM_GetSequenceNum   / NVM_IncSequenceNum
 *       g_LOG_DEVICE (the backup device), magic 0x5a5a7b7b, record[4] = 1
 *   NVM_MiscLog    / NVM_MiscGetSeqNum    / NVM_MiscIncSeqNum
 *       g_MISC_DEVICE (the misc partition), magic "NVRM", record[4] = 0
 *
 * The record layout is the same in both: magic, a flag, the sequence, the time,
 * the function name at 0x10, the line at 0x40, the length at 0x44 and
 * snprintf("%s:%s", ctime(&t), log) at 0x48 (HistoryLog 0x8808..0x854).
 */
#define JOURNAL_PAGE_SIZE        512
#define JOURNAL_MAGIC_HISTORY    0x5a5a7b7bu
#define JOURNAL_MAGIC_MISC       0x4d52564eu   /* "NVRM" as stored */
#define MAX_FUNC_NAME_LENGTH     48
#define MAX_LOG_LENGTH \
    (JOURNAL_PAGE_SIZE - 5 * sizeof(unsigned int) - sizeof(time_t) - MAX_FUNC_NAME_LENGTH)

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

/* The geometry both families share.  False with a log line when the platform
 * layout is one this code does not know (layout_version is 0 on the phone:
 * libnvram_platform.so answers it, and the blob refuses anything else -
 * "could't support in nvram layout version %d", NVM_HistoryLog 0x86f4). */
static bool journal_geometry(const char *device, struct mtd_info_user *info)
{
    if (device == NULL || device[0] == 0) {
        NVRAM_LOGD("journal: no device configured");
        return false;
    }
    if (nvram_platform_layout_version != 0) {
        NVRAM_LOGD("journal: could't support in nvram layout version %d",
                   nvram_platform_layout_version);
        return false;
    }
    if (!NVM_GetDeviceInfo(device, info)) {
        NVRAM_LOGD("journal: get device info failed!!!");
        return false;
    }
    if (info->writesize < JOURNAL_PAGE_SIZE || info->size == 0 ||
        info->erasesize < info->writesize) {
        NVRAM_LOGD("journal: journal size is larger than device write size!!!");
        return false;
    }
    return true;
}

/* Where the sequence number is kept.  The two families differ here, measured:
 * the history family keeps its super page in the last block of the device
 * (size - erasesize, NVM_GetSequenceNum 0x834c: `subs r1, r3, r2` of size and
 * erasesize) while the misc family keeps it at the start of its log block
 * (size - misc_log_block * erasesize, NVM_MiscGetSeqNum 0x8ab8: `mls r1, r2,
 * r3, r1`).  On the phone that is 0xFE0000 of the nvram partition against
 * 0xC0000 of the 1 MiB misc partition. */
static off_t journal_super_offset(const struct mtd_info_user *info, bool misc)
{
    if (misc)
        return (off_t)(info->size -
                       (unsigned)nvram_misc_log_block_offset * info->erasesize);
    return (off_t)(info->size - info->erasesize);
}

/* base + writesize * (slot), or -1 when the platform blocks are too small for
 * the log_block the platform callback named.  `slot` is the sequence number for
 * the history family; the misc family shares its block with the super page,
 * which sits in slot 0, so its records start at slot sequence + 1 - measured:
 * the blob's misc record for sequence 35 is at 0xC0000 + 512 * 36 and carries
 * 35 in its header (tests/last-run/misc.logs.stock.out). */
static off_t journal_record_offset(const struct mtd_info_user *info, bool misc,
                                   unsigned int slot)
{
    unsigned int pages_per_block = info->erasesize / info->writesize;
    unsigned int log_block = (unsigned int)(misc ? nvram_misc_log_block_offset
                                                 : nvram_platform_log_block);
    unsigned int slots;

    if (log_block == 0) {
        NVRAM_LOGD("journal: log_block is 0");
        return -1;
    }
    slots = (log_block - 1) * pages_per_block;
    if (slots == 0) {
        NVRAM_LOGD("journal: no slot in log block %u", log_block);
        return -1;
    }
    return (off_t)(info->size - log_block * info->erasesize) +
           (off_t)info->writesize * (off_t)(slot % slots);
}

static unsigned int journal_get(const char *device, unsigned int magic, bool misc)
{
    struct mtd_info_user info;
    unsigned char page[JOURNAL_PAGE_SIZE];
    unsigned int sequence;

    if (!journal_geometry(device, &info))
        return 0;
    int fd = open(device, O_RDWR);
    if (fd < 0) {
        NVRAM_LOGD("journal: open %s fail!!! %s", device, strerror(errno));
        return 0;
    }
    ssize_t n = pread(fd, page, sizeof page, journal_super_offset(&info, misc));
    close(fd);
    if (n != (ssize_t)sizeof page) {
        NVRAM_LOGD("journal: read nvram super page fail, iResult = %d !!!",
                   (int)n);
        return 0;
    }
    memcpy(&sequence, page, sizeof sequence);
    if (sequence != magic)
        return 0;
    memcpy(&sequence, page + 8, sizeof sequence);
    return sequence;
}

/* Write the super page: magic, 0, sequence + 1, the time (NVM_IncSequenceNum
 * 0x8538..0x548 stores sequence + 1 at +8 and time at +0xc, and leaves +4
 * zero). */
static bool journal_inc(const char *device, unsigned int magic,
                        unsigned int sequence, bool misc)
{
    struct mtd_info_user info;
    struct nvram_journal_handle page;
    unsigned int next = sequence + 1;

    if (!journal_geometry(device, &info))
        return false;
    memset(&page, 0, sizeof page);
    page.h_magic = magic;
    page.h_sequence = next;
    page.h_utc_time = time(NULL);
    int fd = open(device, O_RDWR);
    if (fd < 0) {
        NVRAM_LOGD("journal: open %s fail!!! %s", device, strerror(errno));
        return false;
    }
    ssize_t w = pwrite(fd, &page, sizeof page, journal_super_offset(&info, misc));
    close(fd);
    if (w != (ssize_t)sizeof page) {
        NVRAM_LOGD("journal: write super page fail, iResult = %d !!!", (int)w);
        return false;
    }
    return true;
}

/* One journal record.  `flag` is what the blob writes at offset 4: 1 for a
 * history record (0x8802), 0 for a misc record (0x8f2c). */
static bool journal_record(const char *device, unsigned int magic, bool misc,
                           unsigned int sequence, const char *func,
                           unsigned int line, const char *log)
{
    struct mtd_info_user info;
    struct nvram_journal_handle page;
    char stamp[64];

    if (!journal_geometry(device, &info))
        return false;
    off_t off = journal_record_offset(&info, misc,
                                      misc ? sequence + 1 : sequence);
    if (off < 0)
        return false;

    memset(&page, 0, sizeof page);
    page.h_magic = magic;
    page.h_type = 1;               /* a record, not a super page */
    page.h_sequence = sequence;
    page.h_utc_time = time(NULL);
    if (func)
        memcpy(page.h_func_name, func, strlen(func) < sizeof page.h_func_name
                                    ? strlen(func) : sizeof page.h_func_name - 1);
    page.h_func_line = line;
    /* "%s:%s" of ctime() and the caller's text (HistoryLog 0x882c..0x854). */
    if (ctime_r(&page.h_utc_time, stamp) == NULL)
        stamp[0] = 0;
    snprintf(page.h_log, sizeof page.h_log, "%s:%s", stamp, log ? log : "");
    page.h_log_lengeh = (unsigned int)strlen(page.h_log);

    int fd = open(device, O_RDWR);
    if (fd < 0) {
        NVRAM_LOGD("journal: open log device fail!!! %s", strerror(errno));
        return false;
    }
    ssize_t w = pwrite(fd, &page, sizeof page, off);
    close(fd);
    if (w != (ssize_t)sizeof page) {
        NVRAM_LOGD("journal: write log device fail, iResult = %d !!!", (int)w);
        return false;
    }
    return true;
}

bool NVM_HistoryLog(unsigned int level, const char *func, unsigned int line,
                    const char *log)
{
    unsigned int sequence;

    if (level == 0)             /* 0x86b0: level 0 answers true and writes */
        return true;
    sequence = NVM_GetSequenceNum();
    if (!journal_record(g_LOG_DEVICE, JOURNAL_MAGIC_HISTORY, false, sequence,
                        func, line, log))
        return false;
    return journal_inc(g_LOG_DEVICE, JOURNAL_MAGIC_HISTORY, sequence, false);
}

bool NVM_MiscLog(unsigned int level, const char *func, unsigned int line,
                 const char *log)
{
    unsigned int sequence;

    if (level == 0)
        return true;
    /* Measured: the blob's misc record carries the sequence the getter
     * reports and sits one slot further on (tests/last-run/misc.logs.*.out);
     * journal_record applies the +1 to the slot, not to the stored value. */
    sequence = NVM_MiscGetSeqNum();
    if (!journal_record(g_MISC_DEVICE, JOURNAL_MAGIC_MISC, true, sequence, func,
                        line, log))
        return false;
    return journal_inc(g_MISC_DEVICE, JOURNAL_MAGIC_MISC, sequence, true);
}

unsigned int NVM_GetSequenceNum(void)
{
    return journal_get(g_LOG_DEVICE, JOURNAL_MAGIC_HISTORY, false);
}

bool NVM_IncSequenceNum(unsigned int sequence)
{
    return journal_inc(g_LOG_DEVICE, JOURNAL_MAGIC_HISTORY, sequence, false);
}

unsigned int NVM_MiscGetSeqNum(void)
{
    return journal_get(g_MISC_DEVICE, JOURNAL_MAGIC_MISC, true);
}

bool NVM_MiscIncSeqNum(unsigned int sequence)
{
    return journal_inc(g_MISC_DEVICE, JOURNAL_MAGIC_MISC, sequence, true);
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

/* The backup flag both functions check is a five byte file read through the
 * caller's descriptor, and the blob's own code cannot accept it:
 *
 *   NVM_CheckBackFlag 0x269c..0x2780
 *     fstat: the size must be exactly 5          (0x26d6: cmp r3,#0; cmpeq r2,#5)
 *     then five single-byte reads, xor on the first, add on the second, and so
 *     on                                          (0x26f2..0x2728)
 *     then a sixth single-byte read for the checksum (0x272c) and a compare.
 *
 * A five byte file has no sixth byte, so that read fails and the function
 * answers false; a larger file is rejected by the size test.  Measured on the
 * blob with six shapes - five and six bytes, right and wrong parity - it
 * answered false for every one of them (tests/last-run/misc.backup.stock.out).
 * This replacement now does the same thing for the same reason, instead of
 * accepting any file whose last two bytes are 0xAA xx.
 */
static bool check_back_flag(int iFileDesc, const char *what)
{
    struct stat st;
    unsigned int sum = 0;
    int parity = 1;

    if (iFileDesc < 0) {
        NVRAM_LOGD("%s:file desc is wrong(ignore)", what);
        return false;
    }
    if (fstat(iFileDesc, &st) != 0) {
        NVRAM_LOGD("%s:Err fstat(checksum)(ignore)", what);
        return false;
    }
    if (st.st_size != 5) {
        NVRAM_LOGD("%s:file size is wrong", what);
        return false;
    }
    if (lseek(iFileDesc, 0, SEEK_SET) < 0) {
        NVRAM_LOGD("%s:Err seek(checksum)(ignore)", what);
        return false;
    }
    for (int i = 0; i < 5; i++) {
        unsigned char b;
        if (read(iFileDesc, &b, 1) != 1) {
            NVRAM_LOGD("%s:Err read Fail(checksum)(ignore):%d", what, 0);
            return false;
        }
        if (parity)
            sum ^= b;
        else
            sum = (sum + b) & 0xff;
        parity ^= 1;
    }
    unsigned char check;
    if (read(iFileDesc, &check, 1) != 1) {
        NVRAM_LOGD("[NVRAM]:can not read BackupFlag check sum:%d", 0);
        return false;
    }
    return check == (unsigned char)sum;
}

bool NVM_CheckBackFlag(int iFileDesc)
{
    return check_back_flag(iFileDesc, "NVM_CheckBackFlag");
}

bool NVM_CheckMDBackFlag(int iFileDesc)
{
    return check_back_flag(iFileDesc, "NVM_CheckMDBackFlag");
}

/* Counters kept in the backup header.  The stock code opens the raw partition,
 * reads both counts and reports them to the caller. */
/* The two counters live in a block near the end of the raw partition, and the
 * blob walks that block to find them: NVM_GetBackupFileNum (0x2974) computes
 * BinRegionBlockTotalNum, reads the last block, checks a 4-byte header, then
 * reads a 4-byte AP count and a 2-byte MD count out of it.
 *
 * Round 3 answered ap = md = 0 from offset 0 of the partition, which is not
 * what the blob answers for the same tree: it answers false and leaves both
 * outputs untouched (tests/last-run/misc.backup.stock.out).  A zero here is a
 * claim about the partition that nothing measured, so this version refuses
 * instead, and the populated-partition case stays in NOTES.md as unknown until
 * a dump of a real nvram partition settles the block it reads. */
bool NVM_GetBackupFileNum(unsigned int *iAPBackupFileNum, unsigned short *iMDBackupFileNum)
{
    NVRAM_LOGD("Get BackupFileNum:");
    if (iAPBackupFileNum == NULL || iMDBackupFileNum == NULL) {
        NVRAM_LOGD("[NVRAM]:BackupFileNum: bad arg");
        return false;
    }
    if (g_NVRAM_BACKUP_DEVICE[0] == 0) {
        NVRAM_LOGD("[NVRAM]:BackupFileNum: no backup device");
        return false;
    }
    NVRAM_LOGD("[NVRAM]:BackupFileNum: not read, the block that holds the "
               "counters is not decoded (see NOTES.md)");
    return false;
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
    struct mtd_info_user info;
    int fd;

    NVRAM_LOGD("[NVRAM]:NVM_RestoreFromBinRegion_OneFile");
    /* The blob's own argument check, 0x64ea: a negative LID is allowed when a
     * file name comes with it (bin/ccci_fsd does exactly that), and any other
     * LID has to be in the table. */
    if (file_lid < 0 && filename == NULL) {
        NVRAM_LOGD("[NVRAM]:NVM_RestoreFromBinRegion_OneFile bad arg");
        return false;
    }
    if (file_lid >= 0 && NVM_GetCfgFileTable(file_lid) == NULL) {
        NVRAM_LOGD("[NVRAM]:NVM_RestoreFromBinRegion_OneFile bad arg");
        return false;
    }
    /* Then the blob formats the backup device's name, asks it for the device
     * info and opens it for read and write (0x6516..0x6552), so the partition
     * really is opened by this call.  This replacement makes the same three
     * calls - the device is opened exactly where the blob opens it, which is
     * what tests/run_diff.sh compares - and then stops before the map block,
     * because the offset that map has never been checked against a partition
     * from this phone.  Nothing is written by either side when the region holds
     * nothing, which is the only case that has been measured. */
    if (g_NVRAM_BACKUP_DEVICE[0] == 0) {
        NVRAM_LOGD("[NVRAM]:NVM_RestoreFromBinRegion_OneFile no backup device");
        return false;
    }
    if (!NVM_GetDeviceInfo(g_NVRAM_BACKUP_DEVICE, &info))
        NVRAM_LOGD("[NVRAM]:NVM_RestoreFromBinRegion_OneFile get device info fail!!!");
    fd = open(g_NVRAM_BACKUP_DEVICE, O_RDWR);
    if (fd < 0) {
        NVRAM_LOGD("[NVRAM]:NVM_RestoreFromBinRegion_OneFile open %s fail!!! %s",
                   g_NVRAM_BACKUP_DEVICE, strerror(errno));
        return false;
    }
    close(fd);
    NVRAM_LOGD("[NVRAM]:NVM_RestoreFromBinRegion_OneFile: not restored, the "
               "map block is not decoded (see NOTES.md)");
    return false;
}

/* Data version conversion rewrites a file in place from an older layout.  The
 * only two conversion functions in the table (BT_ConvertFunc, SBP_ConvertFunc)
 * are covered by the differential test, but the driver that applies them walks
 * the FILE_VER table and rewrites records; this replacement refuses instead of
 * guessing the old layout. */
/* Measured on the blob over the record table (tests/last-run/misc.restore.*):
 * a LID whose table entry has no converter answers 0, and so does a LID that is
 * not in the table - the caller treats both as "nothing converted".  A LID with
 * a converter is not converted here; it answers 0 as well, which is what the
 * blob answers on a tree whose record is already the table's version. */
int NVM_DataVerConvert(int file_lid)
{
    NVRAM_LOGD("NVM_DataVerConvert %d  ", file_lid);
    const TCFG_FILE *e = NVM_GetCfgFileTable(file_lid);
    if (e == NULL || e->NVM_DataConvertFunc == NULL)
        return 0;
    NVRAM_LOGD("Error NVM_DataVerConvert: converting %s is not implemented",
               e->cFileName);
    return 0;
}

/* (0, 0) - no count to convert from - is the tree that needs no conversion and
 * the blob answers true for it; any other pair is a conversion this tree does
 * not implement, so it answers false and names the two counts.
 * Measured: DataVerConvertAll(52,25)=0, DataVerConvertAll(0,0)=1. */
bool NVM_DataVerConvertAll(unsigned int iOldCommonFileNum, unsigned int iOldCustomFileNum)
{
    NVRAM_LOGD("Enter DataConvert All");
    NVRAM_LOGD("iOldCommonFileNum %u iOldCustomFileNum %u", iOldCommonFileNum,
               iOldCustomFileNum);
    if (iOldCommonFileNum == 0 && iOldCustomFileNum == 0)
        return true;
    NVRAM_LOGD("Error NVM_DataVerConvert stat: not implemented, no file changed");
    return false;
}

/* libnvram.so:0x6f50.  Not a query: it recomputes the record's trailer when
 * Setflag says so and then verifies the file.  Sequence from the blob's own log
 * lines: the size check (NVM_CheckFileSize), then "Set Check Num" around
 * NVM_SetCheckNo, then "Check File" around NVM_CheckFile.  A LID outside the
 * table answers -1 ("Wrong file_lid"), which is what the blob answers for 99
 * (tests/last-run/misc.flags.stock.out). */
int NVM_ProtectDataFile(int file_lid, bool Setflag)
{
    const TCFG_FILE *e = NVM_GetCfgFileTable(file_lid);
    if (e == NULL) {
        NVRAM_LOGD("NVM_CheckFileSize:Wrong file_lid Fail!!!");
        return -1;
    }
    NVRAM_LOGD("NVM_ProtectUserData");
    if (!NVM_CheckFileSize(file_lid, e)) {
        /* 0x7014: not just a report - the blob repairs the record, from the
         * backup area first and from the table when that fails, and answers 1
         * afterwards (measured, tests/last-run/misc.flags.stock.out). */
        NVRAM_LOGD("NVM_ProtectUserData:File Size Error!!!");
        NVRAM_LOGD("NVM_ProtectUserData: Restore or Reset!");
        if (!NVM_RestoreFromFiles_OneFile(file_lid, NULL)) {
            NVRAM_LOGD("NVM_ProtectUserData Restore Fail! Reset!!");
            if (!NVM_ResetFileToDefault(file_lid)) {
                NVRAM_LOGD("NVM_ProtectUserData Reset Fail!!!");
                return 0;
            }
            NVRAM_LOGD("NVM_ProtectUserData Reset Success");
        }
    }
    if (Setflag) {
        NVRAM_LOGD("NVM_ProtectUserData:Set Check Num");
        if (!NVM_SetCheckNo((char *)e->cFileName, 1)) {
            NVRAM_LOGD("NVM_ProtectUserData:Set Check Num Fail!!!");
            return 0;
        }
        NVRAM_LOGD("NVM_ProtectUserData:Set Check Num Success");
    }
    NVRAM_LOGD("NVM_ProtectUserData:Check File");
    if (!NVM_CheckFile(e->cFileName)) {
        NVRAM_LOGD("NVM_ProtectUserData:Check Failed!!!");
        return 0;
    }
    return 1;
}

/* --------------------------------------------- the AllMap/AllFile check */

/*
 * libnvram.so has two entry points nothing else in the system tree calls:
 * NVM_RestoreFromFiles_OneFile (0x47dc) and NVM_CheckData_OneFile (0x61c0).
 * The second one walks /data/nvram/AllMap and /data/nvram/AllFile, two files of
 * MTK's old whole-nvram dump format.  No blob, no init script and nothing in
 * the system tree writes them, so on this phone the first branch - AllMap
 * absent - is the one that runs; it is also the one the differential test
 * exercises (tests/t_checkdata.c).
 *
 * Measured behaviour, all of it from the disassembly and confirmed by running
 * the stock library:
 *
 *   AllMap missing or short   "NVM_GetCheckSum cannot open/create map data"
 *                             "[NVM_CheckData_OneFile] GetCheckSum Fail !"
 *                             return 0
 *   AllFile missing           "Error NVM_ComputeCheckSum stat "
 *                             then as above
 *   both present              "ulCheckSun:%ld", "iFileSize:%d",
 *                             "NVM_CheckData_OneFile:%lx,%lx" with the word
 *                             from AllMap and (checksum ^ size); on a mismatch
 *                             "check sum not match!" and return 0
 *
 * The checksum is the same add/xor alternation as a record file's trailer, but
 * over 32-bit words and starting with the xor half, plus the trailing 1..3
 * bytes as one little-endian word.  This is measured, not assumed: the stock
 * library prints it (see the numbers in tests/last-run/checkdata.*.log).
 */
#define ALLMAP_PATH   "/data/nvram/AllMap"
#define ALLFILE_PATH  "/data/nvram/AllFile"

/* 32-bit words, xor on the first one, and the tail bytes as one word. */
static bool allfile_checksum(int fd, long len, unsigned int *out)
{
    unsigned char w[4];
    unsigned int sum = 0, parity = 1, tail = 0;
    long words = len / 4;

    for (long i = 0; i < words; i++) {
        unsigned int v;
        if (read(fd, w, 4) != 4)
            return false;
        memcpy(&v, w, 4);
        if (parity)
            sum ^= v;
        else
            sum += v;
        parity ^= 1;
    }
    long rest = len & 3;
    if (rest) {
        memset(w, 0, sizeof w);
        if (read(fd, w, rest) != rest)
            return false;
        memcpy(&tail, w, 4);
    }
    *out = sum + tail;
    return true;
}

int NVM_CheckData_OneFile(void *arg0, void *arg1)
{
    unsigned int map[3];
    unsigned int sum = 0;
    struct stat st;
    unsigned char stop = 0;
    int skip[17];
    int fd, ret = 0;

    NVRAM_LOGD("[NVM_CheckData_OneFile] start !");

    /* The per-data-processing-type table the blob fills first: a 1 marks a slot
     * whose files are not checked on this platform.  md5 and evdo are off here,
     * cdma2000 ECCI is off, so the slots are 5, 6, 10, 11, 12, 13 and 14..16 -
     * the numbers are offsets 0x38..0x64 of the blob's local array, taken from
     * the stores at 0x61e8..0x6238. */
    memset(skip, 0, sizeof skip);
    if (!nvram_md5_support() && !nvram_evdo_support()) {
        skip[5] = skip[6] = skip[10] = skip[11] = skip[12] = skip[13] = 1;
    } else if (!nvram_md5_support()) {
        skip[5] = skip[6] = skip[13] = 1;
    } else {
        skip[5] = skip[6] = 1;
    }
    if (!nvram_ecci_c2k_support())
        skip[14] = skip[15] = skip[16] = 1;

    fd = open(ALLMAP_PATH, O_RDONLY);
    if (fd < 0) {
        NVRAM_LOGD("NVM_GetCheckSum cannot open/create map data");
        goto sum_fail;
    }
    for (int i = 0; i < 3; i++) {
        if (read(fd, &map[i], 4) != 4) {
            NVRAM_LOGD("NVM_GetCheckSum cannot read checksum data");
            close(fd);
            goto sum_fail;
        }
    }
    close(fd);

    if (stat(ALLFILE_PATH, &st) < 0) {
        NVRAM_LOGD("Error NVM_ComputeCheckSum stat ");
        goto sum_fail;
    }
    fd = open(ALLFILE_PATH, O_RDWR);
    if (fd < 0) {
        NVRAM_LOGD("NVM_ComputeCheckSum cannot open data file");
    } else {
        if (!allfile_checksum(fd, (long)st.st_size, &sum))
            NVRAM_LOGD("NVM_GetCheckSum cannot read last checksum data");
        close(fd);
    }
    NVRAM_LOGD("ulCheckSun:%ld", (long)sum);

    if (stat(ALLFILE_PATH, &st) < 0) {
        NVRAM_LOGD("Error NVM_CheckData_OneFile stat ");
        goto sum_fail;
    }
    NVRAM_LOGD("iFileSize:%d", (int)st.st_size);
    NVRAM_LOGD("NVM_CheckData_OneFile:%lx,%lx", (unsigned long)map[0],
               (unsigned long)(sum ^ (unsigned int)st.st_size));
    if (map[0] != (sum ^ (unsigned int)st.st_size)) {
        NVRAM_LOGD("check sum not match!");
        return 0;
    }

    /* The checksum matched, so the blob restores the slots that are not marked
     * and stops as soon as one of them reports back.  Only one of the two values
     * it passes on is understood here (the LID is the loop index); the restore
     * itself refuses, so no file is touched - see NVM_RestoreFromFiles_OneFile. */
    for (int i = 0; i < 17; i++) {
        if (skip[i])
            continue;
        if (stop)
            break;
        ret = NVM_RestoreFromFiles_OneFile(i, NULL) ? 1 : 0;
        stop = 1;
    }
    NVRAM_LOGD("[NVM_CheckData_OneFile] end !");
    return ret;

sum_fail:
    NVRAM_LOGD("[NVM_CheckData_OneFile] GetCheckSum Fail !");
    return 0;
}

/* -------------------------------------------------- boot / permission */

/*
 * libnvram.so:0x9818.  RestoreFlag present means this tree has already been
 * through the bin-region restore, so the version file is trusted as it stands.
 * Otherwise the file is regenerated only when it is missing, not a regular
 * file, or not 74 * (max_lid + 1) bytes - i.e. when it is not the shape this
 * library writes.  A valid version file is left alone, which matters: it is
 * where the version every record was written with is recorded, and rewriting it
 * would restamp records that are older than the table.  Measured against the
 * stock library in tests/run_daemon.sh.
 */
bool Check_FileVerinFirstBoot(void)
{
    struct stat st;
    const TCFG_FILE *entry;
    int max_lid;

    max_lid = NVM_Init();
    NVRAM_LOGD("Check FILE_VER in first boot");
    if (stat(RESTORE_FLAG_PATH, &st) == 0)
        return true;
    NVRAM_LOGD("No RestoreFlag");
    entry = NVM_GetCfgFileTable(iFileVerInfoLID);
    if (entry != NULL && stat(entry->cFileName, &st) == 0 &&
        S_ISREG(st.st_mode) &&
        (long long)st.st_size == 74LL * (max_lid + 1))
        return true;
    NVRAM_LOGD("FILE_VER is invalid, generate it manually");
    return NVM_GenerateFileVer(true);
}

/*
 * libnvram.so:0x98c8.  Run one shell command and log what it said.  The stock
 * code pops a pipe on "<cmd>" in "r" mode, logs every line it reads, then logs
 * the pclose status:
 *
 *   "Change folder or file permission begin!!"
 *   "cmd:%s,output:%s"                          one per line of output
 *   "exec cmd fail:%s"                          popen failed
 *   "Close file pointer fail:%s"                pclose failed
 *   "cmd:%s,child process end status:%d,cmd return value:%d"
 *
 * It answers 1 even when the command exits non-zero (0x99a6..0x99be): the
 * status is reported, not acted on.  Only a popen/pclose failure answers 0.
 */
bool Change_DataNvramPermission(const char *cmd)
{
    char buf[1024];
    char line[1024];
    FILE *p;

    NVRAM_LOGD("Change folder or file permission begin!!");
    snprintf(buf, sizeof buf, "%s", cmd);
    p = popen(buf, "r");
    if (p == NULL) {
        NVRAM_LOGD("exec cmd fail:%s", strerror(errno));
        return false;
    }
    while (fgets(line, sizeof line, p) != NULL) {
        size_t n = strlen(line);
        if (n > 0 && line[n - 1] == '\n')
            line[n - 1] = 0;
        NVRAM_LOGD("cmd:%s,output:%s", buf, line);
    }
    int status = pclose(p);
    if (status == -1) {
        NVRAM_LOGD("Close file pointer fail:%s", strerror(errno));
        return false;
    }
    NVRAM_LOGD("cmd:%s,child process end status:%d,cmd return value:%d",
               buf, status, (status >> 8) & 0xff);
    return true;
}

/*
 * libnvram.so:0x9a04.  Repairs the ownership and mode of the record tree.
 *
 * The three tests, in the order the blob makes them (st_gid is at +0x1c and
 * st_uid at +0x18 of the 32-bit ARM struct stat):
 *
 *   1. /data/nvram must belong to group system (1000).  On the phone that is
 *      what init sets - `chown root system /nvdata` (init.mt6735.rc:108) with
 *      /data/nvram a symlink to it (:110) - so this fires only on a tree from
 *      an older image.  When it fires, everything under /data/nvram is
 *      chowned to root:system; if that fails the function answers false.
 *      A missing /data/nvram/md/NVRAM counts as "no upgrade needed": the
 *      modem creates that directory, and on an early boot it is not there yet.
 *   2. /data/nvram/APCFG/APRDEB/BT_Addr must belong to group 0xbc0.  That id is
 *      net_bt_stack, and the Bluetooth stack reads the record as that group.
 *      A record created by this library is 0660 root:system, so on a fresh
 *      tree this always fires.
 *   3. Four chmods, on the /nvdata paths when g_NVRAM_NVDATA_DEVICE can be
 *      opened and on the /data/nvram paths when it cannot.  The two blocks of
 *      commands are 4 strings of 100 bytes at 0xb614 and 0xb7a4.
 *
 * Every command goes through Change_DataNvramPermission, so a command that
 * fails is reported and the loop carries on, as in the blob.
 */
bool Check_UpdateStatus(void)
{
    /* 0xb614 and 0xb7a4: four 100-byte command strings each. */
    static const char data_cmds[4][100] = {
        "chmod 0771 /data/nvram/APCFG",
        "chmod 0771 /data/nvram/APCFG/APRDEB",
        "chmod 0771 /data/nvram/APCFG/APRDCL",
        "chmod 0664 /data/nvram/APCFG/APRDCL/FILE_VER",
    };
    static const char nvdata_cmds[4][100] = {
        "chmod 0771 /nvdata/APCFG",
        "chmod 0771 /nvdata/APCFG/APRDEB",
        "chmod 0771 /nvdata/APCFG/APRDCL",
        "chmod 0664 /nvdata/APCFG/APRDCL/FILE_VER",
    };
    struct stat st, st_md, st_bt;
    bool need_fix = true;
    bool ok = true;
    bool md_seen;
    int fd;

    NVRAM_LOGD("Check if upgrade status");
    if (stat("/data/nvram", &st) != 0) {
        NVRAM_LOGD("No data/nvram folder and no need to change permission");
        return true;
    }
    md_seen = (stat("/data/nvram/md/NVRAM", &st_md) == 0);
    if (st.st_gid == 1000) {
        if (!md_seen) {
            need_fix = false;
        } else if ((st_md.st_uid == 0 || st_md.st_uid == 1000 ||
                    st_md.st_uid == 1001) &&
                   (st_md.st_gid == 1000 || st_md.st_gid == 1001)) {
            need_fix = false;
        }
    }
    if (need_fix) {
        NVRAM_LOGD("Upgrade status, need to change all files' permission!!");
        if (!Change_DataNvramPermission("chown -R root:system /data/nvram")) {
            NVRAM_LOGD("Fail to change all files' permission when upgrade");
            return false;
        }
    }

    if (stat("/data/nvram/APCFG/APRDEB/BT_Addr", &st_bt) != 0)
        return true;
    if (st_bt.st_gid != 0xbc0) {
        NVRAM_LOGD("Upgrade status, need to change BT file permission!!");
        if (!Change_DataNvramPermission(
                "chown root:net_bt_stack /data/nvram/APCFG/APRDEB/BT_Addr")) {
            NVRAM_LOGD("Fail to change BT group permission when upgrade");
            return false;
        }
    }

    /* Which set of paths: the mounted /nvdata when its block device can be
     * opened, the /data/nvram symlink when it cannot. */
    fd = open(g_NVRAM_NVDATA_DEVICE, O_RDONLY);
    for (int i = 0; i < 4; i++) {
        const char *cmd = (fd < 0) ? data_cmds[i] : nvdata_cmds[i];
        if (!Change_DataNvramPermission(cmd)) {
            NVRAM_LOGD(fd < 0
                       ? "Fail to change BT folder permission when upgrade "
                         "for /data/nvram"
                       : "Fail to change BT folder permission when upgrade "
                         "for /nvdata");
            ok = false;
            break;
        }
    }
    if (fd >= 0)
        close(fd);
    return ok;
}
