/*
 * libnvram, file format: checksums, default contents and the version table.
 *
 * The on-disk format of one NVRAM file, as the stock blob implements it:
 *
 *   i4RecSize * i4RecNum bytes of record data, then a two byte trailer
 *   [0xAA][checksum].
 *
 * The checksum is computed over the record data only, byte by byte, with the
 * even offsets (0, 2, 4 ...) added and the odd offsets XORed:
 *
 *   sum = 0
 *   for (i = 0; i < len; i++)
 *       sum = (i & 1) ? (sum ^ b[i]) : (sum + b[i]);
 *   ...  8 bits throughout (store byte)
 *
 * Evidence: NVM_ComputeCheckNo at 0x43fc, NVM_SetCheckNo at 0x459c,
 * NVM_CheckFile at 0x46d8.  Verified against files the stock blob wrote.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "nvram.h"
#include "nvram_log.h"

#define VER_RECO_SIZE  (FILENAMELENGTH + FILEVERLENGTH)  /* 74 */
#define VER_RECO_MAGIC "NVRAM_VER_INFO"

/* ------------------------------------------------ crash-safe file write */

/* Write a whole file through a temporary file in the same directory:
 *
 *   open tmp, write, fsync, close, rename(tmp, path), fsync(dir)
 *
 * The destination is never opened with O_TRUNC, so a crash, a full disk or a
 * short write leaves the old file exactly as it was.  The stock code opens the
 * destination with O_TRUNC and writes into it; there a crash between the
 * truncate and the write loses the record.  See spec/libnvram.md.
 *
 * mode/uid/gid: when the destination already exists, pass its own mode and
 * owner (found with stat by the caller) so the replacement file keeps them -
 * BT_Addr is group net_bt_stack and the Bluetooth stack reads it as such.
 * Returns false, with the old file untouched, on any failure. */
static bool write_file_atomic(const char *path, const void *buf, size_t len,
                              mode_t mode, int have_owner, uid_t uid, gid_t gid)
{
    char tmp[FILENAMELENGTH + 48];
    char dir[FILENAMELENGTH + 32];
    const char *slash;
    int fd;

    if (snprintf(tmp, sizeof tmp, "%s.tmp%d", path, (int)getpid()) >= (int)sizeof tmp) {
        NVRAM_LOGD("write_file_atomic: path too long: %s", path);
        return false;
    }
    fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
    if (fd < 0) {
        NVRAM_LOGD("write_file_atomic: open %s: %s", tmp, strerror(errno));
        return false;
    }
    size_t done = 0;
    while (done < len) {
        ssize_t w = write(fd, (const char *)buf + done, len - done);
        if (w <= 0) {
            NVRAM_LOGD("write_file_atomic: short write on %s (%zu of %zu): %s",
                       tmp, done, len, w < 0 ? strerror(errno) : "short");
            close(fd);
            unlink(tmp);
            return false;
        }
        done += (size_t)w;
    }
    /* A file being replaced keeps its own mode and owner.  A new file gets the
     * mode open() made, i.e. the caller's mode minus the umask: that is what
     * the blob's own writers do, measured - under umask 022 its
     * NVM_ResetFileToDefault leaves a record 0640 and NVM_GenerateFileVer
     * leaves the version file 0644, where this tree used to force 0660 and
     * 0664.  The blob's *other* creator, NVM_GetFileDesc, does force 0660; that
     * caller chmods after creating (see nvram_core.c). */
    if (have_owner) {
        if (fchown(fd, uid, gid) != 0)
            NVRAM_LOGD("write_file_atomic: fchown %s: %s", tmp, strerror(errno));
        if (fchmod(fd, mode) != 0)
            NVRAM_LOGD("write_file_atomic: fchmod %s: %s", tmp, strerror(errno));
    }
    if (fsync(fd) != 0) {
        NVRAM_LOGD("write_file_atomic: fsync %s: %s", tmp, strerror(errno));
        close(fd);
        unlink(tmp);
        return false;
    }
    if (close(fd) != 0) {
        NVRAM_LOGD("write_file_atomic: close %s: %s", tmp, strerror(errno));
        unlink(tmp);
        return false;
    }
    if (rename(tmp, path) != 0) {
        NVRAM_LOGD("write_file_atomic: rename %s: %s", tmp, strerror(errno));
        unlink(tmp);
        return false;
    }
    /* Make the rename itself durable.  A failure here is not fatal: the data
     * is already on disk, only the directory entry could be lost. */
    snprintf(dir, sizeof dir, "%s", path);
    slash = strrchr(dir, '/');
    if (slash) {
        if (slash == dir)
            dir[1] = 0;
        else
            dir[slash - dir] = 0;
        int dfd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (dfd >= 0) {
            fsync(dfd);
            close(dfd);
        }
    }
    return true;
}


