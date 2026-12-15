/*
 * hwcomposer.mt6737t: a HWC 1.4 composer for the CT07.
 *
 * One internal display, 240x320, on the MTK display controller: the panel is an
 * NV3029G behind SPI, and the kernel captures the OVL output through WDMA and
 * pushes the changed rows over SPI (ref318
 * drivers/misc/mediatek/video/common/mtkfb.c, the ct07_spicap thread).  So from
 * here the display is the ordinary /dev/mtk_disp_mgr session path.  SPEC.md has
 * the structures, the ioctls and the file:line evidence for every claim below.
 *
 * Composition policy, one rule and no mixing:
 *
 *   - if every layer of the frame can go to an OVL input, they all do, in z
 *     order, and the framebuffer target is not sent at all: SurfaceFlinger
 *     renders no client target then and hands a null handle;
 *   - otherwise every layer goes to the GPU (HWC_FRAMEBUFFER), SurfaceFlinger
 *     renders the client target, and only that target goes to the OVL.
 *
 * Mixing the two is what round 1 did: it put the framebuffer target on the
 * topmost input as an opaque full-screen layer, which hides every overlay
 * layer below it - a black or stale screen.
 *
 * A layer can use an OVL input only if the kernel side can be programmed with
 * it as-is: no rotation, no scaling (crop size == frame size; the OVL has no
 * scaler), an integral crop inside the buffer, a rectangle inside the panel, a
 * format the OVL knows, a buffer, and no HWC_SKIP_LAYER.  "Can be programmed"
 * is not "looks fine": the driver clamps dst to src (mtk_disp_mgr.c:892-899)
 * and computes the source address as (x + y*pitch)*Bpp, so a frame larger than
 * its crop, or a crop outside the buffer, silently shows the wrong pixels.
 *
 * No buffers are allocated here.  The only memory this code owns is its device
 * struct, the session and the vsync thread.
 */

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include <hardware/hardware.h>
#include <hardware/hwcomposer.h>

#include "disp_session.h"
#include "gralloc_layout.h"

#define LOG_TAG "hwc-ct07"
#include <log/log.h>

#ifndef FBIOBLANK
#define FBIOBLANK 0x4611
#endif
#define FB_BLANK_UNBLANK 0
#define FB_BLANK_POWERDOWN 4

/* OVL_LAYER_NUM in ref318 dispsys/mt6735/ddp_ovl.h:12; the driver will not
 * take more, but how many it reports (GET_SESSION_INFO / GET_DISPLAY_CAPS) is
 * what this composer uses. */
#define CT07_MAX_SLOTS 4
#define CT07_FB_DEV "/dev/graphics/fb0"
#define CT07_ACQUIRE_TIMEOUT_MS 300

/* sync uapi, ref318/drivers/staging/android/uapi/sync.h:23,72,84 */
struct ct07_sync_merge_data {
    int fd2;
    char name[32];
    int fence;
};
#define CT07_SYNC_IOC_MERGE _IOWR('>', 1, struct ct07_sync_merge_data)
#define CT07_SYNC_IOC_WAIT _IOW('>', 0, int)

/* What one OVL input slot is doing.  The driver keeps one config per layer and
 * only rewrites the layers a SET_INPUT_BUFFER names, so a layer that was used
 * in an earlier frame stays on screen until it is explicitly disabled. */
struct ct07_slot {
    int enabled;  /* the driver still has this input on */
    unsigned int index;
};

struct ct07_display {
    int fd;
    unsigned int session;
    int connected;
    int power_mode;
    int width, height, fps;
    unsigned int max_layer; /* OVL inputs this session may use (1..4) */
    unsigned int physical_w, physical_h;

    struct ct07_slot slot[CT07_MAX_SLOTS];

    pthread_t vsync_thread;
    pthread_mutex_t lock;
    pthread_cond_t vsync_stop; /* signalled when the thread has finished */
    pthread_cond_t vsync_wake; /* "the state changed: look again" */
    int vsync_thread_running;
    int vsync_thread_done;
    int vsync_enabled;
    int stopping;
    unsigned int vsync_count;
};

struct ct07_hwc {
    hwc_composer_device_1_t base; /* must be first */
    struct ct07_display disp;
    hwc_procs_t const *procs;
    int struct_must_live_on; /* the vsync thread could not be joined */
};

/* --------------------------------------------------------------- utilities */

static unsigned int hal_to_disp_format(int format)
{
    switch (format) {
    case HAL_PIXEL_FORMAT_RGBA_8888: return DISP_FORMAT_RGBA8888;
    case HAL_PIXEL_FORMAT_RGBX_8888: return DISP_FORMAT_RGBX8888;
    case HAL_PIXEL_FORMAT_RGB_888: return DISP_FORMAT_RGB888;
    case HAL_PIXEL_FORMAT_RGB_565: return DISP_FORMAT_RGB565;
    case HAL_PIXEL_FORMAT_BGRA_8888: return DISP_FORMAT_BGRA8888;
    default: return DISP_FORMAT_UNKNOWN;
    }
}

static int wait_fence(int fd, int timeout_ms)
{
    int t = timeout_ms;

    if (fd < 0)
        return 0;
    return ioctl(fd, CT07_SYNC_IOC_WAIT, &t);
}

/*
 * The session ioctls carry no acquire fence: disp_buffer_info (disp_session.h)
 * has the ion fd going in and a fence coming out, and nothing in the driver
 * waits on a producer fence before programming the OVL.  So the composer waits
 * for the buffers it is about to scan out, and closes every acquire fence it
 * was given (hwcomposer.h: "The HWC takes ownership of the acquireFenceFd and
 * is responsible for closing it").
 *
 * The wait is bounded: the driver is not told about the timeout and a frame
 * committed with an unsignalled buffer can tear, so the caller reports the
 * frame as not displayed.
 */
