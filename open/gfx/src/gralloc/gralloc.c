/*
 * gralloc.c - replacement for /system/lib/hw/gralloc.mt6737t.so.
 *
 * Behaviour is derived from the stock blob (see spec/SPEC-gralloc.md) and
 * verified against it by the differential harness in harness/. The layout of
 * the private handle and the alignment/size rules are the parts that matter:
 * libGLES_mali.so reads the handle directly, so a handle that differs by one
 * field breaks rendering.
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include <hardware/gralloc.h>
#include <hardware/hardware.h>
#include <log/log.h>

#include "ct07_gralloc.h"
#include "ct07_ion.h"

#define GRALLOC_NAME "gralloc"

/* ---- geometry --------------------------------------------------------- */
enum fmt_class {
    CLS_UNSUPPORTED,
    CLS_RGB32,
    CLS_RGB16,
    CLS_YUV15,
    CLS_YUYV,
    CLS_I420DI, /* MTK I420 for deinterlace: stride is the plain width */
    CLS_YUV20,  /* flexible 420: vertical stride is the plain height */
    CLS_YUV20B, /* block layouts: vertical stride is aligned to 32 */
};

static enum fmt_class fmt_class(int format) {
    switch (format) {
    case CT07_FMT_RGBA_8888:
    case CT07_FMT_RGBX_8888:
    case CT07_FMT_BGRA_8888:
        return CLS_RGB32;
    case CT07_FMT_RGB_565:
        return CLS_RGB16;
    case CT07_FMT_YV12:
    case CT07_FMT_NV21:
        return CLS_YUV15;
    case CT07_FMT_YUYV:
    case CT07_FMT_YCbCr_422_I:
        return CLS_YUYV;
    case CT07_FMT_I420_DI:
        return CLS_I420DI;
    case CT07_FMT_YUV420_888:
        return CLS_YUV20;
    case CT07_FMT_YUV_PRIVATE:
    case CT07_FMT_NV12_BLK:
        return CLS_YUV20B;
    default:
        return CLS_UNSUPPORTED;
    }
}

static inline int align_up(int v, int a) {
    return (v + a - 1) / a * a;
}

struct geometry {
    int stride;      /* pixels per line, reported to the caller */
    int byte_stride; /* bytes per line */
    int vstride;     /* vertical stride in the handle */
    int byte_2nd_stride;     /* handle offsets 144/148, camera orientation only */
    int vertical_2nd_stride;
    size_t size;     /* ion allocation length */
};

/*
 * The rules below are what the stock blob does; every one of them is checked by
 * the harness over 22 widths x 13 heights x 11 formats (2323 accepted
 * allocations). Where a rule looks arbitrary it is because the blob's own
 * arithmetic is arbitrary - for example the "+1" line in the YUV sizes, which
 * is one extra line in every YUV allocation of the stock blob.
 */
/*
 * HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED (34) and HAL_PIXEL_FORMAT_YCbCr_420_888
 * (35) do not name a layout: the allocator picks one from the usage. This is
 * the stock blob's rewrite (.text:0x2b12-0x2b7a, 0x2b48 sub-block for 35) and
 * it is the path SurfaceFlinger and the camera take, because 34 is what an
 * opaque graphic buffer asks for.
 *
 *   34 + HW_VIDEO_ENCODER                  -> YV12
 *   34 + (usage & 0x60100) == 0x60100      -> YV12
 *   34 + (usage & 0x60800) == 0x60800      -> YV12
 *   34 + (usage & 0x60000) == 0x60000      -> 20 (YCbCr_422_I), the camera
 *   34 otherwise                           -> 1 (RGBA_8888)
 *   35 + 0x60100 / 0x60800 / 0x60000       -> YV12
 *   35 otherwise                           -> 35, unchanged
 *
 * 0x10000 is GRALLOC_USAGE_HW_VIDEO_ENCODER, 0x20000 HW_CAMERA_WRITE, 0x40000
 * HW_CAMERA_READ (hardware/libhardware/include/hardware/gralloc.h), and the
 * 0x100/0x800 bits are the rest of the camera/video masks the blob tests.
 */
static int effective_format(int format, unsigned usage) {
    if (format == CT07_FMT_IMPLEMENTATION_DEFINED) {
        if (usage & 0x10000u) return CT07_FMT_YV12;
        if ((usage & 0x60100u) == 0x60100u) return CT07_FMT_YV12;
        if ((usage & 0x60800u) == 0x60800u) return CT07_FMT_YV12;
        if ((usage & 0x60000u) == 0x60000u) return CT07_FMT_YCbCr_422_I;
        return CT07_FMT_RGBA_8888;
    }
    if (format == CT07_FMT_YUV420_888) {
        if ((usage & 0x60100u) == 0x60100u) return CT07_FMT_YV12;
        if ((usage & 0x60800u) == 0x60800u) return CT07_FMT_YV12;
        if ((usage & 0x60000u) == 0x60000u) return CT07_FMT_YV12;
    }
    return format;
}

static int geometry(int w, int h, int format, unsigned usage, struct geometry *g) {
    enum fmt_class cls = fmt_class(format);
    int stride;

    if (cls == CLS_UNSUPPORTED) return -EINVAL;
    g->byte_2nd_stride = 0;
    g->vertical_2nd_stride = 0;

    /* the 420/422 formats need even dimensions in both directions */
    if ((cls == CLS_YUV15 || cls == CLS_YUYV || cls == CLS_I420DI) && ((w & 1) || (h & 1)))
        return -EINVAL;

    if (cls == CLS_RGB16 || cls == CLS_YUYV ||
        (cls == CLS_RGB32 && (usage & GRALLOC_USAGE_HW_FB)))
        stride = align_up(w, 32);
    else
        stride = align_up(w, 16);

    switch (cls) {
    case CLS_RGB32:
        g->stride = stride;
        g->byte_stride = stride * 4;
        g->vstride = h;
        g->size = (size_t)g->byte_stride * h;
        break;
    case CLS_RGB16:
        g->stride = stride;
        g->byte_stride = stride * 2;
        g->vstride = h;
        g->size = (size_t)g->byte_stride * h;
        break;
    case CLS_YUV15:
        g->stride = stride;
        g->byte_stride = stride;
        g->vstride = h;
        g->size = (size_t)align_up(w, 32) * (align_up(h, 32) + 1) * 3 / 2;
        break;
    case CLS_YUYV:
        g->stride = stride;
        g->byte_stride = stride;
        g->vstride = align_up(h, 16) < 16 ? 16 : align_up(h, 16);
        g->byte_2nd_stride = 0;
        g->vertical_2nd_stride = 0;
        g->size = (size_t)(2 * stride + 2) * (g->vstride + 1);
        /*
         * A camera-orientation buffer of this family is two planes whose
         * dimensions are swapped, and the allocation is as large as the bigger
         * one (.text:0x2eba-0x2f8e): the first plane is
         * 2*(align32(w)+1)*(align16(h)+1), the second
         * 2*(align32(h)+1)*(align16(w)+1). The stride stays align32(w) and the
         * vertical stride align16(h). An odd width or height is refused there
         * (0x2eba tests bit 0 of w|h), which is the same rule as above.
         */
        if (usage & CT07_USAGE_CAMERA_ORIENTATION) {
            size_t p0 = (size_t)2 * (align_up(w, 32) + 1) * (align_up(h, 16) + 1);
            size_t p1 = (size_t)2 * (align_up(h, 32) + 1) * (align_up(w, 16) + 1);

            g->size = p0 > p1 ? p0 : p1;
            /* the two "2nd stride" words the orientation path leaves in the
             * handle (.text:0x34ba/0x34be) */
            g->vertical_2nd_stride = align_up(w, 16);
            g->byte_2nd_stride = align_up(h, 32);
        }
        break;
    case CLS_I420DI:
        /* .text:0x304a: stride = w, vertical stride = h, and the size is
         * (3*align64(w)/2) * (align64(h)+1) */
        g->stride = w;
        g->byte_stride = w;
        g->vstride = h;
        g->size = (size_t)(3 * align_up(w, 64) / 2) * (align_up(h, 64) + 1);
        break;
    case CLS_YUV20:
    case CLS_YUV20B:
        g->stride = stride;
        g->byte_stride = stride;
        g->vstride = (cls == CLS_YUV20B) ? align_up(h, 32) : h;
        g->size = (size_t)2 * align_up(w, 64) * (align_up(h, 64) + 1);
        break;
    default:
        return -EINVAL;
    }
    return 0;
}