/* The checksum rule, one place: even offsets are added, odd offsets XORed,
 * eight bits throughout. */
static unsigned int checksum_of(const unsigned char *buf, size_t len)
{
    unsigned int sum = 0;
    for (size_t i = 0; i < len; i++) {
        if (i & 1)
            sum ^= buf[i];
        else
            sum = (sum + buf[i]) & 0xff;
    }
    return sum;
}

int NVM_ComputeCheckNo(char *filepath, unsigned char *pCheckFlag, int skipTrailer)
{
    struct stat st;

    if (stat(filepath, &st) != 0) {
        NVRAM_LOGD("NVM_ComputeCheckNo stat!");
        *pCheckFlag = 0xff;
        return 0;
    }
    int fd = open(filepath, O_RDONLY);
    if (fd < 0) {
        NVRAM_LOGD("NVM_ComputeCheckNo:Open file failed!");
        *pCheckFlag = 0xff;
        return 0;
    }
    long len = (long)st.st_size;
    if (skipTrailer)
        len -= 2;
    if (len < 0)
        len = 0;
    unsigned char *buf = malloc((size_t)len + 1);
    if (buf == NULL) {
        *pCheckFlag = 0xff;
        close(fd);
        return 0;
    }
    ssize_t got = 0;
    while (got < len) {
        ssize_t n = read(fd, buf + got, (size_t)(len - got));
        if (n <= 0) {
            NVRAM_LOGD("NVM_ComputeCheckNo:Read file failed!");
            *pCheckFlag = 0xff;
            free(buf);
            close(fd);
            return 0;
        }
        got += n;
    }
    close(fd);
    unsigned int sum = checksum_of(buf, (size_t)len);
    free(buf);
    return (int)sum;
}

/* Append the trailer, or rewrite it when the file already has one. */
bool NVM_SetCheckNo(char *filepath, int hasTrailer)
{
    unsigned char checkFlag = 0;
    unsigned char magic = 0xAA;
    unsigned char sum;

    int value = NVM_ComputeCheckNo(filepath, &checkFlag, hasTrailer);
    sum = (unsigned char)value;
    NVRAM_LOGD("NVM_SetCheckNo: CheckNo:%x", sum);
    NVRAM_LOGD("NVM_SetCheckNo: CheckFlag:%x", checkFlag);
    if (checkFlag == 0xff) {
        NVRAM_LOGD("NVM_SetCheckNo: ComputeCheckNoFail!!");
        return false;
    }
    int fd = open(filepath, O_RDWR | O_DSYNC | O_CLOEXEC);
    if (fd < 0) {
        NVRAM_LOGD("NVM_SetCheckNo:Open file failed!");
        return false;
    }
    if (hasTrailer) {
        if (lseek(fd, -2, SEEK_END) < 0) {
            NVRAM_LOGD("NVM_SetCheckNo: (OldFile) lseek Fail!!");
            close(fd);
            return false;
        }
    } else {
        if (lseek(fd, 0, SEEK_END) < 0) {
            NVRAM_LOGD("NVM_SetCheckNo: (Newfile) lseek Fail!!");
            close(fd);
            return false;
        }
    }
    if (write(fd, &magic, 1) != 1) {
        NVRAM_LOGD("NVM_SetCheckNo: write Check flag Fail!!");
        close(fd);
        return false;
    }
    if (write(fd, &sum, 1) != 1) {
        NVRAM_LOGD("NVM_SetCheckNo: write Check flag Fail!!");
        close(fd);
        return false;
    }
    NVRAM_LOGD("NVM_SetCheckNo: CheckNo generate successfully!");
    close(fd);
    return true;
}