static int take_acquire_fences(hwc_display_contents_1_t *list, const int *consume,
                               unsigned int consume_count)
{
    int merged = -1;
    size_t i;
    int ret = 0;
    unsigned int k = 0;

    for (i = 0; i < list->numHwLayers; i++) {
        int fd = list->hwLayers[i].acquireFenceFd;
        int wanted = 0;

        for (k = 0; k < consume_count; k++)
            if (consume[k] == (int)i)
                wanted = 1;
        list->hwLayers[i].acquireFenceFd = -1;
        if (fd < 0)
            continue;
        if (!wanted) {
            /* SurfaceFlinger's own composition reads this one; nothing here
             * does, and it must not be leaked */
            close(fd);
            continue;
        }
        if (merged < 0) {
            merged = fd; /* take it over */
        } else {
            struct ct07_sync_merge_data m;

            memset(&m, 0, sizeof(m));
            m.fd2 = fd;
            snprintf(m.name, sizeof(m.name), "ct07-hwc-acq");
            if (ioctl(merged, CT07_SYNC_IOC_MERGE, &m) == 0) {
                close(merged);
                close(fd);
                merged = m.fence;
            } else {
                /* the merge ioctl does not consume either fence */
                close(fd);
            }
        }
    }
    if (merged >= 0) {
        if (wait_fence(merged, CT07_ACQUIRE_TIMEOUT_MS) != 0) {
            ALOGW("acquire fence not signalled after %d ms", CT07_ACQUIRE_TIMEOUT_MS);
            ret = -ETIME;
        }
        close(merged);
    }
    return ret;
}

/* ------------------------------------------------------------ the session */

static unsigned int query_max_layer(int fd, unsigned int session)
{
    disp_session_info info;
    disp_caps_info caps;
    unsigned int max = CT07_MAX_SLOTS;
    unsigned int n;

    memset(&caps, 0, sizeof(caps));
    if (ioctl(fd, DISP_IOCTL_GET_DISPLAY_CAPS, &caps) == 0 && caps.max_layer_num > 0 &&
        caps.max_layer_num < max)
        max = caps.max_layer_num;

    /* the per-session answer is the one that matters: with the DAL assert layer
     * on screen the driver reports one layer less for this session
     * (primary_display.c:7405-7418) */
    memset(&info, 0, sizeof(info));
    info.session_id = session;
    if (ioctl(fd, DISP_IOCTL_GET_SESSION_INFO, &info) == 0) {
        n = info.maxLayerNum;
        if (n > 0 && n < max)
            max = n;
        if (info.const_layer_num && info.const_layer_num < max)
            max = info.const_layer_num;
    }
    if (max == 0 || max > CT07_MAX_SLOTS)
        max = CT07_MAX_SLOTS;
    return max;
}

static int disp_open_display(struct ct07_display *d)
{
    disp_session_config cfg;
    disp_session_info info;

    memset(d, 0, sizeof(*d));
    d->fd = -1;
    pthread_mutex_init(&d->lock, NULL);
    pthread_cond_init(&d->vsync_stop, NULL);
    pthread_cond_init(&d->vsync_wake, NULL);

    d->fd = open("/dev/" DISP_SESSION_DEVICE, O_RDWR);
    if (d->fd < 0) {
        ALOGE("open /dev/" DISP_SESSION_DEVICE ": %s", strerror(errno));
        return -errno;
    }

    memset(&cfg, 0, sizeof(cfg));
    cfg.type = DISP_SESSION_PRIMARY;
    cfg.device_id = 0;
    cfg.mode = DISP_SESSION_DIRECT_LINK_MODE;
    cfg.session_id = 0;
    cfg.user = SESSION_USER_HWC;
    cfg.present_fence_idx = 0;
    cfg.dc_type = DISP_OUTPUT_UNKNOWN;
    cfg.need_merge = 0;
    cfg.tigger_mode = TRIGGER_NORMAL;
    if (ioctl(d->fd, DISP_IOCTL_CREATE_SESSION, &cfg) != 0) {
        ALOGE("DISP_IOCTL_CREATE_SESSION failed");
        close(d->fd);
        d->fd = -1;
        return -EIO;
    }
    d->session = cfg.session_id;

    memset(&info, 0, sizeof(info));
    info.session_id = d->session;
    if (ioctl(d->fd, DISP_IOCTL_GET_SESSION_INFO, &info) != 0) {
        ALOGE("DISP_IOCTL_GET_SESSION_INFO failed");
        ioctl(d->fd, DISP_IOCTL_DESTROY_SESSION, &cfg);
        close(d->fd);
        d->fd = -1;
        return -EIO;
    }
    d->width = (int)info.displayWidth;
    d->height = (int)info.displayHeight;
    d->fps = (int)info.vsyncFPS;
    d->connected = info.isConnected ? 1 : 0;
    d->physical_w = info.physicalWidth;
    d->physical_h = info.physicalHeight;
    if (!d->width || !d->height) {
        ALOGE("session reports a %dx%d display", d->width, d->height);
        ioctl(d->fd, DISP_IOCTL_DESTROY_SESSION, &cfg);
        close(d->fd);
        d->fd = -1;
        return -EIO;
    }
    d->max_layer = query_max_layer(d->fd, d->session);
    /* vsyncFPS is hundredths of a hertz: print it as one */
    ALOGI("display %dx%d at %d.%02d Hz, %u overlay inputs, session 0x%x", d->width, d->height,
          d->fps / 100, d->fps % 100, d->max_layer, d->session);
    return 0;
}

static void disp_close_display(struct ct07_display *d)
{
    disp_session_config cfg;

    if (d->fd < 0)
        return;
    memset(&cfg, 0, sizeof(cfg));
    cfg.type = DISP_SESSION_PRIMARY;
    cfg.device_id = 0;
    cfg.session_id = d->session;
    cfg.mode = DISP_SESSION_DIRECT_LINK_MODE;
    ioctl(d->fd, DISP_IOCTL_DESTROY_SESSION, &cfg);
    close(d->fd);
    d->fd = -1;
}

/*
 * The blank path the stock HWC uses: /dev/graphics/fb0 + FBIOBLANK
 * (ref318 drivers/misc/mediatek/video/common/mtkfb.c:2024-2040 fb_blank ->
 * mtkfb_blank_suspend/resume -> primary_display_suspend/resume).  The session
 * stays open across it; the driver's path, not the session, is what sleeps.
 */
static void disp_set_power(int on)
{
    int fd = open(CT07_FB_DEV, O_RDWR);
    int mode = on ? FB_BLANK_UNBLANK : FB_BLANK_POWERDOWN;

    if (fd < 0) {
        ALOGW("open " CT07_FB_DEV ": %s", strerror(errno));
        return;
    }
    if (ioctl(fd, FBIOBLANK, mode) != 0)
        ALOGW("FBIOBLANK(%d): %s", mode, strerror(errno));
    close(fd);
}

/* ------------------------------------------------------------- vsync */