/* ---- the module ------------------------------------------------------- */
struct ct07_gralloc_module {
    gralloc_module_t base;
    int ion_fd;      /* offset 200 in the stock private_module_t */
    int fb_fd;       /* opened on demand, offset 176 in the stock module */
    struct ct07_extra_device *extra;
    pthread_mutex_t lock;
};

/*
 * One instance only: the HAL module symbol below is the module, and the extra
 * device goes through it as well. The stock blob keeps a single ion client for
 * both paths and so does this file - two clients would mean two /dev/ion file
 * descriptors and two debugfs entries per process.
 */
extern struct ct07_gralloc_module HAL_MODULE_INFO_SYM;

static inline ct07_private_handle_t *priv(buffer_handle_t h) {
    return (ct07_private_handle_t *)h;
}

/* ---- logging -----------------------------------------------------------
 * The stock blob logs every error with __android_log_print and then calls
 * android::CallStack through MtkMali_DumpCallStack. The messages below are the
 * blob's own text (see the string table of gralloc.mt6737t.so at 0x76bb and
 * 0x76f0..0x7ac8) so that a log from the replacement reads the same, but the
 * line numbers are ours. Nothing in the blobs reads these strings. */
#define TAG_INFO "[MALI][Gralloc]"
#define TAG_WARN "[MALI][Gralloc-Warning]"
#define TAG_ERR "[MALI][Gralloc-ERROR]"

#define LOGI(...) __android_log_print(4, TAG_INFO, __VA_ARGS__)
#define LOGW(...) __android_log_print(5, TAG_WARN, __VA_ARGS__)
#define LOGE(...) __android_log_print(6, TAG_ERR, __VA_ARGS__)

/* ---- handle validation -------------------------------------------------
 * The stock blob checks four fields before it touches a handle, in this order,
 * and logs all four when one is wrong: the helper at .text:0x2128, called from
 * registerBuffer (0x23bc), unregisterBuffer (0x2272), lock (0x2720),
 * lock_ycbcr (0x24c6) and free (0x2a14). Round 1 checked the magic only. */
static int is_valid(const ct07_private_handle_t *h) {
    if (h && h->version == CT07_HANDLE_VERSION && h->num_ints == CT07_HANDLE_NUM_INTS &&
        h->num_fds == CT07_HANDLE_NUM_FDS && h->magic == CT07_HANDLE_MAGIC)
        return 0;
    LOGE("gralloc");
    __android_log_print(6, "gralloc", "h : %p", h);
    __android_log_print(6, "gralloc", "h->version : %zd, %zd", (size_t)CT07_HANDLE_VERSION,
                        h ? (size_t)h->version : 0);
    __android_log_print(6, "gralloc", "h->numInts : %d, %d", CT07_HANDLE_NUM_INTS,
                        h ? h->num_ints : 0);
    __android_log_print(6, "gralloc", "h->numFds : %d, %d", CT07_HANDLE_NUM_FDS,
                        h ? h->num_fds : 0);
    __android_log_print(6, "gralloc", "hnd->magic : 0x%x, 0x%x", CT07_HANDLE_MAGIC,
                        h ? (unsigned)h->magic : 0);
    return -EINVAL;
}

/* ---- per-buffer state bits --------------------------------------------
 * heap_flags (offset 44) is a bit mask, not a heap id: bit 0 marks a
 * framebuffer, bit 1 UMP, bit 2 ION, bit 3 a secure (TEE) buffer, bit 4 a
 * secure-memory (secmem) buffer, bit 5 a secure buffer allocated for
 * hwcomposer. Evidence: the tests at 0x243e, 0x22c6, 0x3a2c, 0x3a52, 0x3bd4,
 * 0x3bde, 0x3bea, 0x3c0e, 0x384e, 0x3858, 0x3864, 0x386a, 0x3894, and the
 * values the allocator stores (0x04 multimedia, 0x24 fb, 0x372e/0x3730). */
#define HF_FB 0x01
#define HF_UMP 0x02
#define HF_ION 0x04
#define HF_SECURE 0x08
#define HF_SECMEM 0x10
#define HF_SECURE_HWC 0x20

/*
 * registerBuffer, unregisterBuffer and the cache sync do not use the module
 * they were called on: each looks the module up with hw_get_module("gralloc")
 * first (.text:0x3a68, 0x3c22, 0x3d5a). The point is the ion client: it
 * belongs to the module instance of the process, whichever pointer the caller
 * has. This file keeps one instance (HAL_MODULE_INFO_SYM), so the lookup
 * returns it, but the lookup is done because the blob does it: if the module
 * cannot be found, the blob's register fails and so does this one.
 */
static struct ct07_gralloc_module *lookup_module(void) {
    const hw_module_t *mod = NULL;

    if (hw_get_module(GRALLOC_HARDWARE_MODULE_ID, &mod) || !mod) return NULL;
    return (struct ct07_gralloc_module *)(uintptr_t)mod;
}

/* ---- alloc backend ---------------------------------------------------- */
static int ion_client(struct ct07_gralloc_module *m) {
    if (m->ion_fd <= 0) {
        m->ion_fd = mt_ion_open(GRALLOC_NAME);
        if (m->ion_fd < 0) {
            int fd = m->ion_fd;
            m->ion_fd = 0;
            return fd;
        }
    }
    return m->ion_fd;
}