bool NVM_CheckFile(const char *filepath)
{
    unsigned char checkFlag = 0;
    unsigned char trailer[2] = {0, 0};

    int sum = NVM_ComputeCheckNo((char *)filepath, &checkFlag, 1);
    if (checkFlag == 0xff) {
        NVRAM_LOGD("NVM_CheckFile: ComputeCheckNo Fail!!");
        return false;
    }
    int fd = open(filepath, O_RDONLY);
    if (fd < 0) {
        NVRAM_LOGD("NVM_CheckFile:Open file failed!");
        return false;
    }
    if (lseek(fd, -2, SEEK_END) < 0) {
        NVRAM_LOGD("NVM_CheckFile: lseek Fail!!");
        close(fd);
        return false;
    }
    if (read(fd, trailer, 2) != 2) {
        NVRAM_LOGD("NVM_CheckFile: Read file Fail!!");
        close(fd);
        return false;
    }
    if (trailer[0] != 0xAA) {
        NVRAM_LOGD("NVM_CheckFile: Check flag in File has been destroyed!!");
        close(fd);
        return false;
    }
    if (trailer[1] != (unsigned char)sum) {
        NVRAM_LOGD("NVM_CheckFile: File has been modified!!");
        close(fd);
        return false;
    }
    NVRAM_LOGD("NVM_CheckFile: File is correct!");
    close(fd);
    return true;
}

/* Compares the real file size with the record geometry in the table.
 * Returns 0 for an exact match, 1 for a match with the two trailer bytes,
 * -1 when neither fits. */
bool NVM_CheckFileSize(int iRealFileLid, const TCFG_FILE *pCfgFileTable)
{
    struct stat st;
    long long expected;

    NVRAM_LOGD("NVM_CheckFileSize : %d ++", iRealFileLid);
    if (pCfgFileTable == NULL) {
        NVRAM_LOGD("NVM_CheckFileSize: NVM_GetCfgFileTable Fail!!!");
        return true;
    }
    if (stat(pCfgFileTable->cFileName, &st) != 0) {
        /* Measured: a missing record is a failed size check, which is what
         * makes NVM_ProtectDataFile recreate it (tests/last-run/misc.flags.*). */
        NVRAM_LOGD("NVM_CheckFileSize:stat Fail!!!");
        return false;
    }
    expected = (long long)pCfgFileTable->i4RecSize * pCfgFileTable->i4RecNum;
    NVRAM_LOGD("NVM_CheckFileSize:stat_size:%lld,size in table:%d",
               (long long)st.st_size, (int)expected);
    if ((long long)st.st_size == expected)
        return false;
    if ((long long)st.st_size == expected + 2)
        return true;
    NVRAM_LOGD("NVM_CheckFileSize:File size not match!!!");
    return true;
}

/* Fill a buffer with the default content of one record set. */
static int fill_default(const TCFG_FILE *entry, unsigned char *buf, int size)
{
    int rec = entry->i4RecSize;
    int num = entry->i4RecNum;

    switch (entry->stDefualType) {
    case MULTIPLE_DEFUALT_REC:
        if (entry->pDefualtVaule == NULL)
            memset(buf, 0, size);
        else
            for (int i = 0; i < num; i++)
                memcpy(buf + (size_t)i * rec, entry->pDefualtVaule, rec);
        break;
    case SIGNLE_DEFUALT_REC:
        if (entry->pDefualtVaule == NULL) {
            memset(buf, 0, size);
        } else {
            int n = size < rec ? size : rec;
            memcpy(buf, entry->pDefualtVaule, n);
            if (size > n)
                memset(buf + n, 0, (size_t)(size - n));
        }
        break;
    case DEFAULT_ZERO:
        memset(buf, 0, size);
        break;
    case DEFAULT_FF:
        memset(buf, 0xFF, size);
        break;
    default:
        return 0;
    }
    return 1;
}

/* Rewrite one file with its default content and a fresh trailer.
 *
 * Only called for a file that is missing or empty: an existing file with the
 * right size is never replaced because of version bookkeeping (see
 * NVM_GetFileDesc and NOTES.md).  The write is atomic, so a failure leaves the
 * previous file in place. */
