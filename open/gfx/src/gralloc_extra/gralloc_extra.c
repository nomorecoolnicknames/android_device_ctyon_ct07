/*
 * gralloc_extra.c - replacement for /system/lib/libgralloc_extra.so.
 *
 * The library is a thin client: it finds the gralloc module, opens the "extra"
 * device the module publishes, and forwards every call to the function pointer
 * at a fixed offset in that device (query at 88, perform at 92; see
 * spec/SPEC-gralloc-extra.md).
 *
 * Both the C entry points and the C++ ones are provided. The C++ symbols are
 * exported under their Itanium-mangled names with asm labels instead of by
 * writing an android:: class, because the only thing the closed blobs need is
 * the symbol and the calling convention: GraphicBufferExtra holds one pointer
 * at offset 0 (its getInstance() result is dereferenced as that pointer in the
 * stock blob, ge.dis 0x18e8).
 */
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

#include <hardware/gralloc.h>
#include <hardware/hardware.h>

#include "ct07_gralloc.h"

#define GE_MAGIC 0x4d544745

struct graphic_buffer_extra {
    struct ct07_extra_device *dev;
};

static struct graphic_buffer_extra g_instance;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

extern int gbe_singleton_lock __asm__("_ZN7android9SingletonINS_18GraphicBufferExtraEE5sLockE");
extern void *gbe_singleton_instance
    __asm__("_ZN7android9SingletonINS_18GraphicBufferExtraEE9sInstanceE");
int gbe_singleton_lock;
void *gbe_singleton_instance;

static struct ct07_extra_device *get_device(void) {
    hw_module_t const *module = NULL;
    struct hw_device_t *dev = NULL;

    if (g_instance.dev) return g_instance.dev;
    pthread_mutex_lock(&g_lock);
    if (!g_instance.dev) {
        if (hw_get_module(GRALLOC_HARDWARE_MODULE_ID, &module) == 0 &&
            module->methods->open(module, "extra", &dev) == 0)
            g_instance.dev = (struct ct07_extra_device *)dev;
    }
    pthread_mutex_unlock(&g_lock);
    return g_instance.dev;
}

static inline ct07_private_handle_t *priv(buffer_handle_t h) {
    return (ct07_private_handle_t *)h;
}

/* ---- public C API ----------------------------------------------------- */
/*
 * Failure answers of the stock blob when it cannot get the extra device at all
 * (measured: the harness runs without a property area, so hw_get_module()
 * fails): query and perform return -2, the six deprecated entry points return
 * -1, and sf_init still returns 0 because it ignores the failed query. Those
 * are the codes used here.
 */
#define GE_NO_DEVICE -2
#define GE_NO_DEVICE_DEPRECATED -1

int gralloc_extra_query(buffer_handle_t handle, int attribute, void *out) {
    struct ct07_extra_device *dev = get_device();

    if (!dev) return GE_NO_DEVICE;
    if (!dev->query) return CT07_GE_NO_IMPLEMENTATION;
    return dev->query(dev, handle, attribute, out);
}

int gralloc_extra_perform(buffer_handle_t handle, int attribute, void *in) {
    struct ct07_extra_device *dev = get_device();

    if (!dev) return GE_NO_DEVICE;
    if (!dev->perform) return CT07_GE_NO_IMPLEMENTATION;
    return dev->perform(dev, handle, attribute, in);
}

int gralloc_extra_getIonFd(buffer_handle_t handle, int *idx, int *num) {
    struct ct07_extra_device *dev = get_device();

    if (!dev) return GE_NO_DEVICE_DEPRECATED;
    if (!dev->getIonFd) return CT07_GE_NO_IMPLEMENTATION;
    return dev->getIonFd(dev, handle, idx, num);
}

int gralloc_extra_getBufInfo(buffer_handle_t handle, ct07_buffer_info_t *info) {
    struct ct07_extra_device *dev = get_device();

    if (!dev) return GE_NO_DEVICE_DEPRECATED;
    if (!dev->getBufInfo) return CT07_GE_NO_IMPLEMENTATION;
    return dev->getBufInfo(dev, handle, info);
}

int gralloc_extra_getSecureBuffer(buffer_handle_t handle, int *type, int *hbuffer) {
    struct ct07_extra_device *dev = get_device();

    if (!dev) return GE_NO_DEVICE_DEPRECATED;
    if (!dev->getSecureBuffer) return CT07_GE_NO_IMPLEMENTATION;
    return dev->getSecureBuffer(dev, handle, type, hbuffer);
}