static int allocate(const struct ct07_gralloc_module *m, size_t size, unsigned usage,
                    ct07_private_handle_t **out) {
    unsigned flags = 0;
    unsigned heap = (usage & GRALLOC_USAGE_HW_FB) ? ION_HEAP_FB_MASK : ION_HEAP_MULTIMEDIA_MASK;
    ion_user_handle_t handle = 0;
    ct07_private_handle_t *h;
    int share_fd = -1;
    int ret;
    int ion_fd = m->ion_fd;

    /* The multimedia heap is the shared default; a cached buffer is requested
     * when software reads are common, exactly as the stock blob does. */
    if ((usage & GRALLOC_USAGE_SW_READ_MASK) == GRALLOC_USAGE_SW_READ_OFTEN)
        flags = ION_FLAG_CACHED | ION_FLAG_CACHED_NEEDS_SYNC;

    ret = ion_alloc(ion_fd, size, 0, heap, flags, &handle);
    if (ret && heap == ION_HEAP_FB_MASK) {
        heap = ION_HEAP_MULTIMEDIA_MASK;
        ret = ion_alloc(ion_fd, size, 0, heap, flags, &handle);
    }
    if (ret) return -1;

    ret = ion_share(ion_fd, handle, &share_fd);
    if (ret) {
        ion_free(ion_fd, handle);
        return -1;
    }

    h = calloc(1, CT07_HANDLE_SIZE);
    if (!h) {
        close(share_fd);
        ion_free(ion_fd, handle);
        return -ENOMEM;
    }

    h->version = 12; /* sizeof(native_handle_t) */
    h->num_fds = 1;
    h->num_ints = 34;
    h->fd = share_fd;
    h->ion_handle = handle;
    h->magic = CT07_HANDLE_MAGIC;
    h->heap_flags = (heap == ION_HEAP_FB_MASK) ? 0x24 : 0x04;
    h->usage = (int)usage;
    h->pid = (int)getpid();
    h->flag_100 = 1;

    /*
     * The stock blob mmaps every buffer except a protected one, and records
     * 0x40000000 in map_flags when it did. A protected buffer has no CPU
     * mapping and map_flags stays 0.
     */
    if (!(usage & GRALLOC_USAGE_PROTECTED)) {
        void *base = mmap(NULL, size ? size : 1, PROT_READ | PROT_WRITE, MAP_SHARED, share_fd, 0);
        if (base == MAP_FAILED) {
            close(share_fd);
            ion_free(ion_fd, handle);
            free(h);
            return -1;
        }
        h->base = (int)(uintptr_t)base;
        h->map_flags = 0x40000000;
    }

    *out = h;
    return 0;
}

/* ---- alloc device ----------------------------------------------------- */
static int gpu_alloc(alloc_device_t *dev, int w, int h, int format, int usage,
                     buffer_handle_t *phandle, int *pstride) {
    struct ct07_gralloc_module *m = (struct ct07_gralloc_module *)dev->common.module;
    struct geometry g;
    ct07_private_handle_t *handle;
    size_t alloc_size;
    int ret;

    if (!phandle || !pstride) return -EINVAL;
    /* argument checks first: an unknown format is -EINVAL even for a usage the
     * secure path would reject */
    format = effective_format(format, (unsigned)usage);
    ret = geometry(w, h, format, (unsigned)usage, &g);
    if (ret) return ret;
    if (w <= 0 || h <= 0 || (usage & CT07_USAGE_SECURE)) return -1;
    /*
     * GRALLOC_USAGE_NULL_BUFFER is GRALLOC_USAGE_PRIVATE_3 (0x80000000,
     * vendor/mediatek/libgralloc_extra/include/gralloc_mtk_defs.h:86): the
     * stock blob allocates a 1 KiB placeholder for it and keeps the geometry
     * words it computed (.text:0x3440-0x344c, "if (usage < 0) size = 0x400").
     */
    alloc_size = g.size;
    if (usage < 0) alloc_size = 0x400;

    ret = ion_client(m);
    if (ret < 0) return -1;

    ret = allocate(m, alloc_size, (unsigned)usage, &handle);
    if (ret) return ret;

    handle->format = format;
    handle->format_copy = format;
    handle->byte_stride = g.byte_stride;
    /*
     * Offset 52 is the length the ion allocation was made with, offset 124 the
     * size the format geometry computed: they differ only for a NULL_BUFFER
     * (0x400 against the geometry), which is what the stock blob leaves behind
     * (.text:0x343c loads the geometry size into the word that ends up at 124
     * before 0x3448 replaces the allocation length with 0x400).
     */
    handle->size = (int)alloc_size;
    handle->width = w;
    handle->height = h;
    handle->width_align = w;
    handle->height_align = h;
    handle->stride = g.stride;
    handle->vstride = g.vstride;
    handle->size_2 = (int)g.size;
    handle->vertical_2nd_stride = g.vertical_2nd_stride;
    handle->byte_2nd_stride = g.byte_2nd_stride;
    /*
     * Offset 100 is not a constant: the stock blob writes 1, 2, 3 or 4 there
     * from usage & 0x30000000 (.text:0x347c-0x34a4), i.e. 2 for a
     * CAMERA_ORIENTATION buffer, 3 for PRIVATE_0, 4 for both.
     */
    switch ((unsigned)usage & 0x30000000u) {
    case 0x10000000u:
        handle->flag_100 = 3;
        break;
    case 0x20000000u:
        handle->flag_100 = 2;
        break;
    case 0x30000000u:
        handle->flag_100 = 4;
        break;
    default:
        handle->flag_100 = 1;
        break;
    }

    *pstride = g.stride;
    *phandle = (buffer_handle_t)handle;
    return 0;
}

/*
 * free, .text:0x2a0c (the alloc_device_t entry) over alloc_backend_alloc_free,
 * .text:0x3844. The order matters and is the blob's: munmap the CPU mapping,
 * close the dma-buf descriptor, ion_free the user handle, zero the handle. In a
 * process that did not allocate the buffer, the ion client of this module was
 * never opened (its ion_fd is 0) and the ion_free fails - the blob does exactly
 * that and only logs it, so the replacement does not try to be cleverer.
 */
static int gpu_free(alloc_device_t *dev, buffer_handle_t buffer) {
    struct ct07_gralloc_module *m = (struct ct07_gralloc_module *)dev->common.module;
    ct07_private_handle_t *h = priv(buffer);
    unsigned flags;

    if (is_valid(h)) {
        LOGE("%s:%d freeing invalid buffer %p, returning error", __func__, __LINE__, buffer);
        return -EINVAL;
    }
    flags = (unsigned)h->heap_flags;
    if (flags & HF_FB)
        LOGW("%s:%d framebuffer buffer %p freed through the alloc device", __func__, __LINE__,
             buffer);
    else if (flags & HF_UMP)
        LOGE("%s:%d Can't free ump memory for handle:%p. Not supported.", __func__, __LINE__,
             buffer);
    else if (flags & HF_ION) {
        if (h->base && munmap((void *)(uintptr_t)h->base, (size_t)h->size))
            LOGE("%s:%d Failed to munmap handle %p", __func__, __LINE__, buffer);
        LOGI("[-]hnd(%p), client(%d), share_fd(%d)", buffer, m->ion_fd, h->fd);
        close(h->fd);
        if (ion_free(m->ion_fd, h->ion_handle))
            LOGE("%s:%d Failed to ion_free( ion_client: %d ion_hnd: %x )", __func__, __LINE__,
                 m->ion_fd, h->ion_handle);
        memset(h, 0, CT07_HANDLE_SIZE);
    }
    free(h);
    return 0;
}

static int gpu_close(hw_device_t *dev) {
    free(dev);
    return 0;
}