bool NVM_ResetFileToDefault(int file_lid)
{
    NVRAM_LOGD("NVM_ResetFileToDefault : %d ++", file_lid);

    const TCFG_FILE *entry = NVM_GetCfgFileTable(file_lid);
    if (entry == NULL) {
        NVRAM_LOGD("NVM_GetCfgFileTable Fail!!!");
        return false;
    }
    /* The version file is not a record file: its table row (4 bytes, 936
     * records) is a leftover.  The stock blob answers this LID by generating
     * the version file from the record table, and so does this. */
    if (file_lid == iFileVerInfoLID) {
        NVRAM_LOGD("iCustomBeginLID = %d", iCustomBeginLID);
        (void)NVM_CheckVerFile(1);
        return NVM_GenerateFileVer(true);
    }
    int size = entry->i4RecSize * entry->i4RecNum;
    unsigned char *buf = malloc((size_t)size + 2);
    if (buf == NULL) {
        NVRAM_LOGD("malloc databuf failed!");
        return false;
    }
    if (!fill_default(entry, buf, size)) {
        NVRAM_LOGD("NVM_ResetFileToDefault Mulitple para is error ");
        free(buf);
        return false;
    }
    buf[size] = 0xAA;
    buf[size + 1] = (unsigned char)checksum_of(buf, size);

    struct stat st;
    bool have_owner = (stat(entry->cFileName, &st) == 0);
    mode_t mode = have_owner ? (st.st_mode & 07777) : 0660;
    bool ok = write_file_atomic(entry->cFileName, buf, (size_t)size + 2, mode,
                                have_owner, have_owner ? st.st_uid : 0,
                                have_owner ? st.st_gid : 0);
    free(buf);
    if (!ok) {
        NVRAM_LOGD("NVM_ResetFileToDefault : write failed, file left as it was");
        return false;
    }
    /* The record now holds the table's version, so the version file says so:
     * the blob's NVM_ResetFileToDefault leaves a version file behind even when
     * nothing else asked for one (tests/last-run/misc.flags.stock.out, where
     * NVM_ProtectDataFile's repair is what creates the record). */
    (void)NVM_UpdateFileVerNo(file_lid, 2 /* VerAdd */);
    NVRAM_LOGD("NVM_ResetFileToDefault Success!!");
    return true;
}

/* ------------------------------------------------- version file layout
 *
 * One record per file: { char cFileName[70]; char cFileVer[4]; }, 74 bytes,
 * the name being the basename of the record file.  Measured by reading the
 * files the stock library writes (tests/run_matrix.sh keeps copies) and by
 * NVM_CmpFileVerNo at 0x7249, which:
 *
 *   - reads record 0 and compares its name with "NVRAM_VER_INFO";
 *   - if that matches, the per-LID records start at record 1 and the record
 *     for LID k is looked up at k+1, then, when the name there is not the one
 *     asked for, by scanning every record of the file and comparing names;
 *   - if it does not match, the file is read as the older shape: one 4-byte
 *     version number per LID at offset 4*k.
 *
 * Two forms of the record array exist in the wild, both of them written by the
 * stock library itself:
 *
 *   header 1: record 0 is the magic, then one record per LID in table order.
 *             5550 bytes for this table.  This is what NVM_GenerateFileVer
 *             (0x35a8) writes, and what nvram_daemon leaves on the first boot.
 *   header 2: one leading record that the writer never initialises (its four
 *             version bytes differ on every run), then the same array.
 *             5624 bytes.  This is what NVM_UpdateFileVerNo (0x3930) leaves
 *             behind after it adds a version record: it reads the old file and
 *             writes it back one record further on.
 *
 * The stock reader only understands header 1 and the 4-byte form; a file in
 * the header-2 shape falls into its "Old version info file" branch, where it
 * reads four bytes at 4*k and compares them with the table.  For LID 0 that
 * mismatch regenerates the file (harmless, it is bookkeeping); for any other
 * LID it resets the record file to its defaults.  Measured: tests/last-run/
 * matrix.txt, and see NOTES.md.
 *
 * This replacement therefore reads both record forms plus the 4-byte form,
 * always looks a record up by name, and writes only the header-1 form, which
 * every version of the library can read.
 */