int gralloc_extra_setBufParameter(buffer_handle_t handle, int mask, int value) {
    struct ct07_extra_device *dev = get_device();

    if (!dev) return GE_NO_DEVICE_DEPRECATED;
    if (!dev->setBufParameter) return CT07_GE_NO_IMPLEMENTATION;
    return dev->setBufParameter(dev, handle, mask, value);
}

int gralloc_extra_getMVA(buffer_handle_t handle, int32_t *mva) {
    struct ct07_extra_device *dev = get_device();

    if (!dev) return GE_NO_DEVICE_DEPRECATED;
    if (!dev->getMVA) return CT07_GE_NO_IMPLEMENTATION;
    return dev->getMVA(dev, handle, mva);
}

int gralloc_extra_setBufInfo(buffer_handle_t handle, const char *str) {
    struct ct07_extra_device *dev = get_device();

    if (!dev) return GE_NO_DEVICE_DEPRECATED;
    if (!dev->setBufInfo) return CT07_GE_NO_IMPLEMENTATION;
    return dev->setBufInfo(dev, handle, str);
}

/* ---- sf_info helpers --------------------------------------------------
 * Pure field updates on the 64-byte structure; identical to the stock code at
 * ge.dis 0x19bc (status at offset 36) and 0x19cc (status2 at offset 56). */
int gralloc_extra_sf_set_status(ct07_sf_info_t *sf_info, int32_t mask, int32_t value) {
    if (!sf_info) return -EINVAL;
    sf_info->status = (sf_info->status & ~mask) | (value & mask);
    return 0;
}

int gralloc_extra_sf_set_status2(ct07_sf_info_t *sf_info, int32_t mask, int32_t value) {
    if (!sf_info) return -EINVAL;
    sf_info->status2 = (sf_info->status2 & ~mask) | (value & mask);
    return 0;
}

/*
 * Fill in the default SurfaceFlinger info for a buffer: zero it, ask the module
 * for the format, and mark YUV buffers as BT.601 full range. The format list is
 * the one the stock blob tests at ge.dis 0x1aa6..0x1ad8:
 *   fmt & ~0x20 == HAL_PIXEL_FORMAT_YV12 (0x11)  -> YV12 and NV21
 *   fmt == YV12 + 0x10                            -> YUV420_888 (0x23)
 *   fmt - 0x7f000000 - 1 <= 1                     -> NV12_BLK, NV12_BLK_FCM
 *   fmt == 0x10c                                  -> YUYV
 */
int gralloc_extra_sf_init(buffer_handle_t handle, ct07_sf_info_t *sf_info) {
    int format = 0;
    int ret;

    if (!sf_info) return -EINVAL;
    memset(sf_info, 0, sizeof(*sf_info));
    ret = gralloc_extra_query(handle, CT07_GE_GET_FORMAT, &format);
    (void)ret; /* the stock keeps going with format 0 if the query fails */

    if ((format & ~0x20) == CT07_FMT_YV12 || format == CT07_FMT_YV12 + 0x10 ||
        format == CT07_FMT_NV12_BLK || format == CT07_FMT_NV12_BLK + 1 ||
        format == CT07_FMT_YUYV) {
        gralloc_extra_sf_set_status(sf_info, (int32_t)0xe0000000, (int32_t)0x20000000);
    }
    return 0;
}

/* ---- C++ ABI surface (mangled names kept for the closed blobs) --------- */
void gbe_ctor(struct graphic_buffer_extra *self) __asm__("_ZN7android18GraphicBufferExtraC1Ev");
void gbe_ctor(struct graphic_buffer_extra *self) {
    self->dev = get_device();
}
void gbe_ctor2(struct graphic_buffer_extra *self) __asm__("_ZN7android18GraphicBufferExtraC2Ev");
void gbe_ctor2(struct graphic_buffer_extra *self) { gbe_ctor(self); }
void gbe_dtor(struct graphic_buffer_extra *self) __asm__("_ZN7android18GraphicBufferExtraD1Ev");
void gbe_dtor(struct graphic_buffer_extra *self) { (void)self; }
void gbe_dtor2(struct graphic_buffer_extra *self) __asm__("_ZN7android18GraphicBufferExtraD2Ev");
void gbe_dtor2(struct graphic_buffer_extra *self) { (void)self; }

struct graphic_buffer_extra *gbe_get_instance(void)
    __asm__("_ZN7android9SingletonINS_18GraphicBufferExtraEE11getInstanceEv");