/*
 * SurfaceFlinger's vsync timestamp is CLOCK_MONOTONIC nanoseconds.  What the
 * driver hands back is not: primary_display_wait_for_vsync() fills
 * vsync_ts with get_current_time_us() (primary_display.c:1586, "do_gettimeofday"
 * with the seconds masked to 12 bits), i.e. microseconds of a wrapped
 * CLOCK_REALTIME.  So the composer takes the callback's timestamp from its own
 * clock at the moment the wait returns, which is within one wakeup of the
 * interrupt.  Anything else - the driver value, a raw ktime - puts a nonsense
 * time into SurfaceFlinger's scheduler.
 */
/*
 * How long a frame lasts, in nanoseconds.  disp_session_info.vsyncFPS is
 * hundredths of a hertz on this driver: mtkfb hands lcd_fps = 6000 to
 * primary_display_init() (mtkfb.c:2497-2498), primary_display_get_info()
 * reports it unchanged (primary_display.c:7472), and mtkfb itself divides by
 * it as a frame rate (msleep(2 * 100000 / lcd_fps), mtkfb.c:2033).  So 6000 is
 * 60.00 Hz and the period is 1e9 / 60, not 1e9 / 6000.
 *
 * hwcomposer.h and the HWC2 shim both want nanoseconds: hwc2on1adapter passes
 * the HWC1 attribute straight through (HWC2On1Adapter.cpp:1150-1152) and
 * SurfaceFlinger turns it into a refresh rate with 1e9 / period
 * (SurfaceFlinger.cpp:926).  Reporting 166666 ns there would tell
 * SurfaceFlinger the panel runs at 6000 Hz.
 */
static int64_t vsync_period_ns(const struct ct07_display *d)
{
    if (d->fps > 0)
        return 100000000000LL / (int64_t)d->fps;
    return 16666666; /* no answer from the driver: 60 Hz, mtkfb's own default */
}