/* The version file is table entry 0, and its recorded path is what the stock
 * blob uses everywhere (/data/nvram/APCFG/APRDCL/FILE_VER, reached through the
 * /data/nvram -> /nvdata link). */
static const char *ver_file_path(void)
{
    return g_akCFG_File[iFileVerInfoLID].cFileName;
}

/* How many LIDs the record table has.  NOT g_i4MaxNvRamLid: that one is only
 * set at the end of a successful NVM_Init, and the stock library still writes
 * the whole version file when NVM_Init failed.  Measured: the daemon run with
 * no /data/nvram/fstab.mt6735 on both sides - NVM_Init answers -1, the stock
 * library writes all 74 records plus the magic, this tree wrote the magic
 * alone (tests/run_daemon.sh, scenario nofstab). */
static int table_lid_count(void)
{
    return g_i4CFG_File_Count + g_i4CFG_File_Custom_Count;
}

static const char *base_name(const char *path)
{
    const char *p = strrchr(path, '/');
    return p ? p + 1 : path;
}

/* Read the whole version file.  Returns -1 when it cannot be read, otherwise
 * the number of bytes (0 for an empty file). */
static long ver_file_load(unsigned char **out)
{
    *out = NULL;
    int fd = open(ver_file_path(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size < 0) {
        close(fd);
        return -1;
    }
    long len = (long)st.st_size;
    unsigned char *buf = malloc((size_t)len + 1);
    if (buf == NULL) {
        close(fd);
        return -1;
    }
    long got = 0;
    while (got < len) {
        ssize_t n = read(fd, buf + got, (size_t)(len - got));
        if (n <= 0) {
            free(buf);
            close(fd);
            return -1;
        }
        got += n;
    }
    close(fd);
    *out = buf;
    return len;
}

/* Which shape is this file?  1 and 2 are the record forms above (the number is
 * the index of the magic record), 0 is anything else (the 4-byte form, a
 * damaged file or an empty one). */
static int ver_file_form(const unsigned char *d, long len)
{
    if (d == NULL || len < VER_RECO_SIZE)
        return 0;
    if (strcmp((const char *)d, VER_RECO_MAGIC) == 0)
        return 1;
    if (len >= 2 * VER_RECO_SIZE &&
        strcmp((const char *)d + VER_RECO_SIZE, VER_RECO_MAGIC) == 0)
        return 2;
    return 0;
}

/* Index of the record that belongs to <want>, or -1.  <hint> is where the form
 * says it should be; the scan that follows covers a file whose records were
 * written in another order, which is what the blob does as well. */
static int ver_find_record(const unsigned char *d, long len, const char *want,
                           int hint)
{
    int nrec = (int)(len / VER_RECO_SIZE);
    if (hint >= 0 && hint < nrec) {
        const char *name = (const char *)d + (long)hint * VER_RECO_SIZE;
        if (strncmp(name, want, FILENAMELENGTH) == 0)
            return hint;
    }
    for (int i = 0; i < nrec; i++) {
        const char *name = (const char *)d + (long)i * VER_RECO_SIZE;
        if (strncmp(name, want, FILENAMELENGTH) == 0)
            return i;
    }
    return -1;
}

/* The version recorded for one LID.  Returns false when the file does not
 * exist, does not carry a record for this LID, or is in neither shape. */
static bool ver_read_version(int file_lid, char *ver)
{
    const TCFG_FILE *e = NVM_GetCfgFileTable(file_lid);
    if (e == NULL)
        return false;
    unsigned char *d = NULL;
    long len = ver_file_load(&d);
    if (len < 0) {
        NVRAM_LOGD("Check if FILE_VER exists before openning it!");
        return false;
    }
    const char *want = base_name(e->cFileName);
    int form = ver_file_form(d, len);
    bool found = false;
    if (form != 0) {
        int idx = ver_find_record(d, len, want, form + file_lid);
        if (idx >= 0) {
            memcpy(ver, d + (long)idx * VER_RECO_SIZE + FILENAMELENGTH,
                   FILEVERLENGTH);
            found = true;
        }
    } else if (len >= (long)(file_lid + 1) * FILEVERLENGTH &&
               len == (long)table_lid_count() * FILEVERLENGTH) {
        /* The 4-byte shape: one version number per LID, in table order. */
        memcpy(ver, d + (long)file_lid * FILEVERLENGTH, FILEVERLENGTH);
        found = true;
    }
    free(d);
    return found;
}

/* Write the version file in the header-1 shape, from the record table.  This
 * is what the stock NVM_GenerateFileVer does (0x35a8): the magic record, then
 * every LID in table order, with the table's version.  Atomic: a failure
 * leaves the previous version file in place. */
static bool ver_file_write(void)
{
    int nrec = 1 + table_lid_count();
    long total = (long)nrec * VER_RECO_SIZE;
    unsigned char *buf = calloc(1, (size_t)total);
    if (buf == NULL)
        return false;

    /* The stock string has the trailing space of a wrapped source line:
     * "Create/Open the file of %s " (libnvram.so .rodata 0xc533), printed by
     * NVM_GenerateFileVer just before it opens the file for writing. */
    NVRAM_LOGD("Create/Open the file of %s ", ver_file_path());
    snprintf((char *)buf, FILENAMELENGTH, "%s", VER_RECO_MAGIC);
    const TCFG_FILE *first = NVM_GetCfgFileTable(iFileVerInfoLID);
    if (first)
        memcpy(buf + FILENAMELENGTH, first->cFileVer, FILEVERLENGTH);

    for (int lid = 0; lid < table_lid_count(); lid++) {
        const TCFG_FILE *e = NVM_GetCfgFileTable(lid);
        if (e == NULL)
            continue;
        unsigned char *rec = buf + (long)(1 + lid) * VER_RECO_SIZE;
        snprintf((char *)rec, FILENAMELENGTH, "%s", base_name(e->cFileName));
        memcpy(rec + FILENAMELENGTH, e->cFileVer, FILEVERLENGTH);
    }
    /* The stock code chowns the file to group system (1000) and chmods 0664
     * right after writing it (0x37da..0x3842). */
    struct stat st;
    bool have = (stat(ver_file_path(), &st) == 0);
    bool ok = write_file_atomic(ver_file_path(), buf, (size_t)total, 0664, !have,
                                0, 1000);
    if (ok && have)
        NVRAM_LOGD("NVM_GenerateFileVer: version file rewritten");
    free(buf);
    return ok;
}

/* Rewrite one record of the existing version file, keeping every other byte it
 * holds: the version bytes of <file_lid> are replaced with the table's, or
 * zeroed when <blank>.  Used to record a version number without throwing away
 * the records of the files this library did not look at.  Falls back to a full
 * rewrite when the file is missing or in no shape this code knows. */
static bool ver_file_set_one(int file_lid, bool blank)
{
    const TCFG_FILE *e = NVM_GetCfgFileTable(file_lid);
    if (e == NULL)
        return false;
    unsigned char *d = NULL;
    long len = ver_file_load(&d);
    int form = ver_file_form(d, len);
    if (len < 0 || form == 0 || len % VER_RECO_SIZE != 0 ||
        (len / VER_RECO_SIZE) != form + table_lid_count()) {
        free(d);
        /* No usable file: write the whole thing, as the stock code does when
         * the version file is absent. */
        bool ok = ver_file_write();
        if (ok)
            NVRAM_LOGD("version file regenerated (was missing or unreadable)");
        return ok;
    }
    /* Rebuild it in the header-1 shape, keeping the versions it records. */
    int nrec = table_lid_count();
    unsigned char *out = calloc(1, (size_t)(1 + nrec) * VER_RECO_SIZE);
    if (out == NULL) {
        free(d);
        return false;
    }
    snprintf((char *)out, FILENAMELENGTH, "%s", VER_RECO_MAGIC);
    memcpy(out + FILENAMELENGTH, d + (long)(form - 1) * VER_RECO_SIZE +
           FILENAMELENGTH, FILEVERLENGTH);
    for (int lid = 0; lid < nrec; lid++) {
        const TCFG_FILE *t = NVM_GetCfgFileTable(lid);
        if (t == NULL)
            continue;
        unsigned char *dst = out + (long)(1 + lid) * VER_RECO_SIZE;
        int idx = ver_find_record(d, len, base_name(t->cFileName), form + lid);
        if (idx >= 0) {
            memcpy(dst, d + (long)idx * VER_RECO_SIZE, VER_RECO_SIZE);
        } else {
            snprintf((char *)dst, FILENAMELENGTH, "%s", base_name(t->cFileName));
            memcpy(dst + FILENAMELENGTH, t->cFileVer, FILEVERLENGTH);
        }
    }
    unsigned char *rec = out + (long)(1 + file_lid) * VER_RECO_SIZE;
    if (blank) {
        memset(rec, 0, VER_RECO_SIZE);
    } else {
        memcpy(rec + FILENAMELENGTH, e->cFileVer, FILEVERLENGTH);
    }
    struct stat st;
    bool have = (stat(ver_file_path(), &st) == 0);
    bool ok = write_file_atomic(ver_file_path(), out,
                                (size_t)(1 + nrec) * VER_RECO_SIZE, 0664, !have,
                                0, 1000);
    free(out);
    free(d);
    return ok;
}

F_INFO NVM_ReadFileVerInfo(int file_lid)
{
    F_INFO info;
    memset(&info, 0, sizeof info);

    const TCFG_FILE *e = NVM_GetCfgFileTable(file_lid);
    if (e == NULL) {
        NVRAM_LOGD("Error NVM_ReadFileVerInfo Open version file fail");
        return info;
    }
    /* cFileName is the table's cFileName unchanged - the full path, not the
     * base name.  Measured on the blob: NVM_ReadFileVerInfo(1) fills
     * "/data/nvram/APCFG/APRDEB/BT_Addr" (tests/last-run/misc.flags.stock.out),
     * and lib/libwifitest.so is a caller that opens what it gets back. */
    char ver[FILEVERLENGTH];
    if (ver_read_version(file_lid, ver))
        memcpy(info.cFileVer, ver, FILEVERLENGTH);
    else
        memcpy(info.cFileVer, e->cFileVer, FILEVERLENGTH);
    snprintf(info.cFileName, sizeof info.cFileName, "%s", e->cFileName);
    info.i4RecSize = e->i4RecSize;
    info.i4RecNum = e->i4RecNum;
    info.i4MaxFileLid = g_i4MaxNvRamLid;
    return info;
}

/* libnvram.so:0x38cc.  "Is there a usable version file?" - the stock code
 * stats the path and answers S_ISREG, and answers 1 without looking when the
 * argument is 0. */
bool NVM_CheckVerFile(bool In_NVM)
{
    NVRAM_LOGD("NVM_CheckVerFile: %d", In_NVM);
    if (!In_NVM)
        return true;
    struct stat st;
    if (stat(ver_file_path(), &st) != 0)
        return false;
    return S_ISREG(st.st_mode);
}

bool NVM_GenerateFileVer(bool CPY_File_To_NVM)
{
    NVRAM_LOGD("NVM_GenerateFileVer: CPY_File_To_NVM=%d ++", CPY_File_To_NVM);
    NVRAM_LOGD("iCustomBeginLID = %d", iCustomBeginLID);
    if (!CPY_File_To_NVM)
        return true;
    pthread_mutex_lock(&generateFileVerlock);
    bool ok = ver_file_write();
    pthread_mutex_unlock(&generateFileVerlock);
    NVRAM_LOGD("NVM_GenerateFileVer: CPY_File_To_NVM =%d --", CPY_File_To_NVM);
    return ok;
}

bool NVM_UpdateFileVerNo(int file_lid, int UpdateFlag)
{
    NVRAM_LOGD("NVM_UpdateFileVerNo: %d ++", file_lid);
    if (NVM_GetCfgFileTable(file_lid) == NULL) {
        NVRAM_LOGD("NVM_UpdateFileVerNo find target file fail: %d", file_lid);
        return false;
    }
    /* Updating or deleting a record in the version file needs the version file:
     * with none present the blob answers false and writes nothing for flags 0
     * and 1 (tests/last-run/misc.version.stock.out).  Flag 2 - VerAdd, used when
     * a record file is created - is the one that creates it, which is how the
     * blob leaves a version file behind after GetFileDesc made a record. */
    struct stat st;
    if (UpdateFlag != 2 &&
        (stat(ver_file_path(), &st) != 0 || !S_ISREG(st.st_mode))) {
        NVRAM_LOGD("NVM_UpdateFileVerNo: no version file, nothing to update");
        return false;
    }
    bool ok = false;
    switch (UpdateFlag) {
    case 0: /* VerUpdate: the record is there, rewrite the whole file */
    case 2: /* VerAdd: a new record, the whole file is written from the table */
        ok = NVM_GenerateFileVer(true);
        /* The file that this path leaves behind is 0664, while the one
         * NVM_GenerateFileVer creates on its own is 0644 (umask applied):
         * measured, boot against flags in tests/last-run/misc.*.files.  The
         * 0664 is the mode the blob's chmod in this path gives it. */
        if (ok && chmod(ver_file_path(), 0664) != 0)
            NVRAM_LOGD("NVM_UpdateFileVerNo: chmod %s: %s", ver_file_path(),
                       strerror(errno));
        break;
    case 1: /* VerDel: drop the version of this record, keep the others */
        ok = ver_file_set_one(file_lid, true);
        break;
    default:
        break;
    }
    NVRAM_LOGD("UpdateFileVerNo: %d --", file_lid);
    return ok;
}

bool NVM_CmpFileVerNo(int file_lid)
{
    NVRAM_LOGD("NVM_CmpFileVerNo %d  ", file_lid);
    const TCFG_FILE *e = NVM_GetCfgFileTable(file_lid);
    if (e == NULL)
        return true;

    char ver[FILEVERLENGTH];
    if (!ver_read_version(file_lid, ver)) {
        /* No record for this file: add it, as the blob does.  The record file
         * itself is not touched. */
        NVRAM_LOGD("New version info file");
        NVM_UpdateFileVerNo(file_lid, 2 /* VerAdd */);
        return false;
    }
    NVRAM_LOGD("Load File Version: %s, NvRam File Version: %s", ver, e->cFileVer);
    if (memcmp(ver, e->cFileVer, FILEVERLENGTH) != 0) {
        /* A real version mismatch.  The stock code's answer differs by record:
         * for the two LIDs with a converter (BT_Addr, MD_SBP) it runs
         * NVM_DataVerConvert and keeps the file when the conversion works, for
         * everything else it overwrites the file with the defaults (0x9396).
         * Neither is safe here - the conversion is not implemented, and a
         * defaulted calibration record is data loss - so the file is kept and
         * the version file is made to say so, which also stops a later stock
         * library from resetting it.  See NOTES.md. */
        NVRAM_LOGD("Old version info file");
        NVRAM_LOGD("Error META_CmpFileVerNo is not same %d, %d ,%d", 0, 0, 0);
        NVRAM_LOGD("version differs for %s: kept, version recorded as %s",
                   e->cFileName, e->cFileVer);
        if (!ver_file_set_one(file_lid, false))
            NVRAM_LOGD("could not record the version of %s", e->cFileName);
        return false;
    }
    return true;
}

bool NVM_CheckFileID(int file_lid, int rec_id)
{
    const TCFG_FILE *e = NVM_GetCfgFileTable(file_lid);
    if (e == NULL) {
        NVRAM_LOGD("failed to get entry for %s ", g_akCFG_File[0].cFileName);
        return false;
    }
    /* The stock blob accepts rec_id up to and including i4RecNum and then only
     * for LIDs below the table maximum. */
    if (rec_id > e->i4RecNum)
        return false;
    return file_lid < g_i4MaxNvRamLid;
}

bool NVM_CheckFileInfo(int file_lid, int rec_id)
{
    if (!NVM_CheckFileID(file_lid, rec_id))
        return false;
    if (NVM_GetCfgFileTable(file_lid) == NULL)
        return false;
    (void)NVM_CmpFileVerNo(file_lid);
    return true;
}