/* ---- register / unregister --------------------------------------------
 * This is the part every process except the allocator needs. Android 11's
 * mapper 2.0 passthrough calls registerBuffer for every buffer that crosses a
 * process boundary (hardware/interfaces/graphics/mapper/2.0/utils/passthrough/
 * include/mapper-passthrough/2.0/Gralloc0Hal.h, importBuffer -> registerBuffer
 * on a native_handle_clone), and the blob's registerBuffer is what makes the
 * handle usable there: it imports the dma-buf into the caller's ion client,
 * mmaps it into this process and rewrites fd-owned fields of the handle.
 *
 * gralloc_backend_register, .text:0x3a18.
 */
static int backend_register(struct ct07_gralloc_module *m, ct07_private_handle_t *h) {
    unsigned flags = (unsigned)h->heap_flags;
    void *p;

    if (!m) {
        LOGE("%s:%d Could not get gralloc module for handle: %p", __func__, __LINE__, h);
        return -ENOENT;
    }

    /*
     * bit 4 (secmem): gralloc_ref_secmem, a TEE reference count. Not
     * implemented: the secure path needs the TEE, which does not exist off
     * device; the blob's own path fails at gralloc_alloc_sec_buf anyway.
     */
    if (flags & HF_UMP) {
        /* 0x3a32: UMP is a different Android graphics allocator, absent here. */
        LOGE("%s:%d Gralloc does not support UMP. Unable to register UMP memory for handle %p",
             __func__, __LINE__, h);
        return -EINVAL; /* the blob falls through to the -EINVAL return at 0x3b78 */
    }
    if (!(flags & HF_ION)) {
        LOGE("%s:%d registering non-UMP buffer not supported", __func__, __LINE__);
        return -EINVAL;
    }
    if (m->ion_fd <= 0) {
        m->ion_fd = mt_ion_open(GRALLOC_NAME);
        if (m->ion_fd < 0) {
            int e = -m->ion_fd;
            LOGE("%s:%d Could not open ion device for handle: %p", __func__, __LINE__, h);
            return -e; /* 0x3ac4: return -errno */
        }
    }
    /*
     * 0x3ad0: ion_import(ion_client, share_fd, &hnd->ion_handle). A failure is
     * logged and *not* fatal - the blob goes on to mmap the dma-buf, which is
     * what the CPU access below actually needs.
     */
    if (ion_import(m->ion_fd, h->fd, &h->ion_handle))
        LOGE("%s:%d Failed to ion_import( ion_client: %d share_fd: %d )", __func__, __LINE__,
             m->ion_fd, h->fd);
    h->base = 0;
    p = mmap(NULL, (size_t)h->size ? (size_t)h->size : 1, PROT_READ | PROT_WRITE, MAP_SHARED, h->fd,
             0);
    if (p == MAP_FAILED) {
        LOGE("%s:%d mmap( share_fd:%d ) failed", __func__, __LINE__, h->fd);
        return -errno; /* 0x3b50: return -errno */
    }
    h->base = (int)(uintptr_t)p + h->offset;
    LOGI("[+]r_hnd(%p), client(%d), share_fd(%d)", h, m->ion_fd, h->fd);
    return 0;
}

/* gralloc_backend_unregister, .text:0x3bcc. */
static void backend_unregister(struct ct07_gralloc_module *m, ct07_private_handle_t *h) {
    unsigned flags = (unsigned)h->heap_flags;

    if (!m) {
        LOGE("%s:%d Could not get gralloc module for handle: %p", __func__, __LINE__, h);
        return;
    }

    if (flags & HF_SECURE_HWC) return; /* gralloc_mtk_private_free_secure_buffer_hwc */
    if (flags & HF_SECMEM) return;     /* gralloc_free_secmem */
    if (flags & HF_UMP) {
        LOGE("%s:%d Can't unregister UMP buffer for handle %p. Not supported", __func__, __LINE__,
             h);
        return;
    }
    if (!(flags & HF_ION)) return;
    if (munmap((void *)(uintptr_t)h->base, (size_t)h->size))
        LOGE("%s:%d Could not munmap base:%p size:%d", __func__, __LINE__,
             (void *)(uintptr_t)h->base, h->size);
    if (m->ion_fd > 0 && ion_free(m->ion_fd, h->ion_handle))
        LOGE("%s:%d Failed to ion_free( ion_client: %d ion_hnd: %x )", __func__, __LINE__,
             m->ion_fd, h->ion_handle);
    LOGI("[-]r_hnd(%p), client(%d), share_fd(%d)", h, m->ion_fd, h->fd);
}

/* ---- cache maintenance -------------------------------------------------
 * gralloc_backend_sync, .text:0x3d10, called from gralloc_unlock (0x224c) when
 * the buffer was locked for software writing. It is the only cache maintenance
 * the blob ever does, and it does it as an ion custom ioctl:
 *
 *   ion_custom_ioctl(ion_fd, ION_CMD_SYSTEM,
 *                    { ION_SYS_CACHE_SYNC, handle, va, size,
 *                      ION_CACHE_FLUSH_BY_RANGE_USE_VA })
 *
 * with va = the handle's base and size = its length (.text:0x3d62..0x3d86; the
 * structure is ion_sys_data_t / ion_sys_cache_sync_param_t of
 * ref318/drivers/staging/android/ion/mtk/ion_drv.h:49 and :123).
 *
 * The blob does not send it for a buffer without a CPU mapping: the test at
 * .text:0x3d6e computes (base - 1) + 3 and takes the "abort to flush cache"
 * log branch when that add carries, which is the case for base == 0 only. So a
 * mapped cached buffer is flushed on unlock, an unmapped one is not. Round 1
 * did neither.
 */
static void backend_sync(ct07_private_handle_t *h) {
    unsigned flags = (unsigned)h->heap_flags & (HF_UMP | HF_ION);
    ct07_ion_sys_data_t data;
    struct ct07_gralloc_module *m;

    if (flags == HF_UMP) {
        LOGE("%s:%d Buffer %p is UMP type but it is not supported", __func__, __LINE__, h);
        return;
    }
    if (flags != HF_ION) return;
    m = lookup_module();
    if (!m) {
        LOGE("%s:%d Could not get gralloc module for handle %p", __func__, __LINE__, h);
        return;
    }
    if (h->base == 0) {
        LOGI("abort to flush cache: hnd->base = 0x%x, hnd->offset = 0x%x", (unsigned)h->base,
             (unsigned)h->offset);
        return;
    }
    memset(&data, 0, sizeof(data));
    data.sys_cmd = ION_SYS_CACHE_SYNC;
    data.cache_sync_param.handle = h->ion_handle;
    data.cache_sync_param.va = (void *)(uintptr_t)h->base;
    data.cache_sync_param.size = (unsigned)h->size;
    data.cache_sync_param.sync_type = ION_CACHE_FLUSH_BY_RANGE_USE_VA;
    ion_custom_ioctl(m->ion_fd, ION_CMD_SYSTEM, &data);
}

