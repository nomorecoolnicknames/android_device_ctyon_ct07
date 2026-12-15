/*
 * ct07_ion.h - the ION kernel interface of this phone.
 *
 * Copied from the running kernel tree: drivers/staging/android/uapi/ion.h and
 * drivers/staging/android/ion/mtk/ion_drv.h (ref318). Only the parts the
 * closed userspace blobs use are declared here.
 */
#ifndef CT07_ION_H
#define CT07_ION_H

#include <linux/ioctl.h>
#include <stdint.h>

typedef int ion_user_handle_t;

#define ION_IOC_MAGIC 'I'

struct ct07_ion_allocation_data {
    size_t len;
    size_t align;
    unsigned int heap_id_mask;
    unsigned int flags;
    ion_user_handle_t handle;
};
struct ct07_ion_fd_data {
    ion_user_handle_t handle;
    int fd;
};
struct ct07_ion_handle_data {
    ion_user_handle_t handle;
};
struct ct07_ion_custom_data {
    unsigned int cmd;
    unsigned long arg;
};

#define ION_IOC_ALLOC _IOWR(ION_IOC_MAGIC, 0, struct ct07_ion_allocation_data)
#define ION_IOC_FREE _IOWR(ION_IOC_MAGIC, 1, struct ct07_ion_handle_data)
#define ION_IOC_MAP _IOWR(ION_IOC_MAGIC, 2, struct ct07_ion_fd_data)
#define ION_IOC_SHARE _IOWR(ION_IOC_MAGIC, 4, struct ct07_ion_fd_data)
#define ION_IOC_IMPORT _IOWR(ION_IOC_MAGIC, 5, struct ct07_ion_fd_data)
#define ION_IOC_CUSTOM _IOWR(ION_IOC_MAGIC, 6, struct ct07_ion_custom_data)
#define ION_IOC_SYNC _IOWR(ION_IOC_MAGIC, 7, struct ct07_ion_fd_data)

/* heaps: drivers/staging/android/ion/mtk/mtk_ion.h. The masks are bit
 * positions of the heap id, and the ids this phone registers are 1
 * (ion_drv.c:619, ION_HEAP_TYPE_SYSTEM_CONTIG), 10 and 11; id 2 (carveout) is
 * skipped because its base is 0 (ion_drv.c:579-583). A mask that names no
 * registered heap makes ion_alloc return -ENODEV (ion.c:589-591). */
#define ION_HEAP_SYSTEM_CONTIG_MASK (1 << 1)
#define ION_HEAP_MULTIMEDIA_MASK (1 << 10)
#define ION_HEAP_FB_MASK (1 << 11)

#define ION_FLAG_CACHED 1
#define ION_FLAG_CACHED_NEEDS_SYNC 2

/* commands: ion_drv.h */
#define ION_CMD_SYSTEM 0
#define ION_CMD_MULTIMEDIA 1

#define ION_MM_CONFIG_BUFFER 0
#define ION_MM_SET_DEBUG_INFO 1
#define ION_MM_GET_DEBUG_INFO 2
#define ION_MM_SET_SF_BUF_INFO 3
#define ION_MM_GET_SF_BUF_INFO 4

#define ION_SYS_CACHE_SYNC 0
#define ION_SYS_GET_PHYS 1
#define ION_SYS_GET_CLIENT 2
#define ION_SYS_SET_HANDLE_BACKTRACE 3
#define ION_SYS_SET_CLIENT_NAME 4
#define ION_SYS_DMA_OP 5

#define ION_CACHE_CLEAN_BY_RANGE 0
#define ION_CACHE_INVALID_BY_RANGE 1
#define ION_CACHE_FLUSH_BY_RANGE 2
#define ION_CACHE_CLEAN_BY_RANGE_USE_VA 3
#define ION_CACHE_INVALID_BY_RANGE_USE_VA 4
#define ION_CACHE_FLUSH_BY_RANGE_USE_VA 5
#define ION_CACHE_CLEAN_ALL 6
#define ION_CACHE_INVALID_ALL 7
#define ION_CACHE_FLUSH_ALL 8

#define ION_DMA_MAP_AREA 0
#define ION_DMA_UNMAP_AREA 1
#define ION_DMA_MAP_AREA_VA 2
#define ION_DMA_UNMAP_AREA_VA 3
#define ION_DMA_CACHE_FLUSH_ALL 4

#define ION_DMA_FROM_DEVICE 0
#define ION_DMA_TO_DEVICE 1
#define ION_DMA_BIDIRECTIONAL 2

#define ION_MM_DBG_NAME_LEN 16
#define ION_MM_SF_BUF_INFO_LEN 16

typedef struct ct07_ion_sys_cache_sync_param {
    ion_user_handle_t handle;
    void *va;
    unsigned int size;
    int sync_type;
} ct07_ion_sys_cache_sync_param_t;

typedef struct ct07_ion_sys_dma_param {
    ion_user_handle_t handle;
    void *va;
    unsigned int size;
    int dma_type;
    int dma_dir;
} ct07_ion_sys_dma_param_t;

