/*
 * nvram_records.h - NVRAM record table (LID table) interface.
 *
 * The layout mirrors the interfaces the stock MediaTek blobs use.  The field
 * order comes from MTK's CFG_file_public.h, a copy of which ships in the
 * Android 11 tree at vendor/mediatek/hidl/bluetooth/CFG_file_public.h.  The
 * values in records.c were extracted from the stock libcustom_nvram.so; see
 * tools/extract_table.py and spec/nvram_records.md.
 */
#ifndef NVRAM_RECORDS_H
#define NVRAM_RECORDS_H

#include <sys/types.h>

#define FILENAMELENGTH 70
#define FILEVERLENGTH 4

typedef enum {
    APRDEB,   /* reset to default every boot */
    APRDCL    /* reset to default only on a clean boot */
} FILE_RESTORE_TYPE;

typedef enum {
    MULTIPLE_DEFUALT_REC, /* default is one record repeated i4RecNum times */
    SIGNLE_DEFUALT_REC,   /* default is the single record pDefualtVaule */
    DEFAULT_ZERO,         /* default is all 0x00 */
    DEFAULT_FF            /* default is all 0xFF */
} FILE_DEFAULT_TYPE;

typedef int (*pfConvertFunc)(int, int, char *, char *);

typedef struct {
    char cFileName[FILENAMELENGTH];
    char cFileVer[FILEVERLENGTH];
    int i4RecSize;
    int i4RecNum;
    FILE_DEFAULT_TYPE stDefualType;
    char *pDefualtVaule;
    int bDataProcessingType;
    pfConvertFunc NVM_DataConvertFunc;
} TCFG_FILE;

typedef struct {
    int lid;
    off_t start_address;
    off_t size;
} TABLE_FOR_SPECIAL_LID;

typedef int (*pfCallbackForDaemon)(void);

/* Sizes and LIDs, all from the stock libcustom_nvram.so. */
extern const int g_i4CFG_File_Count;
extern const int g_i4CFG_File_Custom_Count;
extern const int g_i4CFG_File_Protect_Count;

extern const TCFG_FILE g_akCFG_File[];
extern const TCFG_FILE g_akCFG_File_Custom[];

/* Frequently used LIDs. */
extern const int iFileVerInfoLID;
extern const int iFileBTAddrLID;
extern const int iFileAuxADCLID;
extern const int iFileOMADMUSBLID;
extern const int iFileCustomWIFILID;
extern const int iFileWIFILID;
extern const int iFilePRODUCT_INFOLID;
extern const int iCustomBeginLID;
extern const int iNvRamFileMaxLID;

/* Feature switches.  Zero means "feature off", which is the value in the
 * stock blob. */
extern int nvram_check_exist_feature;
extern int nvram_read_back_feature;
extern int nvram_misc_log_feature;

extern const int nvram_check_exist_block_offset;
extern const int nvram_misc_log_block_offset;
extern char *nvram_new_partition_name;
extern const int g_new_nvram_lid_count;
extern const int g_new_nvram_lid[];

extern const int g_RecordCaller_Count;
extern const int g_Check_File_Count;
extern const int g_Performance_File_Count;
extern const int g_Backup_File_Count;

int nvram_emmc_support(void);
int nvram_multi_storage_support(void *platform);
int nvram_md5_support(void);
int nvram_evdo_support(void);
int nvram_ecci_c2k_support(void);
int nvram_new_partition_support(void);

int BT_ConvertFunc(int oldid, int newid, char *src, char *dst);
int SBP_ConvertFunc(int oldid, int newid, char *src, char *dst);
int nvram_bt_default_value(void *dst);
extern pfCallbackForDaemon callback_for_nvram_daemon;

/* Per-LID "file exists" flags.  Defined in libcustom_nvram.so as .bss at
 * 0x11bc4 and consumed by the stock libfile_op.so; see spec/libcustom_nvram.md
 * for the size argument. */
extern unsigned char aCheckExistList[];
extern const int aNvRamConvertFuncTable[47];

#endif /* NVRAM_RECORDS_H */
