/*
 * gpu_aux.c - replacement for /system/lib/libgpu_aux.so.
 *
 * libgpu_aux is the "GPU auxiliary buffer" path: it keeps a second gralloc
 * buffer (the "aux" buffer) next to a video frame and, when the display cannot
 * scan the frame's own format, converts it with the GPU (DpBlitStream).
 *
 * Only libGLES_mali.so imports it, and only these eight entry points (PLT slots
 * 0x217d24..0x217d84, call sites listed below). Every one of the blob's eight
 * is a thin wrapper over the GuiExtAux* functions in the same library; the
 * blob's own layout of the context it hands out is 0x18 bytes
 * (GpuAuxCreateContext, 0x2419: operator new(0x18), [0] = buffer queue,
 * [4] = index, [8] = source buffer, [0xc] = aux buffer, [0x10]/[0x14] = the
 * crop size set by GpuAuxSetBufferCropSize at 0x2549).
 *
 * What Mali does with the answers (libGLES_mali.so, all ARM, all to the PLT):
 *
 *   GpuAuxIsSupportFormat(buffer)       0x4bdd00, 0x451ee0
 *       result != 0 and mtk_platform_format_support() == 0 is the only way in
 *       to the aux path; otherwise Mali falls through to its own conversion.
 *   GpuAuxCreateContext(fmt, 3)         0x4bdf34  result stored at
 *       [state+0x3a0] and compared with NULL (0x4bdf3c): NULL means "log
 *       prepare fail, abandon the frame".
 *   GpuAuxPrepareBuffer(ctx, buf, w, h) 0x4bdde8  result ignored.
 *   GpuAuxGetCurrentIdx(ctx)            0x4bddf0  compared with -1 (cmn r6,#1
 *       at 0x4bde00); -1 means "no aux buffer", which is handled.
 *   GpuAuxGetCurrentAuxBuffer(ctx)      0x4bddfc  NULL means the same; a
 *       non-NULL answer is fed to the EGL image creation at 0x4bde9c, so it
 *       must be a real ANativeWindowBuffer or the frame dies.
 *   GpuAuxSetBufferCropSize(ctx, w, h)  0x4bdeb0  result ignored.
 *   GpuAuxDoConversionIfNeed(ctx)       0x4bdebc  result ignored.
 *   GpuAuxDestoryContext(ctx)           0x4c65c0  result ignored, called only
 *       when the context is non-NULL.
 *
 * The decision kept from round 1, now with the evidence for it: the stock
 * GpuAuxIsSupportFormat() answers 1 for exactly the formats GuiExtAuxIsSupport-
 * Format (0x270c) whitelists - i.e. fmt 0x14, 0x23, 0x10f, 0x32315669/79,
 * 0x32315689, 0x7f000001/2/4/5, and 0 for everything else including YV12
 * 0x32315659, RGBA_8888, RGB565, IMPLEMENTATION_DEFINED - so answering 0
 * everywhere is identical to the blob for every format this phone's display
 * and camera paths produce. The five private MTK formats are the difference,
 * and they are exactly the ones for which the blob would go on to prepare an
 * aux buffer and convert it with DpBlitStream. We cannot convert (that is a
 * closed GPU blit path), and Mali's handling of a context that has no aux
 * buffer is the "prepare fail" branch at 0x4bdf90, which records a Mali error
 * on the frame (0x4ae528) and abandons it. Saying "not supported" instead
 * keeps Mali on its normal path, which is the code path the blob itself uses
 * for every other format. So: 0, always.
 *
 * The stub therefore always behaves like a context that has not prepared an
 * aux buffer yet: GetCurrentIdx -1, both buffer getters NULL - which is what
 * the blob's own fresh context answers (idx = -1 from 0x2434).
 */
#include <stdlib.h>
#include <string.h>

/*
 * There is no logging here on purpose. The blob logs on every entry through
 * __android_log_print, but no answer below is derived from a log line, and the
 * one place where the blob's *return value* is the log call's return is
 * GpuAuxSetBufferCropSize, documented at that function.
 */

/* the blob's context, byte for byte (0x18 bytes) */
struct gpu_aux_context {
    void *queue;        /* [0x00] GuiExtAuxBufferQueue */
    int idx;            /* [0x04] -1 until an aux buffer has been acquired */
    void *src;          /* [0x08] */
    void *aux;          /* [0x0c] */
    int crop_w;         /* [0x10] */
    int crop_h;         /* [0x14] */
};

/*
 * GpuAuxIsSupportFormat(buffer) - 0x2413 is a four-byte tail call to
 * GuiExtAuxIsSupportFormat (via the ARM veneer at 0x5824 -> PLT 0x1e84), which
 * reads the format at buffer+0x2c and answers 1 for that whitelist and 0 for
 * everything else, 0 for a NULL buffer (0x270c: cbz r0 -> bx lr with r0 = 0).
 * See the header comment for why this answers 0 for every format.
 */