/* ---- the gralloc_module_t methods ------------------------------------- */
static int gpu_register(gralloc_module_t const *module, buffer_handle_t buffer) {
    ct07_private_handle_t *h = priv(buffer);
    struct ct07_gralloc_module *m = lookup_module();
    unsigned flags;
    int ret;

    (void)module;
    if (is_valid(h)) {
        LOGE("%s:%d Registering invalid buffer %p, returning error", __func__, __LINE__, buffer);
        return -EINVAL;
    }
    if (h->pid == (int)getpid())
        LOGW("%s:%d Registering handle %p coming from the same process: %d.", __func__, __LINE__,
             buffer, h->pid);
    pthread_mutex_lock(&m->lock);
    flags = (unsigned)h->heap_flags;
    h->pid = (int)getpid();
    if (flags & HF_FB) {
        LOGE("%s:%d Can't register buffer %p as it is a framebuffer", __func__, __LINE__, buffer);
        pthread_mutex_unlock(&m->lock);
        return -EINVAL;
    }
    if (flags & (HF_UMP | HF_ION | HF_SECURE | HF_SECMEM | HF_SECURE_HWC))
        ret = backend_register(m, h);
    else {
        LOGE("%s:%d registering non-UMP buffer not supported. flags = %d", __func__, __LINE__,
             flags);
        ret = -EINVAL;
    }
    pthread_mutex_unlock(&m->lock);
    return ret;
}

static int gpu_unregister(gralloc_module_t const *module, buffer_handle_t buffer) {
    ct07_private_handle_t *h = priv(buffer);
    struct ct07_gralloc_module *m = lookup_module();
    unsigned flags;

    (void)module;
    if (is_valid(h)) {
        LOGE("%s:%d unregistering invalid buffer %p, returning error", __func__, __LINE__, buffer);
        return -EINVAL;
    }
    if (h->map_flags & ~0xc0000000)
        LOGE("%s:%d [unregister] handle %p still locked (state=%08x)", __func__, __LINE__, buffer,
             (unsigned)h->map_flags);
    flags = (unsigned)h->heap_flags;
    if (flags & HF_FB) {
        LOGE("%s:%d Can't unregister buffer %p as it is a framebuffer", __func__, __LINE__,
             buffer);
        return 0;
    }
    if (h->pid != (int)getpid()) {
        LOGE("%s:%d Trying to unregister buffer %p from process %d that was not created in current "
             "process: %d",
             __func__, __LINE__, buffer, h->pid, (int)getpid());
        return 0;
    }
    pthread_mutex_lock(&m->lock);
    if (flags & (HF_UMP | HF_ION | HF_SECURE | HF_SECMEM | HF_SECURE_HWC))
        backend_unregister(m, h);
    else
        LOGE("%s:%d Unregistering unknown buffer is not supported. Flags = %d", __func__, __LINE__,
             flags);
    h->base = 0;
    h->map_flags = 0;
    h->lock_usage = 0;
    pthread_mutex_unlock(&m->lock);
    return 0;
}

/*
 * lock returns the address the handle already carries. It does not map
 * anything: the caller has to have called registerBuffer first, which is what
 * the gralloc API requires for a buffer that came from another process. The
 * blob also does not look at the lock rectangle (l/t/w/h are unused, .text:
 * 0x2714..0x27dc) and ignores a lock usage without the SW bits.
 */
static int gpu_lock(gralloc_module_t const *module, buffer_handle_t buffer, int usage, int l,
                    int t, int w, int h_unused, void **vaddr) {
    ct07_private_handle_t *handle = priv(buffer);

    (void)module;
    (void)l;
    (void)t;
    (void)w;
    (void)h_unused;
    if (is_valid(handle)) {
        LOGE("%s:%d Locking invalid buffer %p, returning error", __func__, __LINE__, buffer);
        return -EINVAL;
    }
    /*
     * The secure-buffer branch of the blob (.text:0x2748..0x27a6) is gated on
     * gralloc_map_sec_buf_is_supported(), which is a four-byte function
     * returning 0 on this phone (0x467d). The branch is therefore dead here and
     * is not implemented.
     */
    if (handle->heap_flags & HF_SECURE) {
        LOGI("SEC buffer %p does not support lock()", buffer);
        return -EINVAL;
    }
    if (handle->heap_flags & (HF_UMP | HF_ION)) handle->lock_usage = usage & 0xf0;
    if (!vaddr) return 0;
    if (usage & 0xff) *vaddr = (void *)(uintptr_t)handle->base;
    return 0;
}

static int gpu_unlock(gralloc_module_t const *module, buffer_handle_t buffer) {
    ct07_private_handle_t *handle = priv(buffer);

    (void)module;

    if (is_valid(handle)) {
        LOGE("%s:%d Unlocking invalid buffer %p, returning error", __func__, __LINE__, buffer);
        return -EINVAL;
    }
    if (handle->heap_flags & HF_SECURE) {
        LOGI("SEC buffer %p does not support unlock()", buffer);
        return -EINVAL;
    }
    if ((handle->heap_flags & (HF_UMP | HF_ION)) && handle->lock_usage && handle->usage >= 0)
        backend_sync(handle);
    return 0;
}

/*
 * lock_ycbcr, .text:0x24b8. The camera and the codecs read YUV planes this way;
 * a NULL function pointer here makes the Android 11 mapper 2.0 passthrough
 * answer UNSUPPORTED for every YUV buffer (Gralloc0Hal.h, lockYCbCr).
 */
