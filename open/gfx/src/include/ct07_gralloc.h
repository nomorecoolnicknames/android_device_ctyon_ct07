/*
 * ct07_gralloc.h - the buffer ABI of this phone, as far as it can be derived
 * from the stock blobs. Every constant and offset here is justified in
 * spec/SPEC-handle.md and spec/SPEC-gralloc-extra.md; the numbers come from
 * running the stock gralloc.mt6737t.so under the harness in harness/ and
 * from reading its readers (Mali, hwcomposer, OMX, camera).
 *
 * Not a stable Android interface: this is the private contract of one phone.
 */
#ifndef CT07_GRALLOC_H
#define CT07_GRALLOC_H

#include <hardware/gralloc.h>
#include <hardware/hardware.h>
#include <stdint.h>
#include <system/window.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- formats ------------------------------------------------------------
 * AOSP values plus the MTK ones from
 * vendor/mediatek/libgralloc_extra/include/graphics_mtk_defs.h of the
 * Android 11 tree. */
#define CT07_FMT_RGBA_8888 0x1
#define CT07_FMT_RGBX_8888 0x2
#define CT07_FMT_RGB_565 0x4
#define CT07_FMT_BGRA_8888 0x5
#define CT07_FMT_YV12 0x32315659
#define CT07_FMT_YUV420_888 0x23
#define CT07_FMT_NV21 0x11
#define CT07_FMT_YUYV 0x10c
/* HAL_PIXEL_FORMAT_YCBCR_422_I (20) and MTK's I420_DI (0x10d) take the same
 * geometry block as YUYV in the stock blob (.text:0x2eb0 for 20, 0x10c and
 * 0x10d alike). 20 is what the format rewrite below produces for a
 * camera-only IMPLEMENTATION_DEFINED buffer. */
#define CT07_FMT_YCbCr_422_I 0x14
#define CT07_FMT_I420_DI 0x10d
/* HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED: the allocator picks the real
 * format from the usage (.text:0x2b12-0x2b7a). */
#define CT07_FMT_IMPLEMENTATION_DEFINED 0x22
#define CT07_FMT_NV12_BLK 0x7f000001
#define CT07_FMT_YUV_PRIVATE 0x32315679
/* Third YUV format the stock lock_ycbcr knows (gralloc.mt6737t.so .text:0x2582
 * compares with 0x32315659 + 0x10); not one of the formats the allocator
 * accepts, and no reader in the tree asks for it. Name unknown, the behaviour
 * is the one at 0x258a. */
#define CT07_FMT_YUV_PRIVATE_BLK 0x32315669

/* MTK usage bits (vendor/mediatek/libgralloc_extra/include/gralloc_mtk_defs.h,
 * not part of AOSP's gralloc.h). */
#define CT07_USAGE_SECURE 0x01000000u
#define CT07_USAGE_CAMERA_ORIENTATION 0x02000000u
#define CT07_USAGE_CAMERA 0x04000000u
#define CT07_USAGE_NULL_BUFFER 0x80000000u

#define CT07_HANDLE_MAGIC 0x3141592
#define CT07_HANDLE_VERSION 12 /* sizeof(native_handle_t) */
#define CT07_HANDLE_NUM_INTS 34
#define CT07_HANDLE_NUM_FDS 1

/* ---- private handle ----------------------------------------------------
 * 152 bytes, dumped field by field from the stock blob over 2323 accepted
 * allocations. All members are 32 bit; the layout below is the byte layout.
 * Offsets in comments are what the blob writes and its readers read. */
