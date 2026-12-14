/*
 * ion_mtk.c - the ION client of this phone: libion_mtk.so and libion.so in one
 * small library.
 *
 * The kernel side is drivers/staging/android/ion/ of the 3.18 tree in ref318.
 * The user side is derived from the stock libion_mtk.so in the phone tree: the
 * exported set is taken from its symbol table, and each function is a thin
 * wrapper around ioctl(2) with the argument structures from ion_drv.h. The
 * only behaviour that is not visible in the ABI - which heap each helper picks
 * - comes from the stock gralloc blob, which calls ION_IOC_ALLOC with heap
 * 0x400 (multimedia) or 0x800 (fb) and falls back from fb to multimedia when
 * the fb heap cannot satisfy the request.
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include "ct07_ion.h"

#ifndef ION_DEVICE
#define ION_DEVICE "/dev/ion"
#endif

int ion_open(void) {
    int fd = open(ION_DEVICE, O_RDONLY | O_CLOEXEC);
    return fd < 0 ? -errno : fd;
}

int ion_close(int fd) {
    if (fd < 0) return -EBADF;
    return close(fd);
}

int ion_alloc(int fd, size_t len, size_t align, unsigned int heap_mask, unsigned int flags,
              ion_user_handle_t *handle) {
    struct ct07_ion_allocation_data data;

    if (!handle) return -EINVAL;
    memset(&data, 0, sizeof(data));
    data.len = len;
    data.align = align;
    data.heap_id_mask = heap_mask;
    data.flags = flags;
    if (ioctl(fd, ION_IOC_ALLOC, &data)) return -errno;
    *handle = data.handle;
    return 0;
}

int ion_alloc_mm(int fd, size_t len, size_t align, unsigned int flags, ion_user_handle_t *handle) {
    return ion_alloc(fd, len, align, ION_HEAP_MULTIMEDIA_MASK, flags, handle);
}

int ion_alloc_syscontig(int fd, size_t len, size_t align, unsigned int flags,
                        ion_user_handle_t *handle) {
    return ion_alloc(fd, len, align, (1 << 0), flags, handle);
}

int ion_free(int fd, ion_user_handle_t handle) {
    struct ct07_ion_handle_data data;

    data.handle = handle;
    if (ioctl(fd, ION_IOC_FREE, &data)) return -errno;
    return 0;
}

int ion_share(int fd, ion_user_handle_t handle, int *share_fd) {
    struct ct07_ion_fd_data data;

    memset(&data, 0, sizeof(data));
    data.handle = handle;
    if (ioctl(fd, ION_IOC_SHARE, &data)) return -errno;
    *share_fd = data.fd;
    return 0;
}

int ion_import(int fd, int share_fd, ion_user_handle_t *handle) {
    struct ct07_ion_fd_data data;

    memset(&data, 0, sizeof(data));
    data.fd = share_fd;
    if (ioctl(fd, ION_IOC_IMPORT, &data)) return -errno;
    *handle = data.handle;
    return 0;
}

int ion_map(int fd, ion_user_handle_t handle, size_t length, int prot, int flags, off_t offset,
            unsigned char **ptr) {
    struct ct07_ion_fd_data data;
    unsigned char *mapped;

    memset(&data, 0, sizeof(data));
    data.handle = handle;
    if (ioctl(fd, ION_IOC_MAP, &data)) return -errno;
    mapped = mmap(NULL, length, prot, flags, data.fd, offset);
    close(data.fd);
    if (mapped == MAP_FAILED) return -errno;
    *ptr = mapped;
    return 0;
}

void *ion_mmap(int fd, size_t length, int prot, int flags, int share_fd, off_t offset) {
    void *p = mmap(NULL, length, prot, flags, share_fd, offset);

    (void)fd;
    return p == MAP_FAILED ? NULL : p;
}

int ion_munmap(int fd, void *addr, size_t length) {
    (void)fd;
    return munmap(addr, length);
}

int ion_share_close(int fd, int share_fd) {
    (void)fd;
    if (share_fd < 0) return -EBADF;
    return close(share_fd);
}

int ion_sync_fd(int fd, int handle_fd) {
    struct ct07_ion_fd_data data;

    memset(&data, 0, sizeof(data));
    data.fd = handle_fd;
    if (ioctl(fd, ION_IOC_SYNC, &data)) return -errno;
    return 0;
}

int ion_custom_ioctl(int fd, unsigned int cmd, void *arg) {
    struct ct07_ion_custom_data data;

    data.cmd = cmd;
    data.arg = (unsigned long)arg;
    if (ioctl(fd, ION_IOC_CUSTOM, &data)) return -errno;
    return 0;
}

/*
 * The stock libion_mtk.so names its ion client after the caller so that
 * /sys/kernel/debug/ion/clients shows who allocated what: it opens /dev/ion and
 * sends ION_SYS_SET_CLIENT_NAME. The name is truncated to 15 bytes.
 */