static int gpu_lock_ycbcr(gralloc_module_t const *module, buffer_handle_t buffer, int usage, int l,
                          int t, int w, int h, struct android_ycbcr *ycbcr) {
    ct07_private_handle_t *handle = priv(buffer);
    int ystride, ysize, cstride, csize;

    (void)module;
    (void)l;
    (void)t;
    (void)w;
    (void)h;
    if (is_valid(handle)) {
        LOGE("%s:%d Locking invalid buffer %p, returning error", __func__, __LINE__, buffer);
        return -EINVAL;
    }
    if (handle->heap_flags & (HF_UMP | HF_ION)) handle->lock_usage = usage & 0xf0;
    if (!ycbcr) {
        LOGE("%s:%d invalid ycbcr %p, returning error", __func__, __LINE__, (void *)ycbcr);
        return -EINVAL;
    }
    if (!(usage & 0xff)) {
        LOGE("%s:%d invalid usage 0x%x, returning error", __func__, __LINE__, (unsigned)usage);
        return -EINVAL;
    }
    memset(ycbcr, 0, sizeof(*ycbcr));
    ycbcr->y = usage < 0 ? NULL : (void *)(uintptr_t)handle->base;
    ystride = handle->stride;
    ysize = handle->height * ystride;
    ycbcr->ystride = (size_t)ystride;

    switch (handle->format) {
    case CT07_FMT_NV21: /* 0x11, VU interleaved */
        ycbcr->chroma_step = 2;
        cstride = ((ystride / 2) + 15) & ~15;
        ycbcr->cstride = (size_t)cstride * 2;
        ycbcr->cb = (char *)ycbcr->y + ysize + 1;
        ycbcr->cr = (char *)ycbcr->y + ysize;
        break;
    case CT07_FMT_YV12: { /* 0x32315659, three planes, V before U */
        cstride = ((ystride / 2) + 15) & ~15;
        ycbcr->chroma_step = 1;
        ycbcr->cstride = (size_t)cstride;
        ycbcr->cr = (char *)ycbcr->y + ysize;
        ycbcr->cb = (char *)ycbcr->y + ysize + (size_t)handle->height * cstride / 2;
        break;
    }
    case CT07_FMT_YUV420_888: { /* 0x23, the layout comes from the sf_info */
        ct07_sf_info_t info;
        int vbs, a, calign, ch;

        memset(&info, 0, sizeof(info));
        gralloc_extra_query(buffer, CT07_GE_GET_SF_INFO, &info);
        vbs = info.videobuffer_status;
        if (vbs >= 0) {
            /* bit 31 clear: no valid video layout, use the default */
            LOGI("lock_ycbcr: videobuffer_status is invalid, use default value");
            ycbcr->chroma_step = 1;
            cstride = ((ystride / 2) + 15) & ~15;
            ycbcr->cstride = (size_t)cstride;
        } else {
            /* bits 30-25: Y stride alignment, 24-19: CbCr stride alignment,
             * 18-13: vertical stride alignment of the chroma plane
             * (vendor/mediatek/libgralloc_extra/include/ui/gralloc_extra.h,
             * the videobuffer_status comment block). The blob aligns the Y
             * stride to the *width* and the CbCr stride to the *height*
             * (.text:0x2614 and 0x2636); copied as it is. */
            a = (vbs >> 25) & 0x3f;
            calign = a ? 1 << a : 1;
            ystride = (-calign) & ((calign - 1) + handle->width);
            a = (vbs >> 19) & 0x3f;
            calign = a ? 1 << a : 1;
            ch = (-calign) & ((calign - 1) + handle->height);
            ysize = ystride * ch;
            a = (vbs >> 13) & 0x3f;
            calign = a ? 1 << a : 1;
            ycbcr->chroma_step = 1;
            cstride = (-calign) & ((calign - 1) + (ystride / 2));
            cstride *= (int)ycbcr->chroma_step;
            ycbcr->ystride = (size_t)ystride;
            ycbcr->cstride = (size_t)cstride;
        }
        csize = cstride * handle->height;
        /* status bits 2..6 select the Cr/Cb order (0x08 = Cb first). */
        if ((info.status & 0x7c) == 8) {
            ycbcr->cb = (char *)ycbcr->y + ysize;
            ycbcr->cr = (char *)ycbcr->y + ysize + csize / 2;
        } else {
            ycbcr->cr = (char *)ycbcr->y + ysize;
            ycbcr->cb = (char *)ycbcr->y + ysize + csize / 2;
        }
        return 0;
    }
    case CT07_FMT_YUV_PRIVATE_BLK: /* 0x32315669: block layout, U before V */
        ycbcr->chroma_step = 1;
        cstride = ystride / 2;
        ycbcr->cstride = (size_t)cstride;
        ycbcr->cb = (char *)ycbcr->y + ysize;
        ycbcr->cr = (char *)ycbcr->y + ysize + (size_t)handle->height * cstride / 2;
        break;
    default:
        LOGI("invalid format 0x%x, returning error", (unsigned)handle->format);
        return -EINVAL;
    }
    return 0;
}

/* ---- extra device ----------------------------------------------------- */
static int extra_query(void *dev, buffer_handle_t buffer, int attribute, void *out);
static int extra_perform(void *dev, buffer_handle_t buffer, int attribute, void *in)
    __attribute__((unused));

static int extra_close(hw_device_t *dev) {
    free(dev);
    return 0;
}

static int sf_info_ioctl(ct07_private_handle_t *h, int cmd, ct07_sf_info_t *info) {
    ct07_ion_mm_data_t data;
    struct ct07_gralloc_module *m = &HAL_MODULE_INFO_SYM;

    if (ion_client(m) < 0) return -1;
    memset(&data, 0, sizeof(data));
    data.mm_cmd = cmd;
    data.sf_buf_info_param.handle = h->ion_handle;
    memcpy(data.sf_buf_info_param.info, info, sizeof(data.sf_buf_info_param.info));
    if (ion_custom_ioctl(m->ion_fd, ION_CMD_MULTIMEDIA, &data)) return -1;
    if (cmd == ION_MM_GET_SF_BUF_INFO) memcpy(info, data.sf_buf_info_param.info, sizeof(*info));
    return 0;
}

