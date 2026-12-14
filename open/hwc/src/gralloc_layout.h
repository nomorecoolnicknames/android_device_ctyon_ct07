/*
 * Where the fields of a gralloc buffer_handle_t are, for the one MTK gralloc
 * this device has.
 *
 * A handle is a native_handle_t: { int version; int numFds; int numInts;
 * int data[]; }, so data[0] sits at byte 12 and the layout behind it belongs
 * to the allocator.
 *
 * These offsets are not inferred.  Stream re-gfx ran the stock
 * gralloc.mt6737t.so against an emulated /dev/ion over 3338 allocations,
 * varied one input at a time and then confirmed every field against the reader
 * that consumes it inside the blob (peer/re-gfx/spec/SPEC-handle.md).  Round 1
 * of this stream guessed fd=28, format=40, stride=52 from the
 * "private_handle_t family"; all three are wrong: 28 is a reserved word, 40 is
 * the byte stride and 52 is the allocation size.  Reading those gives a
 * composer fd 0, a format of 960 and a pitch of 120 - a black or garbled
 * screen, which no test could see because the harness built its handles from
 * the same wrong guess.
 *
 * The test harness checks all of this again on every buffer it allocates
 * (tests/harness/harness.c, verify_handle()).
 *
 * What is still not measured on this device: the secure-buffer path
 * (offset 128), which needs the TEE and was never exercised here.
 */

#ifndef CT07_GRALLOC_LAYOUT_H
#define CT07_GRALLOC_LAYOUT_H

#include <stdint.h>
#include <string.h>

#include <cutils/native_handle.h>

#define CT07_PH_OFF_FD 12           /* dma-buf fd from ION_IOC_SHARE */
#define CT07_PH_OFF_ION_HANDLE 16   /* ion_user_handle_t */
#define CT07_PH_OFF_MAGIC 20        /* 0x03141592 */
#define CT07_PH_OFF_FORMAT 24       /* HAL pixel format */
#define CT07_PH_OFF_BYTE_STRIDE 40  /* bytes per line: stride * bpp */
#define CT07_PH_OFF_HEAP_FLAGS 44
#define CT07_PH_OFF_USAGE 48
#define CT07_PH_OFF_SIZE 52         /* ion allocation length */
#define CT07_PH_OFF_WIDTH 56
#define CT07_PH_OFF_HEIGHT 60
#define CT07_PH_OFF_STRIDE 72       /* pixels per line */
#define CT07_PH_OFF_VSTRIDE 120
#define CT07_PH_OFF_SECURE_HANDLE 128

static inline int32_t ct07_ph_int(const buffer_handle_t h, int off)
{
    int32_t v;

    if (!h)
        return -1;
    memcpy(&v, (const char *)h + off, sizeof(v));
    return v;
}

static inline int gralloc_format(buffer_handle_t h)
{
    return (int)ct07_ph_int(h, CT07_PH_OFF_FORMAT);
}

/* pixels per line: what disp_input_config.src_pitch wants (the driver
 * multiplies by the format's byte size itself) */
static inline int gralloc_stride(buffer_handle_t h)
{
    return (int)ct07_ph_int(h, CT07_PH_OFF_STRIDE);
}

static inline int gralloc_width(buffer_handle_t h)
{
    return (int)ct07_ph_int(h, CT07_PH_OFF_WIDTH);
}

static inline int gralloc_height(buffer_handle_t h)
{
    return (int)ct07_ph_int(h, CT07_PH_OFF_HEIGHT);
}

/* the descriptor the driver imports to get the buffer's MVA; without it
 * PREPARE_INPUT_BUFFER ends up with mva == 0 and the driver disables the layer
 * (mtk_disp_mgr.c:1387-1393) */
static inline int gralloc_ion_fd(buffer_handle_t h)
{
    return (int)ct07_ph_int(h, CT07_PH_OFF_FD);
}

#endif /* CT07_GRALLOC_LAYOUT_H */