typedef struct ct07_ion_sys_get_phys_param {
    ion_user_handle_t handle;
    unsigned int phy_addr;
    unsigned long len;
} ct07_ion_sys_get_phys_param_t;

typedef struct ct07_ion_sys_client_name {
    char name[ION_MM_DBG_NAME_LEN];
} ct07_ion_sys_client_name_t;

typedef struct ct07_ion_sys_data {
    int sys_cmd;
    union {
        ct07_ion_sys_cache_sync_param_t cache_sync_param;
        ct07_ion_sys_get_phys_param_t get_phys_param;
        void *get_client_param;
        ct07_ion_sys_client_name_t client_name_param;
        char record_param[92];
        ct07_ion_sys_dma_param_t dma_param;
    };
} ct07_ion_sys_data_t;

typedef struct ct07_ion_mm_buf_debug_info {
    ion_user_handle_t handle;
    char dbg_name[ION_MM_DBG_NAME_LEN];
    unsigned int value1;
    unsigned int value2;
    unsigned int value3;
    unsigned int value4;
} ct07_ion_mm_buf_debug_info_t;

typedef struct ct07_ion_mm_sf_buf_info {
    ion_user_handle_t handle;
    unsigned int info[ION_MM_SF_BUF_INFO_LEN];
} ct07_ion_mm_sf_buf_info_t;

typedef struct ct07_ion_mm_data {
    int mm_cmd;
    union {
        struct {
            ion_user_handle_t handle;
            int eModuleID;
            unsigned int security;
            unsigned int coherent;
        } config_buffer_param;
        ct07_ion_mm_buf_debug_info_t buf_debug_info_param;
        ct07_ion_mm_sf_buf_info_t sf_buf_info_param;
    };
} ct07_ion_mm_data_t;

/* The entry points the closed blobs import from libion_mtk.so (all of them
 * appear in the import lists of libcam_utils, libdpframework, the OMX codecs
 * and hwcomposer; see spec/SPEC-ion-mtk.md). */
int mt_ion_open(const char *name);
int ion_alloc_mm(int fd, size_t len, size_t align, unsigned int flags, ion_user_handle_t *handle);
int ion_alloc_syscontig(int fd, size_t len, size_t align, unsigned int flags,
                        ion_user_handle_t *handle);
/*
 * The stock blob's ion_mmap takes seven arguments with the address second
 * (.text:0xb08: r1 is the address handed to mmap, r2 the length, r3 the
 * protection, and flags/share_fd/offset are on the stack; every caller in the
 * phone tree passes all seven - libcam_utils, libcamdrv, libdpframework,
 * libvcodec_utility and both OMX codecs). A six-argument version here would
 * make them map the length they meant as an address.
 */
void *ion_mmap(int fd, unsigned char *addr, size_t length, int prot, int flags, int share_fd,
               off_t offset);
int ion_munmap(int fd, void *addr, size_t length);
int ion_share_close(int fd, int share_fd);
int ion_custom_ioctl(int fd, unsigned int cmd, void *arg);
/*
 * ion_cache_sync_flush_all does *not* send ION_SYS_CACHE_SYNC: the blob sends
 * ION_SYS_DMA_OP with ION_DMA_CACHE_FLUSH_ALL (.text:0xc94-0xcae, sys_cmd 5 in
 * the word at sp+0 and dma_type 4 at sp+0x10 of the ion_sys_data_t).
 *
 * The two *_va helpers take four arguments, the ion client first: .text:0xd50
 * stores r1 in the va field (sp+8) and r3 in the dma_dir field (sp+0x14), so the
 * descriptor is r0 and the third argument is not used by the blob at all (it
 * never writes the size word, and the kernel then flushes whatever the stack
 * held). This version sends the caller's size instead; see AUDIT.md.
 */
int ion_cache_sync_flush_all(int fd);
int ion_dma_map_area(int fd, ion_user_handle_t handle, int dir);
int ion_dma_unmap_area(int fd, ion_user_handle_t handle, int dir);
int ion_dma_map_area_va(int fd, void *start, size_t size, int dir);
int ion_dma_unmap_area_va(int fd, void *start, size_t size, int dir);

/* The plain dma-buf client, normally libion.so. It is provided here as well so
 * that the phone does not need the AOSP libion.so, which Android 11 no longer
 * ships. */
int ion_open(void);
int ion_close(int fd);
/* libion.so exports this; it answers 1 for this kernel and 0 for a legacy one,
 * after one ION_IOC_FREE(handle 0) probe per process (libion.so .text:0x92c) */
int ion_is_legacy(void);
int ion_alloc(int fd, size_t len, size_t align, unsigned int heap_mask, unsigned int flags,
              ion_user_handle_t *handle);
int ion_free(int fd, ion_user_handle_t handle);
int ion_share(int fd, ion_user_handle_t handle, int *share_fd);
int ion_map(int fd, ion_user_handle_t handle, size_t length, int prot, int flags, off_t offset,
            unsigned char **ptr);
int ion_import(int fd, int share_fd, ion_user_handle_t *handle);
int ion_sync_fd(int fd, int handle_fd);

#endif /* CT07_ION_H */