typedef struct ct07_private_handle {
    /* native_handle_t header, offsets 0/4/8 */
    int version;      /* 0  : 12, sizeof(native_handle_t) */
    int num_fds;      /* 4  : 1 */
    int num_ints;     /* 8  : 34 */
    int fd;           /* 12 : dma-buf fd (ION_IOC_SHARE) */
    int ion_handle;   /* 16 : ion_user_handle_t, GRALLOC_EXTRA_GET_ION_HANDLE */
    int magic;        /* 20 : 0x03141592 */
    int format;       /* 24 : requested format, GRALLOC_EXTRA_GET_FORMAT */
    int reserved_28;  /* 28 : always 0 in every tested allocation */
    int format_copy;  /* 32 : same value as format, reader unknown */
    int reserved_36;  /* 36 : always 0 */
    int byte_stride;  /* 40 : bytes per line, GRALLOC_EXTRA_GET_BYTE_2ND_STRIDE */
    int heap_flags;   /* 44 : 4 = multimedia heap, 0x24 = fb heap */
    int usage;        /* 48 : requested usage, GRALLOC_EXTRA_GET_USAGE */
    int size;         /* 52 : ion allocation length, 2nd copy at 124 */
    int width;        /* 56 : requested width, GRALLOC_EXTRA_GET_WIDTH */
    int height;       /* 60 : requested height, GRALLOC_EXTRA_GET_HEIGHT */
    int width_align;  /* 64 : equal to width in every tested allocation */
    int height_align; /* 68 : equal to height in every tested allocation */
    int stride;       /* 72 : pixels per line, GRALLOC_EXTRA_GET_STRIDE */
    int reserved_76;  /* 76 : always 0 */
    int base;         /* 80 : user address of the mmap, 0 when PROTECTED */
    int reserved_84;  /* 84 : always 0 */
    int map_flags;    /* 88 : 0x40000000 when mapped, 0 when not mapped */
    int lock_usage;   /* 92 : usage & 0xf0 of the last lock/lock_ycbcr */
    int pid;          /* 96 : getpid() of the allocating process */
    int flag_100;     /* 100: 1, or 2/3/4 when usage carries 0x20000000/
                       * 0x10000000/both (.text:0x347c) */
    int reserved_104; /* 104: always 0 */
    int reserved_108; /* 108..115: always 0 */
    int offset;       /* 112: added to the mmap result to get base, 0 here */
    int reserved_116;
    int vstride;      /* 120: vertical stride, GRALLOC_EXTRA_GET_VERTICAL_STRIDE */
    int size_2;       /* 124: the geometry size, GRALLOC_EXTRA_GET_ALLOC_SIZE.
                       * Same as `size` except for a NULL_BUFFER, where size is
                       * the 0x400 the allocation was made with and this one is
                       * what the format computed (.text:0x343c, 0x34b6) */
    int secure_handle;/* 128: GRALLOC_EXTRA_GET_SECURE_HANDLE, 0 unless secure */
    int reserved_132; /* 132..139: always 0 */
    int reserved_136;
    int reserved_140;
    /* 144, 148: the second strides of a camera-orientation buffer. The stock
     * blob writes align16(w) and align32(h) there for a 422-family buffer with
     * GRALLOC_USAGE_CAMERA_ORIENTATION and 0 otherwise (.text:0x3436-0x343a
     * zeroes them on the normal path, 0x34ba/0x34be store the two values on the
     * orientation path); GRALLOC_EXTRA_GET_BYTE_2ND_STRIDE and
     * _VERTICAL_2ND_STRIDE read them (0x4adc, 0x4ae2). */
    int vertical_2nd_stride; /* 144: align16(w) of an orientation buffer */
    int byte_2nd_stride;     /* 148: align32(h) of an orientation buffer */
} ct07_private_handle_t;

#define CT07_HANDLE_SIZE 152

/* ---- gralloc_extra device ----------------------------------------------
 * The stock gralloc module publishes this as open(module, "extra").
 * libgralloc_extra.so reads query at offset 88 and perform at 92 (see
 * spec/SPEC-gralloc-extra.md, ge.dis offsets 0x18ec/0x190a and the
 * deprecated accessors at 0x15d2 = offset 64 and 0x16e0 = offset 68). */
typedef struct ct07_extra_device {
    struct hw_device_t common; /* 0..63: hw_device_t, close at 60 */
    int (*getIonFd)(void *dev, buffer_handle_t h, int *idx, int *num);   /* 64 */
    int (*getBufInfo)(void *dev, buffer_handle_t h, void *info);         /* 68 */
    int (*getSecureBuffer)(void *dev, buffer_handle_t h, int *type, int *hb); /* 72 */
    int (*setBufParameter)(void *dev, buffer_handle_t h, int mask, int value); /* 76 */
    int (*getMVA)(void *dev, buffer_handle_t h, int32_t *mva);           /* 80 */
    int (*setBufInfo)(void *dev, buffer_handle_t h, const char *str);     /* 84 */
    int (*query)(void *dev, buffer_handle_t h, int attribute, void *out); /* 88 */
    int (*perform)(void *dev, buffer_handle_t h, int attribute, void *in);/* 92 */
    void *reserved[2];                                                    /* 96..103 */
} ct07_extra_device_t;

/* GRALLOC_EXTRA_ATTRIBUTE_QUERY / _PERFORM, from the MTK header. The numbers
 * are confirmed against the stock dispatcher at 0x4958. */