int GpuAuxIsSupportFormat(void *buffer)
{
    (void)buffer;
    return 0;
}

/*
 * GpuAuxCreateContext(format, flags) - 0x2419: new(0x18), create the aux
 * buffer queue, idx = -1, src = aux = 0, then return the context. We do not
 * create the queue (no conversion is offered), but the index and the null
 * pointers are the blob's own "nothing prepared yet" state, and Mali tests
 * them before using the context: with idx == -1 it takes the branch at
 * 0x4bde00 that reports "prepare fail" instead of dereferencing the queue.
 */
void *GpuAuxCreateContext(unsigned int format, unsigned int flags)
{
    struct gpu_aux_context *c;

    (void)format;
    (void)flags;
    c = calloc(1, sizeof(*c));
    if (!c)
        return NULL;
    c->queue = NULL;
    c->idx = -1;
    c->src = NULL;
    c->aux = NULL;
    return c;
}

/* GpuAuxDestoryContext(ctx) - 0x24fd: destroy the queue, free, return 0. */
int GpuAuxDestoryContext(void *ctx)
{
    if (ctx)
        free(ctx);
    return 0;
}

/*
 * GpuAuxPrepareBuffer(ctx, buffer, w, h) - 0x246d. The blob returns 0 on every
 * path: it returns 0 straight away when ctx->src == buffer (0x2478), and
 * otherwise falls through to 0x24d0 which is `movs r0, #0`. Its real work is
 * release/kick/acquire/request on the aux queue, which needs the DpBlitStream
 * conversion we do not implement; it returns that 0 without touching the aux
 * buffer. Mali ignores the value (0x4bdde8, next instruction is a load).
 */
int GpuAuxPrepareBuffer(void *ctx, void *buffer, int w, int h)
{
    struct gpu_aux_context *c = ctx;

    (void)buffer;
    (void)w;
    (void)h;
    if (!c)
        return 0;
    return 0;
}

/*
 * GpuAuxSetBufferCropSize(ctx, w, h) - 0x2549. Stores the size at
 * ctx->[0x10]/ctx->[0x14] (after clamping: both 0 if either is <= 0) and then
 * *returns the value __android_log_print returned*: the tail of the blob's
 * function is `blx __android_log_print; add sp, #0xc; ldr pc, [sp], #4`, so r0
 * is whatever the log call left there (-19 under the test harness, i.e. a log
 * backend error, not a decision). libGLES_mali.so discards it (0x4bdeb0, the
 * next instruction loads another register), so this returns 0.
 */
int GpuAuxSetBufferCropSize(void *ctx, int w, int h)
{
    struct gpu_aux_context *c = ctx;

    if (!c)
        return 0;
    if (w > 0 && h > 0) {
        c->crop_w = w;
        c->crop_h = h;
    } else {
        c->crop_w = 0;
        c->crop_h = 0;
    }
    /* The blob has no return value of its own here: after storing the size it
     * does `blx __android_log_print; add sp, #0xc; ldr pc, [sp], #4`, so the
     * caller sees whatever the log call returned (a length, or a negative
     * error from the log backend - -19 under the test harness). That is not an
     * answer, it is log output, so 0 ("fine") is returned instead. The only
     * caller, libGLES_mali.so 0x4bdeb0, does not read r0. */
    return 0;
}

/*
 * GpuAuxDoConversionIfNeed(ctx) - 0x24e3 tail-calls GuiExtAuxDoConversionIfNeed
 * with ctx->queue, ctx->[0xc], ctx->[8], ctx->[0x10] and ctx->[0x14]. With no
 * aux buffer that call dereferences what ctx->[8] points at (NULL in a fresh
 * context) and faults, which is why the blob is never reached here without a
 * successful PrepareBuffer. Mali ignores the answer (0x4bdebc), so 0 is
 * returned: "nothing converted".
 */
int GpuAuxDoConversionIfNeed(void *ctx)
{
    (void)ctx;
    return 0;
}

/* GpuAuxGetCurrentIdx(ctx) - 0x24d7: `ldr r0, [r0, #4]; bx lr`. */
int GpuAuxGetCurrentIdx(void *ctx)
{
    struct gpu_aux_context *c = ctx;

    return c ? c->idx : 0;
}

/* GpuAuxGetCurrentAuxBuffer(ctx) - 0x24db: `ldr r0, [r0, #0xc]; bx lr`. */
void *GpuAuxGetCurrentAuxBuffer(void *ctx)
{
    struct gpu_aux_context *c = ctx;

    return c ? c->aux : NULL;
}

/* GpuAuxGetCurrentSourceBuffer(ctx) - 0x24df: `ldr r0, [r0, #8]; bx lr`.
 * Not imported by libGLES_mali.so; kept because the blob exports it. */
void *GpuAuxGetCurrentSourceBuffer(void *ctx)
{
    struct gpu_aux_context *c = ctx;

    return c ? c->src : NULL;
}