struct graphic_buffer_extra *gbe_get_instance(void) {
    get_device();
    g_instance.dev = g_instance.dev ? g_instance.dev : get_device();
    return &g_instance;
}

void *gbe_has_instance(void) __asm__("_ZN7android9SingletonINS_18GraphicBufferExtraEE11hasInstanceEv");
void *gbe_has_instance(void) { return g_instance.dev ? &g_instance : NULL; }

int gbe_query(struct graphic_buffer_extra *self, const native_handle_t *handle, int attribute,
              void *out)
    __asm__("_ZN7android18GraphicBufferExtra5queryEPK13native_handle29GRALLOC_EXTRA_ATTRIBUTE_QUERYPv");
int gbe_query(struct graphic_buffer_extra *self, const native_handle_t *handle, int attribute,
              void *out) {
    struct ct07_extra_device *dev = self && self->dev ? self->dev : get_device();

    if (!dev || !dev->query) return -ENODEV;
    return dev->query(dev, (buffer_handle_t)handle, attribute, out);
}

int gbe_perform(struct graphic_buffer_extra *self, const native_handle_t *handle, int attribute,
                void *in)
    __asm__("_ZN7android18GraphicBufferExtra7performEPK13native_handle31GRALLOC_EXTRA_ATTRIBUTE_PERFORMPv");
int gbe_perform(struct graphic_buffer_extra *self, const native_handle_t *handle, int attribute,
                void *in) {
    struct ct07_extra_device *dev = self && self->dev ? self->dev : get_device();

    if (!dev) return GE_NO_DEVICE;
    if (!dev->perform) return CT07_GE_NO_IMPLEMENTATION;
    return dev->perform(dev, (buffer_handle_t)handle, attribute, in);
}

int gbe_get_ion_fd(struct graphic_buffer_extra *self, const native_handle_t *handle, int *idx,
                   int *num)
    __asm__("_ZN7android18GraphicBufferExtra8getIonFdEPK13native_handlePiS4_");
int gbe_get_ion_fd(struct graphic_buffer_extra *self, const native_handle_t *handle, int *idx,
                   int *num) {
    (void)self;
    return gralloc_extra_getIonFd((buffer_handle_t)handle, idx, num);
}

int gbe_get_secure_buffer(struct graphic_buffer_extra *self, const native_handle_t *handle,
                          int *type, int *hbuffer)
    __asm__("_ZN7android18GraphicBufferExtra15getSecureBufferEPK13native_handlePiS4_");
int gbe_get_secure_buffer(struct graphic_buffer_extra *self, const native_handle_t *handle,
                          int *type, int *hbuffer) {
    (void)self;
    return gralloc_extra_getSecureBuffer((buffer_handle_t)handle, type, hbuffer);
}

int gbe_get_buf_info(struct graphic_buffer_extra *self, const native_handle_t *handle, void *info)
    __asm__("_ZN7android18GraphicBufferExtra10getBufInfoEPK13native_handleP21gralloc_buffer_info_t");
int gbe_get_buf_info(struct graphic_buffer_extra *self, const native_handle_t *handle, void *info) {
    (void)self;
    return gralloc_extra_getBufInfo((buffer_handle_t)handle, (ct07_buffer_info_t *)info);
}

int gbe_set_buf_parameter(struct graphic_buffer_extra *self, const native_handle_t *handle,
                          int mask, int value)
    __asm__("_ZN7android18GraphicBufferExtra15setBufParameterEPK13native_handleii");
int gbe_set_buf_parameter(struct graphic_buffer_extra *self, const native_handle_t *handle,
                          int mask, int value) {
    (void)self;
    return gralloc_extra_setBufParameter((buffer_handle_t)handle, mask, value);
}

int gbe_get_mva(struct graphic_buffer_extra *self, const native_handle_t *handle, int32_t *mva)
    __asm__("_ZN7android18GraphicBufferExtra6getMVAEPK13native_handlePi");
int gbe_get_mva(struct graphic_buffer_extra *self, const native_handle_t *handle, int32_t *mva) {
    (void)self;
    return gralloc_extra_getMVA((buffer_handle_t)handle, mva);
}

int gbe_set_buf_info(struct graphic_buffer_extra *self, const native_handle_t *handle,
                     const char *str)
    __asm__("_ZN7android18GraphicBufferExtra10setBufInfoEPK13native_handlePKc");
int gbe_set_buf_info(struct graphic_buffer_extra *self, const native_handle_t *handle,
                     const char *str) {
    (void)self;
    return gralloc_extra_setBufInfo((buffer_handle_t)handle, str);
}
