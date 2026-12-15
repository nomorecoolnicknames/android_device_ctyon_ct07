/*
 * nvram.h - the interface the NVRAM stack offers to the rest of the system.
 *
 * Everything here is what other blobs already link against, so the numbers,
 * the struct layouts and the return conventions are fixed by the stock
 * binaries, not by taste.  Sources of truth are cited per declaration; see
 * spec/ for the evidence.
 */
#ifndef NVRAM_H
#define NVRAM_H

#include <stdbool.h>
#include <pthread.h>
#include <sys/types.h>
#include <sys/ioctl.h>
#include <mtd/mtd-abi.h>

#include "nvram_records.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Mount points, from the stock libnvram.so rodata. */
#define NVRAM_MNT_POINT     "/nvram"
#define NVDATA_MNT_POINT    "/nvdata"
#define MISC_MNT_POINT      "/misc"
#define PROINFO_MNT_POINT   "/proinfo"

/* Device nodes used when the platform has no mount points.  Present in the
 * stock libnvram.so rodata next to the mount points. */
#define NVRAM_DEV_NODE      "/dev/nvram"
#define MISC_DEV_NODE       "/dev/misc"
#define PROINFO_DEV_NODE    "/dev/pro_info"

#define AP_CFG_RDCL_DIR     "/nvdata/APCFG/APRDCL"
#define AP_CFG_RDEB_DIR     "/nvdata/APCFG/APRDEB"
#define AP_CFG_MEDIA_DIR    "/nvdata/media"
#define FILE_VER_PATH       "/nvdata/APCFG/APRDCL/FILE_VER"
#define RESTORE_FLAG_PATH   "/data/nvram/RestoreFlag"

/* File descriptor handle handed out by NVM_GetFileDesc.  Layout is ABI:
 * 12 bytes, returned by value through a hidden pointer.  Matches F_ID in
 * MTK's libnvram.h (Android 11 tree, vendor/mediatek/hidl/bluetooth). */
typedef struct {
    int iFileDesc;
    int ifile_lid;
    bool bIsRead;
} F_ID;

/* Version information of one file.  Matches F_INFO in MTK's libnvram.h. */
typedef struct {
    char cFileVer[FILEVERLENGTH];
    char cFileName[FILENAMELENGTH];
    int i4RecSize;
    int i4RecNum;
    int i4MaxFileLid;
} F_INFO;

/* Platform layout, filled by nvram_platform_callback in libnvram_platform.so.
 * Matches NVRAM_PLATFORM_T in MTK's libnvram.h. */
typedef struct {
    int log_block;
    int resv_block;
    int DM_block;
    int layout_version;
    int header_offset;
} NVRAM_PLATFORM_T;

/* State libnvram exports (see the stock dynamic symbol table: the device
 * buffers are 128 bytes each, the rest are plain ints). */
extern int g_i4MaxNvRamLid;
extern char g_NVRAM_PROINFO_DEVICE[128];
extern char g_LOG_DEVICE[128];
extern char g_NVRAM_BACKUP_DEVICE[128];
extern char g_MISC_DEVICE[128];
extern char g_NVRAM_NVDATA_DEVICE[128];
extern int nvram_platform_log_block;
extern int nvram_platform_resv_block;
extern int nvram_platform_DM_block;
extern int nvram_platform_layout_version;
extern int nvram_platform_header_offset;
extern int nvram_gpt_flag;
extern int nvram_init_flag;
extern int NvRamBlockNum;
extern int BinRegionBlockTotalNum;
extern int gFileStartAddr;
extern int *gFileNameArray;
extern pthread_mutex_t dirlock;
extern pthread_mutex_t gFileStartAddrlock;
extern pthread_mutex_t recoverlock;
extern pthread_mutex_t backuplock;
extern pthread_mutex_t generateFileVerlock;

/* Platform callbacks, all of them in libcustom_nvram.so or
 * libnvram_platform.so. */
int nvram_platform_callback(NVRAM_PLATFORM_T *platform);

int NVM_Init(void);

/* Create the directories leading up to a record file (internal). */
int nvram_mkdir_for_file(const char *path);
int open_file_with_dirs(const char *path, int flags, mode_t mode);

F_ID NVM_GetFileDesc(int file_lid, int *pRecSize, int *pRecNum, bool IsRead);
bool NVM_CloseFileDesc(F_ID iFileID);

int NVM_GetLIDByName(char *filename);
const TCFG_FILE *NVM_GetCfgFileTable(int file_lid);