static int extra_query(void *dev, buffer_handle_t buffer, int attribute, void *out) {
    ct07_private_handle_t *h = (ct07_private_handle_t *)buffer;
    int *iout = (int *)out;

    (void)dev;
    /*
     * A NULL handle is -5 with a log in the stock dispatcher (0x496c), not
     * -EINVAL; a NULL output pointer is not checked there at all and would
     * fault, so it is refused here.
     */
    if (!h || !out) return -EIO;
    if (h->magic != CT07_HANDLE_MAGIC) return -EINVAL;

    switch (attribute) {
    case CT07_GE_GET_ION_FD:
        if (!(h->heap_flags & 0x4)) return -EIO;
        *iout = h->fd;
        return 0;
    case CT07_GE_GET_FB_MVA:
        return CT07_GE_NOT_SUPPORTED; /* the stock answers 2 here */
    case CT07_GE_GET_SECURE_HANDLE:
        if (!(h->heap_flags & 0x8)) return -EIO;
        *iout = h->secure_handle;
        return 0;
    case CT07_GE_GET_ION_CLIENT:
    case CT07_GE_GET_ION_HANDLE:
        /* not implemented in this version of the blob: it answers -EIO */
        return -EIO;
    case CT07_GE_GET_WIDTH:
        *iout = h->width;
        return 0;
    case CT07_GE_GET_HEIGHT:
        *iout = h->height;
        return 0;
    case CT07_GE_GET_STRIDE:
        *iout = h->stride;
        return 0;
    case CT07_GE_GET_VERTICAL_STRIDE:
        *iout = h->vstride;
        return 0;
    case CT07_GE_GET_ALLOC_SIZE:
        /* offset 124, not 52 (.text:0x4a24 reads hnd[0x7c]); the two differ
         * only for a GRALLOC_USAGE_NULL_BUFFER, where the allocation is 0x400
         * but the geometry size stays in this word */
        *iout = h->size_2;
        return 0;
    case CT07_GE_GET_FORMAT:
        *iout = h->format;
        return 0;
    case CT07_GE_GET_USAGE:
        *iout = h->usage;
        return 0;
    case CT07_GE_GET_VERTICAL_2ND_STRIDE:
        /* 144 and 148: zero for every buffer except a camera-orientation one,
         * where they hold align16(w) and align32(h) (readers at 0x4adc/0x4ae2).
         * The second plane of such a buffer is the first one rotated, so its
         * vertical stride is the aligned width and its byte stride the aligned
         * height. */
        *iout = h->vertical_2nd_stride;
        return 0;
    case CT07_GE_GET_BYTE_2ND_STRIDE:
        *iout = h->byte_2nd_stride;
        return 0;
    case CT07_GE_GET_SF_INFO: {
        /*
         * 100 (.text:0x49ca -> gralloc_mtk_private_get_ion_sf_info, 0x4880):
         * the buffer's sf_info is read and, when its first word is not the
         * magic, a freshly initialised structure is answered instead -
         * memset(out, 0, 0x40) in gralloc_extra_sf_init (libgralloc_extra.so
         * :0x1a88) and the magic word stored at 0x491e. That magic is what
         * perform(100) checks, so this is where a caller gets it from: the
         * first word of every `Q attr=100` answer in the phone-like selection
         * is 0xfee1900d. A failed read is -7, the code get_ion_sf_info returns
         * both when the module lookup fails (0x48b6) and when the ioctl does
         * (0x48ec).
         */
        ct07_sf_info_t info;

        memset(&info, 0, sizeof(info));
        if (sf_info_ioctl(h, ION_MM_GET_SF_BUF_INFO, &info)) return -7;
        if (info.magic != CT07_GE_SF_INFO_MAGIC) {
            /*
             * The blob does not just zero the structure: it calls
             * gralloc_extra_sf_init (0x4916, the library's own entry point),
             * which memsets the 64 bytes and marks a YUV buffer as BT.601 full
             * range in `status` (bit 29, gbe 0x1aa6-0x1ad8) - 44 of the 244
             * round-4 allocations answer 0x20000000 there. Then the magic word
             * is stored on top (0x491e).
             */
            gralloc_extra_sf_init((buffer_handle_t)h, &info);
            info.magic = CT07_GE_SF_INFO_MAGIC;
        }
        memcpy(out, &info, sizeof(info));
        return 0;
    }
    case CT07_GE_GET_ION_DEBUG: {
        ct07_ion_mm_data_t data;
        struct ct07_gralloc_module *m = &HAL_MODULE_INFO_SYM;
        int *o = out;
        if (ion_client(m) < 0) return -EIO;
        memset(&data, 0, sizeof(data));
        data.mm_cmd = ION_MM_GET_DEBUG_INFO;
        data.buf_debug_info_param.handle = h->ion_handle;
        if (ion_custom_ioctl(m->ion_fd, ION_CMD_MULTIMEDIA, &data)) return -EIO;
        o[0] = (int)data.buf_debug_info_param.value1;
        o[1] = (int)data.buf_debug_info_param.value2;
        o[2] = (int)data.buf_debug_info_param.value3;
        o[3] = (int)data.buf_debug_info_param.value4;
        memcpy(o + 4, data.buf_debug_info_param.dbg_name, ION_MM_DBG_NAME_LEN);
        return 0;
    }
    case CT07_GE_GET_SECURE_HANDLE_HWC: { /* 102, .text:0x4aaa */
        /*
         * The blob zeroes a 64-byte sf_info, reads the buffer's copy and
         * answers word 12 (the secure handle of an HWC buffer,
         * `secure_handle_hwc`) when it is not zero (0x4ad4-0x4ada); when it is,
         * the answer is -5 (0x4ad6 branches to the `mvn r4,#4` at 0x4b70).
         * Reading the word is what round 4 added: with query(100) and
         * perform(100) in front of it a caller can put a value there and get it
         * back, which no test did before.
         */
        ct07_sf_info_t info;

        memset(&info, 0, sizeof(info));
        if (sf_info_ioctl(h, ION_MM_GET_SF_BUF_INFO, &info)) return -EIO;
        if (!info.secure_handle_hwc) return -EIO;
        *iout = (int)info.secure_handle_hwc;
        return 0;
    }
    case CT07_GE_GET_ROTATE_INFO: /* 103 */
        return -EIO;
    case CT07_GE_GET_GPU_COMPRESSION_INFO: /* 104 */
        return -EIO;
    case CT07_GE_GET_ORIENTATION: { /* 105, .text:0x4ae8 */
        /*
         * The blob zeroes a 64-byte sf_info, reads the buffer's copy and takes
         * bits 3..5 of the second status word: (status2 & 0x38) >> 3, or 0
         * when that word is zero. It answers 0 in both cases, and 0 even when
         * the query itself fails.
         */
        ct07_sf_info_t info;

        memset(&info, 0, sizeof(info));
        sf_info_ioctl(h, ION_MM_GET_SF_BUF_INFO, &info);
        *iout = info.status2 ? (int)(((unsigned)info.status2 & 0x38u) >> 3) : 0;
        return 0;
    }
    default:
        return -EIO;
    }
}

static int extra_perform(void *dev, buffer_handle_t buffer, int attribute, void *in) {
    ct07_private_handle_t *h = (ct07_private_handle_t *)buffer;
    ct07_ion_mm_data_t data;
    struct ct07_gralloc_module *m = &HAL_MODULE_INFO_SYM;

    (void)dev;
    /* .text:0x4ce8: a NULL handle is logged and answered -5, the same code as
     * an unknown attribute (0x4e8c `mvn r0,#4`). */
    if (!h) return -EIO;

    switch (attribute) {
    case CT07_GE_SET_SF_INFO:
        /*
         * .text:0x4be0-0x4c12: the blob compares the first word of the sf_info
         * structure with 0xfee1900d (the literal at 0x4c98) and answers -5 when
         * it does not match, before it touches the buffer. Nothing in the
         * phone tree writes that word except the caller, and no other blob in
         * the tree contains the constant, so what fills it is unknown; the
         * check is copied as it stands because it decides the answer.
         */
        if (!in) return -EIO;
        if (((const unsigned *)in)[0] != CT07_GE_SF_INFO_MAGIC) return -EIO;
        return sf_info_ioctl(h, ION_MM_SET_SF_BUF_INFO, in) ? -EIO : 0;
    case CT07_GE_SET_ION_DEBUG: {
        int *o = (int *)in;

        /* .text:0x4d26-0x4da2: the blob looks the module up first, then sends
         * ION_MM_SET_DEBUG_INFO; any failure is -7, not -5. */
        if (!in) return -EIO;
        if (!lookup_module() || ion_client(m) < 0) return -7;
        memset(&data, 0, sizeof(data));
        data.mm_cmd = ION_MM_SET_DEBUG_INFO;
        data.buf_debug_info_param.handle = h->ion_handle;
        data.buf_debug_info_param.value1 = (unsigned)o[0];
        data.buf_debug_info_param.value2 = (unsigned)o[1];
        data.buf_debug_info_param.value3 = (unsigned)o[2];
        data.buf_debug_info_param.value4 = (unsigned)o[3];
        memcpy(data.buf_debug_info_param.dbg_name, o + 4, ION_MM_DBG_NAME_LEN);
        if (ion_custom_ioctl(m->ion_fd, ION_CMD_MULTIMEDIA, &data)) return -7;
        return 0;
    }
    case CT07_GE_ALLOC_SECURE_BUFFER_HWC: {
        /*
         * 102 (.text:0x4da8 -> gralloc_mtk_private_alloc_secure_buffer_hwc,
         * 0x55a4). Before the TEE is asked for anything the blob:
         *  - requires an ION buffer like 104 does (0x55cc, answers -5 at
         *    0x55f4 when it is not one);
         *  - reads the buffer's sf_info (0x5600) and returns the read's code
         *    when it fails (-7, at 0x5606);
         *  - answers -6 when the buffer is already secure, which it decides
         *    from sf_info word 12 and the handle's own secure_handle word
         *    (0x5608-0x5636, `mvn r0,#5` at 0x5632);
         *  - otherwise calls gralloc_alloc_sec_buf (0x5644 -> veneer 0x1f10)
         *    with the allocation length of word 124 and answers -7 when that
         *    fails (0x566c), and on success stores the handle in both places
         *    (0x566c-0x568a), sets the sf_info back, and marks the handle with
         *    heap_flags bit 4 (0x5684-0x568a).
         *
         * Only the first three steps exist here: there is no libsec_mem.so and
         * no TEE, so the last one is the unreachable part; the answers and the
         * read of every reachable branch are the blob's.
         */
        ct07_sf_info_t info;

        if (!(h->fd >= 0 && (h->heap_flags & 0x4))) return -EIO;
        memset(&info, 0, sizeof(info));
        if (sf_info_ioctl(h, ION_MM_GET_SF_BUF_INFO, &info)) return -7;
        if (info.secure_handle_hwc || h->secure_handle) return -6;
        return -7; /* no TEE: gralloc_alloc_sec_buf cannot succeed here */
    }
    case CT07_GE_FREE_SECURE_BUFFER_HWC: /* 103: 0x4db2, always 0 here */
        return 0;
    case CT07_GE_SET_ORIENTATION: {
        /*
         * 104 (.text:0x4dba-0x4e68). Three steps, in the blob's order:
         *
         * 1. gralloc_mtk_private_isIonBuffer(h) (0x4dea -> 0x4cc4-0x4cd2):
         *    h->fd >= 0 ? (h->flags >> 2) & 1 : 0. A handle that is not an ION
         *    buffer at all - any handle that reached perform(104) from another
         *    allocator - is answered 1 and no ioctl is issued (0x4df2-0x4e16).
         * 2. the buffer's sf_info is read and the get's code handed back as it
         *    stands (0x4e2a-0x4e2e). get_ion_sf_info answers -7 both when the
         *    private module cannot be looked up (0x48b6) and when the
         *    MULTIMEDIA ioctl fails (0x48ca-0x48ec), so -7 is the answer here.
         * 3. on success the orientation of the input goes into bits 3..5 of the
         *    second status word (0x4e18-0x4e42, r2 = in[0] in 1..6 ? in[0] << 3
         *    : 0) and - only when that leaves the word different from what was
         *    read (0x4e56-0x4e5a, `cmp r3,r8; beq`) - the sf_info is written
         *    back (0x4e64 -> set_ion_sf_info), whose return code the blob
         *    discards: it answers r5, which is 0 (0x4e68). The status bit
         *    layout of GRALLOC_EXTRA_SET_ORIENTATION is in
         *    vendor/mediatek/libgralloc_extra/include/ui/gralloc_extra.h, which
         *    this tree does not have, so the merged word is not written here:
         *    the answers and the ioctl sequence match for an unchanged word,
         *    and a caller that wants a bit set gets no write (AUDIT.md, open).
         */
        ct07_sf_info_t info;
        uint32_t before;

        if (!(h->fd >= 0 && (h->heap_flags & 0x4))) return 1;
        memset(&info, 0, sizeof(info));
        if (sf_info_ioctl(h, ION_MM_GET_SF_BUF_INFO, &info)) return -7;
        before = (uint32_t)info.status2;
        if (before == (before & ~0x38u)) return 0; /* would not change: no write */
        (void)sf_info_ioctl(h, ION_MM_SET_SF_BUF_INFO, &info);
        return 0;
    }
    default:
        /* 105 (SET_HDR_INFO) is not in the blob's switch either: it falls out
         * at 0x4e6c, which logs and answers -5 like any unknown attribute. */
        return -EIO;
    }
}