static int64_t monotonic_ns(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static void *vsync_loop(void *arg)
{
    struct ct07_hwc *h = arg;
    struct ct07_display *d = &h->disp;

    for (;;) {
        disp_session_vsync_config v;
        int enabled;
        int rc;

        /*
         * Sleep until there is something to wait for.  eventControl(0) and
         * setPowerMode(OFF) both happen while the screen is idle, and with the
         * panel off the driver's own wait returns at once without a vsync
         * (primary_display.c:5526-5532), so a timer here would wake the process
         * 200 times a second for as long as SurfaceFlinger leaves vsync off -
         * most of the time the screen is off.  A condition variable costs
         * nothing until vsync_enable() or setPowerMode() says otherwise.
         */
        pthread_mutex_lock(&d->lock);
        while (!d->stopping && (!d->vsync_enabled || d->power_mode == HWC_POWER_MODE_OFF))
            pthread_cond_wait(&d->vsync_wake, &d->lock);
        if (d->stopping) {
            pthread_mutex_unlock(&d->lock);
            break;
        }
        pthread_mutex_unlock(&d->lock);

        memset(&v, 0, sizeof(v));
        v.session_id = d->session;
        rc = ioctl(d->fd, DISP_IOCTL_WAIT_FOR_VSYNC, &v);
        if (rc != 0) {
            usleep(2000);
            continue;
        }
        if (v.vsync_cnt == 0) {
            /* The path went to sleep under us: the wait returned at once and
             * counted nothing (primary_display.c:5526-5532), so there is no
             * vsync to report.  Do not spin on it. */
            usleep(5000);
            continue;
        }
        pthread_mutex_lock(&d->lock);
        d->vsync_count = v.vsync_cnt;
        enabled = d->vsync_enabled;
        pthread_mutex_unlock(&d->lock);

        /*
         * The callback is what makes SurfaceFlinger advance: without it the
         * display never refreshes on its own.  The timestamp is
         * CLOCK_MONOTONIC nanoseconds taken now (see the comment above), and
         * the procs pointer is read once: SurfaceFlinger never unregisters,
         * but a close() that runs concurrently sets vsync_enabled to 0.
         */
        if (enabled && h->procs)
            h->procs->vsync(h->procs, HWC_DISPLAY_PRIMARY, monotonic_ns());
    }
    pthread_mutex_lock(&d->lock);
    d->vsync_thread_done = 1;
    pthread_cond_broadcast(&d->vsync_stop);
    pthread_mutex_unlock(&d->lock);
    return NULL;
}

static void vsync_enable(struct ct07_hwc *h, int enable)
{
    struct ct07_display *d = &h->disp;

    pthread_mutex_lock(&d->lock);
    d->vsync_enabled = enable ? 1 : 0;
    pthread_cond_broadcast(&d->vsync_wake);
    pthread_mutex_unlock(&d->lock);

    if (enable && !d->vsync_thread_running) {
        d->vsync_thread_done = 0;
        d->stopping = 0;
        if (pthread_create(&d->vsync_thread, NULL, vsync_loop, h) != 0) {
            ALOGE("cannot start the vsync thread");
            return;
        }
        d->vsync_thread_running = 1;
    }
}

/* ------------------------------------------------------------ composition */

/* integral and inside the buffer? */
static int crop_ok(const hwc_layer_1_t *l, buffer_handle_t h)
{
    float f[4];
    int bw = gralloc_width(h);
    int bh = gralloc_height(h);
    int i;

    if (l->sourceCropf.left < 0 || l->sourceCropf.top < 0)
        return 0;
    f[0] = l->sourceCropf.left;
    f[1] = l->sourceCropf.top;
    f[2] = l->sourceCropf.right;
    f[3] = l->sourceCropf.bottom;
    for (i = 0; i < 4; i++) {
        float r = floorf(f[i] + 0.5f);

        if (fabsf(r - f[i]) > 0.0001f)
            return 0; /* fractional crop: the OVL has no sub-pixel phase */
    }
    if (f[2] <= f[0] || f[3] <= f[1])
        return 0;
    if (bw > 0 && f[2] > (float)bw)
        return 0;
    if (bh > 0 && f[3] > (float)bh)
        return 0;
    return 1;
}

/*
 * Can this layer go to an OVL input exactly as it is?  Every test here is a
 * property of the driver: it does not scale (ddp_ovl.c has no scaler, and the
 * driver clamps dst to src), it does not rotate, and it reads
 * (x + y*pitch)*Bpp from the start of the buffer.
 */
static int can_use_overlay(const hwc_layer_1_t *l, const struct ct07_display *d)
{
    unsigned int fmt;
    int cw, ch, fw, fh;

    if (!l->handle)
        return 0;
    if (l->compositionType == HWC_BACKGROUND)
        return 0; /* a solid colour has no buffer */
    if (l->flags & HWC_SKIP_LAYER)
        return 0;
    if (l->transform != 0)
        return 0;
    fmt = hal_to_disp_format(gralloc_format(l->handle));
    if (fmt == DISP_FORMAT_UNKNOWN)
        return 0;
    if (gralloc_stride(l->handle) <= 0 || gralloc_ion_fd(l->handle) < 0)
        return 0;
    if (!crop_ok(l, l->handle))
        return 0;

    cw = (int)floorf(l->sourceCropf.right + 0.5f) - (int)floorf(l->sourceCropf.left + 0.5f);
    ch = (int)floorf(l->sourceCropf.bottom + 0.5f) - (int)floorf(l->sourceCropf.top + 0.5f);
    fw = l->displayFrame.right - l->displayFrame.left;
    fh = l->displayFrame.bottom - l->displayFrame.top;
    if (cw <= 0 || ch <= 0 || fw <= 0 || fh <= 0)
        return 0;
    if (cw != fw || ch != fh)
        return 0; /* that is scaling */
    if (l->displayFrame.left < 0 || l->displayFrame.top < 0)
        return 0;
    if (l->displayFrame.right > d->width || l->displayFrame.bottom > d->height)
        return 0; /* clipping is not something the OVL input can do either */
    return 1;
}

/*
 * The alpha programming.  The driver copies alpha_enable/alpha/sur_aen/src/dst
 * through unchanged (mtk_disp_mgr.c:888-893) and ddp_ovl.c turns them into
 * L_CON.AEN, L_CON.APHA and the four 2-bit blend factors in L_CON2
 * (ddp_ovl.c:618-622), so what SurfaceFlinger asks for has to be translated
 * here:
 *
 *   NONE      source covers the destination: ONE / ONE, no alpha at all.
 *   PREMULT   source is premultiplied: dst blends by (1 - src alpha), so
 *             src factor ONE and dst factor SRC_INVERT.
 *   COVERAGE  source is not premultiplied: src factor SRC, dst SRC_INVERT.
 *
 * alpha_enable (AEN) must be on for both blended modes even when planeAlpha is
 * 255, because it is also what makes the per-pixel alpha channel count: with
 * AEN = 0 the layer is painted opaque and a rounded window corner or a
 * semitransparent icon shows up as a rectangle of its own pixels.  surf_aen
 * (L_CON2 bit 15) is the same bit MTK's own code sets next to AEN when a
 * channel alpha is in play (mtk_disp_mgr.c:895-910, the DISP_DISABLE_X_CHANNEL_ALPHA
 * branch: "dst->aen = TRUE; dst->sur_aen = TRUE;" for the 8888 formats), and
 * alpha carries planeAlpha.  For formats without an alpha channel the driver
 * clears both again, so these values are inert there.
 */
static void layer_alpha(const hwc_layer_1_t *l, int is_target, disp_input_config *c)
{
    if (is_target || l->blending == HWC_BLENDING_NONE) {
        c->alpha_enable = 0;
        c->alpha = 0xff;
        c->sur_aen = 0;
        c->src_alpha = DISP_ALPHA_ONE;
        c->dst_alpha = DISP_ALPHA_ONE;
        return;
    }
    c->alpha_enable = 1;
    c->alpha = l->planeAlpha;
    c->sur_aen = 1;
    if (l->blending == HWC_BLENDING_COVERAGE) {
        c->src_alpha = DISP_ALPHA_SRC;
        c->dst_alpha = DISP_ALPHA_SRC_INVERT;
    } else {
        c->src_alpha = DISP_ALPHA_ONE;
        c->dst_alpha = DISP_ALPHA_SRC_INVERT;
    }
}

static void fill_input_config(disp_input_config *c, unsigned int id, const hwc_layer_1_t *l,
                              int is_target)
{
    memset(c, 0, sizeof(*c));
    c->layer_id = id;
    c->layer_enable = 1;
    c->buffer_source = DISP_BUFFER_ION;
    c->src_fmt = (DISP_FORMAT)hal_to_disp_format(gralloc_format(l->handle));
    /* src_pitch is in pixels: the driver multiplies by the format's bytes per
     * pixel itself (mtk_disp_mgr.c:918, "src_pitch * layerpitch"), and puts
     * the result in L0_PITCH.LSP (ddp_ovl.c:622-626) */
    c->src_pitch = (unsigned int)gralloc_stride(l->handle);
    c->src_offset_x = (unsigned int)floorf(l->sourceCropf.left + 0.5f);
    c->src_offset_y = (unsigned int)floorf(l->sourceCropf.top + 0.5f);
    c->src_width = (unsigned int)(l->displayFrame.right - l->displayFrame.left);
    c->src_height = (unsigned int)(l->displayFrame.bottom - l->displayFrame.top);
    c->tgt_offset_x = (unsigned int)l->displayFrame.left;
    c->tgt_offset_y = (unsigned int)l->displayFrame.top;
    c->tgt_width = c->src_width;
    c->tgt_height = c->src_height;
    c->layer_rotation = DISP_ORIENTATION_0;
    c->layer_type = DISP_LAYER_2D;
    c->video_rotation = DISP_ORIENTATION_0;
    c->security = DISP_NORMAL_BUFFER;
    c->yuv_range = DISP_YUV_BT601_FULL;
    layer_alpha(l, is_target, c);
}

static void fill_disable_config(disp_input_config *c, unsigned int id)
{
    memset(c, 0, sizeof(*c));
    c->layer_id = id;
    c->layer_enable = 0;
    c->next_buff_idx = 0;
    c->src_fmt = DISP_FORMAT_UNKNOWN;
    c->buffer_source = DISP_BUFFER_ION;
}

/* ------------------------------------------------------------- HWC methods */

static int ct07_prepare(hwc_composer_device_1_t *dev, size_t numDisplays,
                        hwc_display_contents_1_t **displays)
{
    struct ct07_hwc *h = (struct ct07_hwc *)dev;
    struct ct07_display *d = &h->disp;
    hwc_display_contents_1_t *list;
    size_t i;
    size_t n_overlay = 0, n_layers = 0;
    int all_overlay;

    /* HWC2On1Adapter always passes primary + two nulls once the minor version
     * is 3 or more (prepareAllDisplays, HWC2On1Adapter.cpp:2346-2360), so
     * refusing numDisplays > HWC_NUM_PHYSICAL_DISPLAY_TYPES would refuse every
     * frame SurfaceFlinger sends. */
    if (numDisplays > HWC_NUM_DISPLAY_TYPES || displays == NULL)
        return -EINVAL;

    for (i = 0; i < numDisplays; i++) {
        hwc_display_contents_1_t *other = displays[i];
        size_t j;

        if (!other)
            continue;
        if (i == HWC_DISPLAY_PRIMARY)
            continue;
        /* one display: nothing is composed here, SurfaceFlinger renders it */
        for (j = 0; j < other->numHwLayers; j++)
            if (other->hwLayers[j].compositionType != HWC_FRAMEBUFFER_TARGET)
                other->hwLayers[j].compositionType = HWC_FRAMEBUFFER;
    }

    list = displays[HWC_DISPLAY_PRIMARY];
    if (!list)
        return 0;

    for (i = 0; i < list->numHwLayers; i++) {
        hwc_layer_1_t *l = &list->hwLayers[i];

        if (l->compositionType == HWC_FRAMEBUFFER_TARGET)
            continue;
        n_layers++;
        if (can_use_overlay(l, d))
            n_overlay++;
    }

    all_overlay = (n_layers > 0) && (n_overlay == n_layers) && (n_layers <= d->max_layer);

    for (i = 0; i < list->numHwLayers; i++) {
        hwc_layer_1_t *l = &list->hwLayers[i];

        if (l->compositionType == HWC_FRAMEBUFFER_TARGET) {
            /* The client target is only ours to display when the GPU rendered
             * it; in the all-overlay case SurfaceFlinger sends a null handle
             * and there is nothing to show. */
            l->hints = 0;
            l->releaseFenceFd = -1;
            continue;
        }
        if (all_overlay) {
            l->compositionType = HWC_OVERLAY;
            l->hints = 0;
        } else {
            l->compositionType = HWC_FRAMEBUFFER;
            /* ask for a cleared client target: this layer is going to be
             * rendered into it */
            if (l->blending != HWC_BLENDING_NONE)
                l->hints |= HWC_HINT_CLEAR_FB;
        }
        l->releaseFenceFd = -1;
    }
    return 0;
}

static int ct07_set(hwc_composer_device_1_t *dev, size_t numDisplays,
                    hwc_display_contents_1_t **displays)
{
    struct ct07_hwc *h = (struct ct07_hwc *)dev;
    struct ct07_display *d = &h->disp;
    hwc_display_contents_1_t *list;
    disp_session_input_config in;
    disp_session_config trigger;
    disp_present_fence pf;
    int consume[CT07_MAX_SLOTS + 1];
    int drop[CT07_MAX_SLOTS + 1];
    int dropped = 0;
    unsigned int consume_count = 0;
    unsigned int n = 0;
    unsigned int i;
    /*
     * A present fence index of -1 is the driver's "this frame has no present
     * fence": _ioctl_trigger_session() only calls
     * primary_display_update_present_fence() when the index is not -1
     * (mtk_disp_mgr.c:518-521), and 0 is not a special value there - it is the
     * index of a fence that was never created.  So start from -1 and take the
     * driver's answer only when it really produced one.
     */
    unsigned int present_idx = (unsigned int)-1;
    int present_fd = -1;
    int release_fd[CT07_MAX_SLOTS];
    unsigned int release_hw[CT07_MAX_SLOTS];
    unsigned int release_count = 0;
    int ret = 0;
    int saw_overlay = 0;

    (void)numDisplays;
    if (!displays || !displays[HWC_DISPLAY_PRIMARY])
        return 0;
    list = displays[HWC_DISPLAY_PRIMARY];
    if (d->fd < 0 || !d->connected) {
        for (i = 0; i < list->numHwLayers; i++) {
            if (list->hwLayers[i].acquireFenceFd >= 0) {
                close(list->hwLayers[i].acquireFenceFd);
                list->hwLayers[i].acquireFenceFd = -1;
            }
            list->hwLayers[i].releaseFenceFd = -1;
        }
        list->retireFenceFd = -1;
        return 0;
    }

    for (i = 0; i < list->numHwLayers; i++)
        if (list->hwLayers[i].compositionType == HWC_OVERLAY)
            saw_overlay = 1;

    /*
     * Which layers does this frame hand to the OVL, in which slot?
     *   all-overlay frame: the layers in z order, slot = z index (L0 bottom);
     *   otherwise: nothing but the client target, in slot 0.
     */
    memset(&in, 0, sizeof(in));
    memset(drop, 0, sizeof(drop));
    in.setter = SESSION_USER_HWC;
    in.session_id = d->session;

    /*
     * While the panel is off the driver drops a trigger without configuring
     * anything and without releasing a single fence: primary_display_trigger()
     * sees pgc->state == DISP_SLEPT and jumps to done before the OVL is
     * programmed (primary_display.c:6209-6211), and the ioctl still answers 0.
     * So there is nothing to program and nothing to hand back for this frame:
     * a release fence from a frame that was never scanned out would keep
     * SurfaceFlinger's buffers owned for ever, and the present fence of the
     * frame - which the driver would have created here even though it can never
     * signal it - would do the same for the throttle.  The frame is reported as
     * not displayed instead (release -1 = free the buffer now, retire -1 = the
     * composition is already retired), and the next frame after the unblank
     * composes normally.  Nothing is asked of the driver, so nothing leaks.
     */
    if (d->power_mode == HWC_POWER_MODE_OFF) {
        (void)take_acquire_fences(list, NULL, 0);
        for (i = 0; i < list->numHwLayers; i++)
            list->hwLayers[i].releaseFenceFd = -1;
        list->retireFenceFd = -1;
        return 0;
    }

    memset(&pf, 0, sizeof(pf));
    pf.session_id = d->session;
    pf.present_fence_fd = (unsigned)-1;
    if (ioctl(d->fd, DISP_IOCTL_GET_PRESENT_FENCE, &pf) == 0 &&
        pf.present_fence_fd != (unsigned)-1) {
        present_fd = (int)pf.present_fence_fd;
        present_idx = pf.present_fence_index;
    } else {
        ALOGW("no present fence for this frame; the trigger carries -1");
    }

    if (saw_overlay) {
        for (i = 0; i < list->numHwLayers && n < d->max_layer; i++) {
            hwc_layer_1_t *l = &list->hwLayers[i];

            if (l->compositionType != HWC_OVERLAY)
                continue;
            consume[consume_count++] = (int)i;
            fill_input_config(&in.config[n], n, l, 0);
            n++;
        }
    } else {
        /* only the target, if SurfaceFlinger rendered one */
        for (i = 0; i < list->numHwLayers; i++) {
            hwc_layer_1_t *l = &list->hwLayers[i];

            if (l->compositionType != HWC_FRAMEBUFFER_TARGET)
                continue;
            if (!l->handle)
                break;
            consume[consume_count++] = (int)i;
            fill_input_config(&in.config[n], 0, l, 1);
            n++;
            break;
        }
    }

    if (take_acquire_fences(list, consume, consume_count) != 0) {
        ALOGW("frame %u: a buffer is not ready, not displaying it", d->vsync_count);
        if (present_fd >= 0)
            close(present_fd);
        list->retireFenceFd = -1;
        return -ENODATA;
    }

    if (n == 0) {
        /* nothing to display: still disable the inputs an earlier frame left
         * enabled, or the OVL keeps scanning them out for ever */
        for (i = 0; i < d->max_layer; i++) {
            if (!d->slot[i].enabled)
                continue;
            fill_disable_config(&in.config[n], i);
            n++;
        }
        if (n == 0) {
            if (present_fd >= 0)
                close(present_fd);
            list->retireFenceFd = -1;
            return 0;
        }
        in.config_layer_num = n;
        if (ioctl(d->fd, DISP_IOCTL_SET_INPUT_BUFFER, &in) != 0) {
            if (present_fd >= 0)
                close(present_fd);
            list->retireFenceFd = -1;
            return -EIO;
        }
        for (i = 0; i < d->max_layer; i++)
            d->slot[i].enabled = 0;
        if (present_fd >= 0)
            close(present_fd); /* nothing was triggered */
        list->retireFenceFd = -1;
        return 0;
    }

    /* PREPARE_INPUT_BUFFER per input: that is where the driver's per-layer
     * fence index and the release fence come from (mtk_disp_mgr.c:675-691,
     * mtkfb_fence.c:1057-1120).  Nothing is handed to SurfaceFlinger until the
     * frame has actually been triggered. */
    for (i = 0; i < n; i++) {
        disp_buffer_info buf;

        memset(&buf, 0, sizeof(buf));
        buf.session_id = d->session;
        buf.layer_id = in.config[i].layer_id;
        buf.layer_en = 1;
        buf.ion_fd = gralloc_ion_fd(list->hwLayers[consume[i]].handle);
        buf.cache_sync = 0;
        buf.index = 0;
        buf.fence_fd = -1;
        if (ioctl(d->fd, DISP_IOCTL_PREPARE_INPUT_BUFFER, &buf) != 0) {
            ALOGE("PREPARE_INPUT_BUFFER(layer %u) failed", in.config[i].layer_id);
            ret = -EIO;
            break;
        }
        in.config[i].next_buff_idx = buf.index;
        if (buf.index == 0) {
            /*
             * The kernel could not map the buffer: _ioctl_prepare_buffer()
             * answers 0 with index 0 and fence -1 when disp_sync_prepare_buf()
             * returns NULL (mtk_disp_mgr.c:697-716), and set_primary_buffer()
             * then clears layer_enable for that layer because there is no mva
             * for index 0 (mtk_disp_mgr.c:1394-1401).  Programming it anyway
             * would make this frame look composed while the layer is simply
             * off the screen, so it is left out and the frame is reported as
             * not displayed below.
             */
            ALOGW("layer %u: the kernel has no mapping for the buffer, not programming it",
                  in.config[i].layer_id);
            drop[i] = 1;
            dropped = 1;
            continue;
        }
        if (buf.fence_fd >= 0 && release_count < CT07_MAX_SLOTS) {
            release_fd[release_count] = buf.fence_fd;
            release_hw[release_count] = (unsigned int)consume[i];
            release_count++;
        }
    }

    if (ret == 0 && dropped) {
        unsigned int k = 0;

        for (i = 0; i < n; i++) {
            if (drop[i])
                continue;
            if (k != i) {
                in.config[k] = in.config[i];
                consume[k] = consume[i];
            }
            k++;
        }
        n = k;
        if (n == 0) {
            /* every input was declined: nothing to program and nothing to
             * hand over */
            for (i = 0; i < release_count; i++)
                close(release_fd[i]);
            if (present_fd >= 0)
                close(present_fd);
            for (i = 0; i < list->numHwLayers; i++)
                list->hwLayers[i].releaseFenceFd = -1;
            list->retireFenceFd = -1;
            return -ENODATA;
        }
    }

    if (ret == 0) {
        /* an input that an earlier frame used and this one does not must be
         * switched off, or the OVL keeps scanning its last buffer */
        for (i = 0; i < d->max_layer && n < d->max_layer; i++) {
            unsigned int k;
            int used = 0;

            for (k = 0; k < n; k++)
                if (in.config[k].layer_id == i)
                    used = 1;
            if (used || !d->slot[i].enabled)
                continue;
            fill_disable_config(&in.config[n], i);
            n++;
        }
        in.config_layer_num = n;
        if (ioctl(d->fd, DISP_IOCTL_SET_INPUT_BUFFER, &in) != 0) {
            ALOGE("DISP_IOCTL_SET_INPUT_BUFFER failed");
            ret = -EIO;
        }
    }

    if (ret == 0) {
        memset(&trigger, 0, sizeof(trigger));
        trigger.type = DISP_SESSION_PRIMARY;
        trigger.device_id = 0;
        trigger.mode = DISP_SESSION_DIRECT_LINK_MODE;
        trigger.session_id = d->session;
        trigger.user = SESSION_USER_HWC;
        trigger.present_fence_idx = present_idx;
        trigger.dc_type = DISP_OUTPUT_UNKNOWN;
        trigger.need_merge = 0;
        trigger.tigger_mode = TRIGGER_NORMAL;
        if (ioctl(d->fd, DISP_IOCTL_TRIGGER_SESSION, &trigger) != 0) {
            ALOGE("DISP_IOCTL_TRIGGER_SESSION failed");
            ret = -EIO;
        }
    }

    if (ret != 0) {
        /*
         * The frame was not committed.  A fence from a PREPARE whose buffer is
         * never configured would never be signalled - its index never reaches
         * the OVL - so none of them goes out: close them, tell SurfaceFlinger
         * "free immediately" and leave the slots as they were.
         */
        for (i = 0; i < release_count; i++)
            close(release_fd[i]);
        if (present_fd >= 0)
            close(present_fd);
        list->retireFenceFd = -1;
        for (i = 0; i < list->numHwLayers; i++)
            list->hwLayers[i].releaseFenceFd = -1;
        return ret;
    }

    for (i = 0; i < list->numHwLayers; i++)
        list->hwLayers[i].releaseFenceFd = -1;
    for (i = 0; i < release_count; i++)
        list->hwLayers[release_hw[i]].releaseFenceFd = release_fd[i];

    /* the present fence is signalled when the frame reaches the panel: that is
     * what a retire fence means */
    list->retireFenceFd = present_fd;

    for (i = 0; i < d->max_layer; i++) {
        unsigned int k;
        int used = 0;

        for (k = 0; k < n; k++)
            if (in.config[k].layer_id == i)
                used = in.config[k].layer_enable;
        d->slot[i].enabled = used;
        d->slot[i].index = 0;
    }
    return 0;
}

static int ct07_event_control(hwc_composer_device_1_t *dev, int disp, int event, int enabled)
{
    struct ct07_hwc *h = (struct ct07_hwc *)dev;

    if (disp != HWC_DISPLAY_PRIMARY)
        return -EINVAL;
    if (event != HWC_EVENT_VSYNC)
        return -EINVAL;
    if (enabled != 0 && enabled != 1)
        return -EINVAL;
    vsync_enable(h, enabled);
    return 0;
}

static int ct07_set_power_mode(hwc_composer_device_1_t *dev, int disp, int mode)
{
    struct ct07_hwc *h = (struct ct07_hwc *)dev;
    struct ct07_display *d = &h->disp;

    if (disp != HWC_DISPLAY_PRIMARY)
        return -EINVAL;
    switch (mode) {
    case HWC_POWER_MODE_OFF:
        disp_set_power(0);
        break;
    case HWC_POWER_MODE_NORMAL:
    case HWC_POWER_MODE_DOZE:
    case HWC_POWER_MODE_DOZE_SUSPEND:
        disp_set_power(1);
        break;
    default:
        return -EINVAL;
    }
    pthread_mutex_lock(&d->lock);
    d->power_mode = mode;
    pthread_cond_broadcast(&d->vsync_wake);
    pthread_mutex_unlock(&d->lock);
    return 0;
}

static int ct07_query(hwc_composer_device_1_t *dev, int what, int *value)
{
    struct ct07_display *d = &((struct ct07_hwc *)dev)->disp;

    if (!value)
        return -EINVAL;
    switch (what) {
    case HWC_DISPLAY_TYPES_SUPPORTED:
        *value = HWC_DISPLAY_PRIMARY_BIT;
        break;
    case HWC_BACKGROUND_LAYER_SUPPORTED:
        /* this composer has no way to fill a rectangle with a colour: a solid
         * colour layer is rendered by the GPU */
        *value = 0;
        break;
    case HWC_VSYNC_PERIOD:
        *value = (int)vsync_period_ns(d);
        break;
    default:
        /* the per-display values are only available through
         * getDisplayAttributes (hwcomposer_defs.h:243-257: the query enum and
         * the attribute enum overlap, so asking for HWC_DISPLAY_WIDTH here is
         * HWC_DISPLAY_TYPES_SUPPORTED) */
        return -EINVAL;
    }
    return 0;
}

static void ct07_register_procs(hwc_composer_device_1_t *dev, hwc_procs_t const *procs)
{
    ((struct ct07_hwc *)dev)->procs = procs;
    /* No hotplug callback: hwc2on1adapter rejects one for the primary display
     * ("Received hotplug for non-external display", HWC2On1Adapter.cpp:2582)
     * and there is no external display on this phone. */
}

static void ct07_dump(hwc_composer_device_1_t *dev, char *buff, int buff_len)
{
    struct ct07_hwc *h = (struct ct07_hwc *)dev;
    struct ct07_display *d = &h->disp;
    int i, o;

    if (!buff || buff_len <= 0)
        return;
    o = snprintf(buff, (size_t)buff_len,
                 "CT07 hwcomposer: display %dx%d %d.%02d Hz, %u overlay inputs\n"
                 "  session 0x%x fd %d, power %d, vsync %s, count %u\n",
                 d->width, d->height, d->fps / 100, d->fps % 100, d->max_layer, d->session,
                 d->fd, d->power_mode,
                 d->vsync_enabled ? "on" : "off", d->vsync_count);
    for (i = 0; i < CT07_MAX_SLOTS && o > 0 && o < buff_len; i++)
        o += snprintf(buff + o, (size_t)(buff_len - o), "  slot %d: %s index %u\n", i,
                      d->slot[i].enabled ? "on" : "off", d->slot[i].index);
}

/*
 * DPI in thousandths of an inch, which is the unit the attribute takes
 * (hwcomposer_defs.h:272-280: "pixels per thousand inches ... scaling DPI by
 * 1000 allows it to be stored in an int").  hwc2on1adapter passes it through
 * unchanged (HWC2On1Adapter.cpp:1160-1163) and SurfaceFlinger divides by 1000
 * (HWC2.h:108-113).  On this phone the driver reports physicalWidth and
 * physicalHeight as 0, because lcm_get_params() memsets LCM_PARAMS and never
 * sets them (nv3029g_tianyifu_c5030_boe_spi_qvga_gai.c:131-136,
 * primary_display.c:7468-7469, 7949-7974), so the honest answer here is 0 -
 * the header's own "set these attributes to zero" when the DPI is unavailable.
 * Inventing a panel size would put a wrong density in front of SurfaceFlinger.
 */
static int32_t dpi_thousandths(int pixels, unsigned int physical_mm)
{
    if (physical_mm == 0)
        return 0;
    return (int32_t)(((int64_t)pixels * 25400) / (int64_t)physical_mm);
}

static int ct07_get_display_configs(hwc_composer_device_1_t *dev, int disp, uint32_t *configs,
                                    size_t *numConfigs)
{
    (void)dev;
    if (disp != HWC_DISPLAY_PRIMARY)
        return -EINVAL;
    if (!numConfigs)
        return -EINVAL;
    if (*numConfigs > 0 && configs)
        configs[0] = 0;
    *numConfigs = 1;
    return 0;
}

static int ct07_get_display_attributes(hwc_composer_device_1_t *dev, int disp, uint32_t config,
                                       const uint32_t *attributes, int32_t *values)
{
    struct ct07_display *d = &((struct ct07_hwc *)dev)->disp;
    int i;

    if (disp != HWC_DISPLAY_PRIMARY || config != 0 || !attributes || !values)
        return -EINVAL;
    for (i = 0; attributes[i] != HWC_DISPLAY_NO_ATTRIBUTE; i++) {
        switch (attributes[i]) {
        case HWC_DISPLAY_VSYNC_PERIOD:
            values[i] = (int32_t)vsync_period_ns(d);
            break;
        case HWC_DISPLAY_WIDTH:
            values[i] = d->width;
            break;
        case HWC_DISPLAY_HEIGHT:
            values[i] = d->height;
            break;
        case HWC_DISPLAY_DPI_X:
            values[i] = dpi_thousandths(d->width, d->physical_w);
            break;
        case HWC_DISPLAY_DPI_Y:
            values[i] = dpi_thousandths(d->height, d->physical_h);
            break;
        case HWC_DISPLAY_COLOR_TRANSFORM:
            values[i] = 0;
            break;
        default:
            values[i] = 0;
            break;
        }
    }
    return 0;
}

static int ct07_get_active_config(hwc_composer_device_1_t *dev, int disp)
{
    (void)dev;
    return disp == HWC_DISPLAY_PRIMARY ? 0 : -EINVAL;
}

static int ct07_set_active_config(hwc_composer_device_1_t *dev, int disp, int index)
{
    (void)dev;
    if (disp != HWC_DISPLAY_PRIMARY)
        return -EINVAL;
    return index == 0 ? 0 : -EINVAL;
}

/* ---------------------------------------------------------------- module */

static int ct07_close(hw_device_t *device)
{
    struct ct07_hwc *h = (struct ct07_hwc *)device;
    struct ct07_display *d;
    struct timespec deadline;
    int joined = 0;

    if (!h)
        return 0;
    d = &h->disp;

    if (d->vsync_thread_running) {
        pthread_mutex_lock(&d->lock);
        d->stopping = 1;
        d->vsync_enabled = 0;
        pthread_cond_broadcast(&d->vsync_wake);
        pthread_cond_broadcast(&d->vsync_stop);
        pthread_mutex_unlock(&d->lock);

        /*
         * Let the thread come out of the driver's wait on its own, before
         * anything it is using goes away.  Closing d->fd while another thread
         * sits in an ioctl on it releases a descriptor number that the blocked
         * call still refers to, and the number is free for the next open() in
         * this process - the ioctl would then run against whatever file got
         * it.  The driver's wait returns within a frame while the panel is
         * awake, so one second is sixty frames of slack; if it still has not
         * come back (a panel that never produces a vsync), the fd, the session
         * and the struct are all left alone: one leaked descriptor at shutdown
         * is better than an ioctl on a recycled number.
         */
        clock_gettime(CLOCK_REALTIME, &deadline);
        deadline.tv_nsec += 1000 * 1000000L;
        if (deadline.tv_nsec >= 1000000000L) {
            deadline.tv_nsec -= 1000000000L;
            deadline.tv_sec++;
        }
        pthread_mutex_lock(&d->lock);
        while (!d->vsync_thread_done) {
            if (pthread_cond_timedwait(&d->vsync_stop, &d->lock, &deadline) != 0)
                break;
        }
        joined = d->vsync_thread_done;
        pthread_mutex_unlock(&d->lock);
        if (!joined) {
            ALOGE("the vsync thread is still in the driver's wait; leaving the "
                  "device and its descriptor open");
            h->struct_must_live_on = 1;
            d->vsync_thread_running = 0;
            return 0;
        }
        pthread_join(d->vsync_thread, NULL);
        d->vsync_thread_running = 0;
    }
    disp_close_display(d);
    pthread_mutex_destroy(&d->lock);
    pthread_cond_destroy(&d->vsync_stop);
    pthread_cond_destroy(&d->vsync_wake);
    if (!h->struct_must_live_on)
        free(h);
    return 0;
}

static int ct07_open(const struct hw_module_t *module, const char *id, struct hw_device_t **device)
{
    struct ct07_hwc *h;
    int err;

    if (!module || !device)
        return -EINVAL;
    if (id && strcmp(id, HWC_HARDWARE_COMPOSER) != 0)
        return -EINVAL;

    h = calloc(1, sizeof(*h));
    if (!h)
        return -ENOMEM;

    err = disp_open_display(&h->disp);
    if (err != 0) {
        free(h);
        return err;
    }

    h->disp.power_mode = HWC_POWER_MODE_NORMAL;
    h->base.common.tag = HARDWARE_DEVICE_TAG;
    h->base.common.version = HWC_DEVICE_API_VERSION_1_4;
    h->base.common.module = (struct hw_module_t *)module;
    h->base.common.close = ct07_close;

    h->base.prepare = ct07_prepare;
    h->base.set = ct07_set;
    h->base.eventControl = ct07_event_control;
    /*
     * blank() and setPowerMode() are the same slot of a union
     * (hwcomposer.h: "union { int (*blank)(...); int (*setPowerMode)(...); }"),
     * so only one function can go there: assigning both leaves the second one
     * in place and makes setPowerMode() mean blank(), whose argument is
     * "nonzero = off".  The two conventions disagree for every mode except 0,
     * and the device reports 1.4, where the caller uses setPowerMode()
     * (hwc2on1adapter: setPowerMode from minor 4 on).  So the slot holds the
     * power-mode entry point, and blank() - which a 1.4 client never calls -
     * is the same function.
     */
    h->base.setPowerMode = ct07_set_power_mode;
    h->base.query = ct07_query;
    h->base.registerProcs = ct07_register_procs;
    h->base.dump = ct07_dump;
    h->base.getDisplayConfigs = ct07_get_display_configs;
    h->base.getDisplayAttributes = ct07_get_display_attributes;
    h->base.getActiveConfig = ct07_get_active_config;
    h->base.setActiveConfig = ct07_set_active_config;
    h->base.setCursorPositionAsync = NULL;

    *device = &h->base.common;
    return 0;
}

static struct hw_module_methods_t ct07_module_methods = {
    .open = ct07_open,
};

hwc_module_t HAL_MODULE_INFO_SYM = {
    .common =
        {
            .tag = HARDWARE_MODULE_TAG,
            .module_api_version = HWC_MODULE_API_VERSION_0_1,
            .hal_api_version = HARDWARE_MAKE_API_VERSION(1, 0),
            .id = HWC_HARDWARE_MODULE_ID,
            .name = "CT07 hardware composer",
            .author = "re-hwc",
            .methods = &ct07_module_methods,
            .dso = NULL,
            .reserved = {0},
        },
};