enum {
    CT07_GE_GET_ION_FD = 1,
    CT07_GE_GET_FB_MVA,
    CT07_GE_GET_SECURE_HANDLE,
    CT07_GE_GET_ION_CLIENT,
    CT07_GE_GET_ION_HANDLE,
    CT07_GE_GET_WIDTH = 10,
    CT07_GE_GET_HEIGHT,
    CT07_GE_GET_STRIDE,
    CT07_GE_GET_VERTICAL_STRIDE,
    CT07_GE_GET_ALLOC_SIZE,
    CT07_GE_GET_FORMAT,
    CT07_GE_GET_USAGE,
    CT07_GE_GET_VERTICAL_2ND_STRIDE,
    CT07_GE_GET_BYTE_2ND_STRIDE,
    CT07_GE_GET_SF_INFO = 100,
    CT07_GE_GET_ION_DEBUG,
    CT07_GE_GET_SECURE_HANDLE_HWC,
    CT07_GE_GET_ROTATE_INFO,
    CT07_GE_GET_GPU_COMPRESSION_INFO,
    CT07_GE_GET_ORIENTATION,
};

enum {
    CT07_GE_SET_SF_INFO = 100,
    CT07_GE_SET_ION_DEBUG,
    CT07_GE_ALLOC_SECURE_BUFFER_HWC,
    CT07_GE_FREE_SECURE_BUFFER_HWC,
    CT07_GE_SET_ORIENTATION,
    CT07_GE_SET_HDR_INFO,
};

/* Results, from the MTK header (the same order the stock returns). */
enum {
    CT07_GE_OK = 0,
    CT07_GE_UNKNOWN,
    CT07_GE_NOT_SUPPORTED,
    CT07_GE_NO_IMPLEMENTATION,
    CT07_GE_NOT_INIT,
    CT07_GE_INVALID_PARAMS,
    CT07_GE_INVALID_OPERATION,
    CT07_GE_ERROR,
};

/* gralloc_extra_sf_info_t: 64 bytes, memcpy'd straight into
 * ion_mm_sf_buf_info_param.info[16] (see spec/SPEC-gralloc-extra.md). */
typedef struct ct07_crop {
    int32_t x, y, w, h;
} ct07_crop_t;

typedef struct ct07_sf_info {
    uint32_t magic;
    ct07_crop_t src_crop;
    ct07_crop_t dst_crop;
    int32_t status;
    int32_t pool_id;
    uint32_t sequence;
    uint32_t secure_handle_hwc;
    uint32_t timestamp;
    int32_t status2;
    int32_t videobuffer_status;
} ct07_sf_info_t;

/* The first word of the sf_info structure perform(100) accepts: the blob
 * compares in[0] with this literal (gralloc.mt6737t.so .text:0x4c98, compared
 * at 0x4be0) and answers -5 for anything else before it looks at the buffer.
 * Who writes it when a caller builds the structure is unknown; see AUDIT.md. */
#define CT07_GE_SF_INFO_MAGIC 0xfee1900du

typedef struct ct07_buffer_info {
    int width;
    int height;
    int stride;
    int format;
    int vertical_stride;
    int usage;
    int status;
} ct07_buffer_info_t;

/* The C entry points both libgralloc_extra.so and its users call. */
int gralloc_extra_query(buffer_handle_t handle, int attribute, void *out);
int gralloc_extra_perform(buffer_handle_t handle, int attribute, void *in);
int gralloc_extra_getIonFd(buffer_handle_t handle, int *idx, int *num);
int gralloc_extra_getBufInfo(buffer_handle_t handle, ct07_buffer_info_t *info);
int gralloc_extra_getSecureBuffer(buffer_handle_t handle, int *type, int *hbuffer);
int gralloc_extra_setBufParameter(buffer_handle_t handle, int mask, int value);
int gralloc_extra_getMVA(buffer_handle_t handle, int32_t *mva);
int gralloc_extra_setBufInfo(buffer_handle_t handle, const char *str);
int gralloc_extra_sf_init(buffer_handle_t handle, ct07_sf_info_t *sf_info);
int gralloc_extra_sf_set_status(ct07_sf_info_t *sf_info, int32_t mask, int32_t value);
int gralloc_extra_sf_set_status2(ct07_sf_info_t *sf_info, int32_t mask, int32_t value);

#ifdef __cplusplus
}
#endif

#endif /* CT07_GRALLOC_H */