int mt_ion_open(const char *name) {
    ct07_ion_sys_data_t data;
    int fd = ion_open();

    if (fd < 0) return fd;
    if (!name) return fd;
    memset(&data, 0, sizeof(data));
    data.sys_cmd = ION_SYS_SET_CLIENT_NAME;
    strncpy(data.client_name_param.name, name, ION_MM_DBG_NAME_LEN - 1);
    /* A client that cannot be named is still usable, so a failure here is not
     * fatal; the stock blob only logs it. */
    ion_custom_ioctl(fd, ION_CMD_SYSTEM, &data);
    return fd;
}

static int dma_op(int fd, ion_user_handle_t handle, int dir, int type) {
    ct07_ion_sys_data_t data;

    memset(&data, 0, sizeof(data));
    data.sys_cmd = ION_SYS_DMA_OP;
    data.dma_param.handle = handle;
    data.dma_param.dma_type = type;
    data.dma_param.dma_dir = dir;
    return ion_custom_ioctl(fd, ION_CMD_SYSTEM, &data);
}

int ion_dma_map_area(int fd, ion_user_handle_t handle, int dir) {
    return dma_op(fd, handle, dir, ION_DMA_MAP_AREA);
}

int ion_dma_unmap_area(int fd, ion_user_handle_t handle, int dir) {
    return dma_op(fd, handle, dir, ION_DMA_UNMAP_AREA);
}

static int dma_op_va(int fd, void *start, size_t size, int dir, int type) {
    ct07_ion_sys_data_t data;

    memset(&data, 0, sizeof(data));
    data.sys_cmd = ION_SYS_DMA_OP;
    data.dma_param.va = start;
    data.dma_param.size = size;
    data.dma_param.dma_type = type;
    data.dma_param.dma_dir = dir;
    return ion_custom_ioctl(fd, ION_CMD_SYSTEM, &data);
}

int ion_dma_map_area_va(void *start, size_t size, int dir) {
    int fd = ion_open();
    int ret;

    if (fd < 0) return fd;
    ret = dma_op_va(fd, start, size, dir, ION_DMA_MAP_AREA_VA);
    close(fd);
    return ret;
}

int ion_dma_unmap_area_va(void *start, size_t size, int dir) {
    int fd = ion_open();
    int ret;

    if (fd < 0) return fd;
    ret = dma_op_va(fd, start, size, dir, ION_DMA_UNMAP_AREA_VA);
    close(fd);
    return ret;
}

int ion_cache_sync_flush_all(int fd) {
    ct07_ion_sys_data_t data;

    memset(&data, 0, sizeof(data));
    data.sys_cmd = ION_SYS_CACHE_SYNC;
    data.cache_sync_param.sync_type = ION_CACHE_FLUSH_ALL;
    return ion_custom_ioctl(fd, ION_CMD_SYSTEM, &data);
}