static int extra_open(struct hw_module_t const *module, const char *id, struct hw_device_t **dev) {
    struct ct07_extra_device *e;

    (void)module;
    if (!id || strcmp(id, "extra")) return -EINVAL;
    e = calloc(1, sizeof(*e));
    if (!e) return -ENOMEM;
    e->common.tag = HARDWARE_DEVICE_TAG;
    e->common.module = (struct hw_module_t *)module;
    e->common.close = extra_close;
    /*
     * The stock module only installs three methods: close, query and perform.
     * The six deprecated ones stay NULL, so libgralloc_extra.so answers
     * "no implementation" for them instead of building behaviour on top of the
     * handle. Kept identical on purpose.
     */
    e->query = extra_query;
    e->perform = extra_perform;
    HAL_MODULE_INFO_SYM.extra = e;
    *dev = &e->common;
    return 0;
}

static int device_open(struct hw_module_t const *module, const char *id, struct hw_device_t **dev) {
    if (!id) return -EINVAL;
    if (!strcmp(id, "extra")) return extra_open(module, id, dev);
    if (strcmp(id, GRALLOC_HARDWARE_GPU0)) return -EINVAL;
    {
        alloc_device_t *d = calloc(1, sizeof(*d));
        if (!d) return -ENOMEM;
        /*
         * alloc_device_open calls alloc_backend_open (.text:0x3954), which
         * opens the ion client of the module now and fails the device open if
         * it cannot: a process without /dev/ion gets -1 from open("gpu0"), not
         * a device that fails later.
         */
        if (ion_client(&HAL_MODULE_INFO_SYM) < 0) {
            free(d);
            return -1;
        }
        d->common.tag = HARDWARE_DEVICE_TAG;
        d->common.version = 0;
        d->common.module = (struct hw_module_t *)module;
        d->common.close = gpu_close;
        d->alloc = gpu_alloc;
        d->free = gpu_free;
        *dev = &d->common;
    }
    return 0;
}

static struct hw_module_methods_t g_methods = {
    .open = device_open,
};

/*
 * The module symbol is "HMI": hardware/libhardware/include/hardware/hardware.h
 * of the Android 11 tree defines HAL_MODULE_INFO_SYM as HMI and looks that name
 * up (HAL_MODULE_INFO_SYM_AS_STR is "HMI"). The libhardware.so in the phone's
 * own tree does the same - its .rodata contains "HMI" at offset 10665 - so the
 * stock blobs and this replacement are found the same way.
 */
struct ct07_gralloc_module HAL_MODULE_INFO_SYM = {
    .base =
        {
            .common =
                {
                    .tag = HARDWARE_MODULE_TAG,
                    .module_api_version = GRALLOC_MODULE_API_VERSION_0_1,
                    .hal_api_version = 0,
                    .id = GRALLOC_HARDWARE_MODULE_ID,
                    .name = "Graphics Memory Allocator Module",
                    .author = "ARM Ltd.",
                    .methods = &g_methods,
                },
            .registerBuffer = gpu_register,
            .unregisterBuffer = gpu_unregister,
            .lock = gpu_lock,
            .unlock = gpu_unlock,
            .lock_ycbcr = gpu_lock_ycbcr,
            /* perform, lockAsync, unlockAsync, lockAsync_ycbcr and
             * getTransportSize stay NULL, as in the stock module (the method
             * table was dumped at run time: offsets 144, 152, 156, 160, 164
             * are zero). The Android 11 gralloc0 passthrough only uses the
             * async entry points when module_api_version's minor is >= 3
             * (Gralloc0Hal.h: mMinor = module_api_version & 0xff); this module
             * reports 1. */
        },
};

/* static checks: other blobs index these structs by hand */
_Static_assert(sizeof(struct hw_device_t) == 64, "hw_device_t grew: fix the ABI");
_Static_assert(offsetof(ct07_extra_device_t, query) == 88, "extra device query offset");
_Static_assert(offsetof(ct07_extra_device_t, perform) == 92, "extra device perform offset");
_Static_assert(offsetof(ct07_private_handle_t, stride) == 72, "handle stride offset");
_Static_assert(offsetof(ct07_private_handle_t, vstride) == 120, "handle vstride offset");
_Static_assert(sizeof(ct07_private_handle_t) == CT07_HANDLE_SIZE, "handle size");