bool NVM_CheckVerFile(bool In_NVM);
bool NVM_GenerateFileVer(bool CPY_File_To_NVM);
bool NVM_CmpFileVerNo(int file_lid);
bool NVM_CheckFileID(int file_lid, int rec_id);
bool NVM_CheckFileInfo(int file_lid, int rec_id);
F_INFO NVM_ReadFileVerInfo(int file_lid);
bool NVM_UpdateFileVerNo(int file_lid, int UpdateFlag);
bool NVM_ResetFileToDefault(int file_lid);
bool NVM_CheckFile(const char *filepath);
bool NVM_CheckFileSize(int iRealFileLid, const TCFG_FILE *pCfgFileTable);
int NVM_ComputeCheckNo(char *filepath, unsigned char *pCheckFlag, int skipTrailer);
bool NVM_SetCheckNo(char *filepath, int hasTrailer);
int NVM_DataVerConvert(int file_lid);
bool NVM_DataVerConvertAll(unsigned int iOldCommonFileNum, unsigned int iOldCustomFileNum);
int NVM_ProtectDataFile(int file_lid, bool Setflag);
bool NVM_InSpecialLidList(int file_lid, int *index);

bool NVM_CheckBackFlag(int iFileDesc);
bool NVM_CheckMDBackFlag(int iFileDesc);
bool NVM_ComputeBackflagCheckSum(int iFileDesc);
bool NVM_GetBackupFileNum(unsigned int *iAPBackupFileNum, unsigned short *iMDBackupFileNum);
bool NVM_AddBackupNum(unsigned int iModifiedFileNum, int iSrc);
bool NVM_AddBackupFileNum(unsigned int iLid);
bool NVM_RestoreFromFiles_OneFile(int file_lid, const char *filename);
/* libnvram.so:0x61c0.  Exported by the stock library, called by nothing in the
 * system tree.  Its two arguments are passed on unchanged to
 * NVM_RestoreFromFiles_OneFile in the stock code; their meaning is not decoded,
 * and this replacement forwards neither (it refuses the restore anyway).
 * Implemented as far as it can be measured - see src/libnvram/nvram_misc.c. */
int NVM_CheckData_OneFile(void *arg0, void *arg1);
bool NVM_RestoreFromBinRegion_OneFile(int file_lid, const char *filename);

bool NVM_HistoryLog(unsigned int level, const char *func, unsigned int line, const char *log);
unsigned int NVM_GetSequenceNum(void);
bool NVM_IncSequenceNum(unsigned int sequence);
bool NVM_MiscIncSeqNum(unsigned int sequence);
unsigned int NVM_MiscGetSeqNum(void);
bool NVM_MiscLog(unsigned int level, const char *func, unsigned int line, const char *log);

bool NVM_GetDeviceInfo(const char *path, struct mtd_info_user *device_info);
bool NVM_EraseDeviceBlock(const char *path, struct erase_info_user erase_info);

bool Check_FileVerinFirstBoot(void);
bool Check_UpdateStatus(void);
bool Change_DataNvramPermission(const char *cmd);

/* libnvram_sec.so */
int NVM_CheckWritePermission(int isRead, int file_lid);
int NVM_Enc_Dnc_File(int file_lid, int encOrDnc);
int sec_nvram_enc(int file_lid, char *buf, int len) __attribute__((weak));
int sec_nvram_dec(int file_lid, char *buf, int len) __attribute__((weak));

/* libnvram_daemon_callback.so */
int init_callback(void);
int my_callback(void);

/* libfile_op.so */
bool FileOp_BackupAll_NvRam(void);
bool FileOp_RestoreAll_NvRam(void);
bool FileOp_BackupToBinRegion_All(void);
bool FileOp_BackupToBinRegion_All_Ex(void);
bool FileOp_RestoreFromBinRegion(bool bCleanBoot);
bool FileOp_BackupDataToFiles(void);
bool FileOp_RestoreFromFiles(void);
bool FileOp_CmpBackupFileNum(void);
bool FileOp_CheckBackUpResult(bool bCheckCleanBoot);
bool FileOp_CheckFileExist(void);
bool FileOp_GetCleanBootFlag(void);
bool FileOp_SetCleanBootFlag(bool bFlag);
bool FileOp_RecoveryData(void);
bool FileOp_RestoreData_All(void);
bool FileOp_BackupData_Special(void);
bool FileOp_BackupToBinRegionForDM(void);
bool FileOp_RestoreFromBinRegionForDM(void);
bool FileOp_RestoreFromBinRegion_ToFile(void);
int FileOp_GetBadBlockBitMap(void);
int FileOp_CreateBinRegionBadBlockBitMap(void);
bool Fileop_SetBackupFileNum(int iBackupFileNum);
void change_md_nvram_attr(void);

/* Helpers shared inside this tree. */
int open_file_with_dirs(const char *path, int flags, mode_t mode);

#ifdef __cplusplus
}
#endif

#endif /* NVRAM_H */
