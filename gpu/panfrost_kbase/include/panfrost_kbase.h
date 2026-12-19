/*
 * panfrost_kbase.h - Panfrost DRM UAPI on top of ARM kbase (BASE_UK 10.0/10.2)
 *
 * This library presents the subset of the DRM Panfrost userspace API that
 * Mesa 20.3.4 uses, translated to the closed ARM kbase r7p0 user/kernel
 * interfaces of the MediaTek MT6737T 3.18 kernel (drivers/misc/mediatek/gpu/
 * gpu_mali/mali_midgard/mali-r7p0 BASE_UK 10.0 and the re-kbase port of
 * mali-r12p1 BASE_UK 10.2).  The minor version is negotiated at open.
 *
 * It is deliberately self-contained: the public header depends only on the
 * C library types, not on libdrm.
 */
#ifndef PANFROST_KBASE_H
#define PANFROST_KBASE_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

struct panfrost_kbase_version {
    int version_major;
    int version_minor;
    int version_patchlevel;
    const char *name;
    const char *date;
    const char *desc;
};

/*
 * Open /dev/mali0, negotiate kbase BASE_UK 10.0/10.2, set the context create
 * flags to 0 (none), map the kbase tracking page and fetch the GPU properties.
 * Returns a /dev/mali0 descriptor on success, -1 with errno on failure.
 */
int panfrost_kbase_open(void);

/* Close a descriptor returned by panfrost_kbase_open(). */
void panfrost_kbase_close(int fd);

/*
 * Non-zero if fd is an open /dev/mali0 (a descriptor from panfrost_kbase_open()
 * or a dup of one). Mesa's loader uses it in place of drmGetVersion() to name
 * the driver, since there is no DRM node.
 */
int panfrost_kbase_is_kbase_fd(int fd);

/*
 * dup() a descriptor of this layer and remember the copy as the same device,
 * so ioctls on the copy reach the right context (Gallium's pipe loader keeps
 * its own copy). Close the copy with panfrost_kbase_close().
 */
int panfrost_kbase_dup(int fd);

/*
 * Dispatch one Panfrost DRM ioctl (the numbers Mesa gets from
 * <drm-uapi/panfrost_drm.h> and <drm/drm.h>) and translate it to kbase UK
 * calls.  Returns 0 on success, -1 with errno on failure, like ioctl(2).
 */
int panfrost_kbase_ioctl(int fd, unsigned long request, void *arg);

/*
 * Replacement for drmGetVersion()/drmFreeVersion().  The version is the
 * userspace compatibility level this layer implements (1.1, so Panfrost's
 * PANFROST_BO_HEAP flag is used for growable BOs).
 */
struct panfrost_kbase_version *panfrost_kbase_get_version(int fd);
void panfrost_kbase_free_version(struct panfrost_kbase_version *version);

/*
 * Replacement for drmPrimeFDToHandle(2): import a dma-buf descriptor as a
 * kbase UMM allocation and return a Panfrost GEM handle.  Returns 0 on
 * success, -1 with errno on failure.
 */
int panfrost_kbase_prime_fd_to_handle(int fd, int prime_fd, uint32_t *handle);

/* Minimal syncobj replacement.  Flags use the DRM_SYNCOBJ_* values. */
#define PANFROST_KBASE_SYNCOBJ_CREATE_SIGNALED (1u << 0)
#define PANFROST_KBASE_SYNCOBJ_WAIT_FLAGS_WAIT_ALL (1u << 0)
#define PANFROST_KBASE_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT (1u << 1)

int panfrost_kbase_syncobj_create(int fd, uint32_t flags, uint32_t *handle);
int panfrost_kbase_syncobj_destroy(int fd, uint32_t handle);
int panfrost_kbase_syncobj_wait(int fd, const uint32_t *handles,
                                uint32_t num_handles, int64_t timeout_ns,
                                uint32_t flags, uint32_t *first_signaled);
int panfrost_kbase_syncobj_export_sync_file(int fd, uint32_t handle,
                                            int *sync_file_fd);
int panfrost_kbase_syncobj_import_sync_file(int fd, uint32_t handle,
                                            int sync_file_fd);

#ifdef __cplusplus
}
#endif

#endif /* PANFROST_KBASE_H */
