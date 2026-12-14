/*
 * ui_ext.c - replacement for /system/lib/libui_ext.so.
 *
 * What this library is: a set of debugging helpers for surfaces -
 * GraphicBufferUtil::dump() prints a buffer, drawLine() draws into one,
 * FpsCounter measures frame rate. Its only consumer on this phone is
 * hwcomposer.mt6737t.so, and it imports exactly four symbols from it
 * (see spec/SPEC-ui-ext.md):
 *
 *   _ZN7android17GraphicBufferUtil4dumpERKPK13native_handlePKcS7_
 *   _ZN7android17GraphicBufferUtilC1Ev
 *   _ZN7android9SingletonINS_17GraphicBufferUtilEE5sLockE
 *   _ZN7android9SingletonINS_17GraphicBufferUtilEE9sInstanceE
 *
 * so this is a stub on purpose: the dumps only ever reach a debug log. The
 * mangled names are exported with asm labels rather than by rebuilding the
 * android:: classes, because the classes carry no state that anything reads.
 */
#include <stdio.h>
#include <string.h>

#include <system/window.h>

/* GraphicBufferUtil has no data members that readers touch; one pointer sized
 * object is enough to keep the (this) argument meaningful. */
struct graphic_buffer_util {
    int unused;
};

struct graphic_buffer_util g_util_instance;
extern int g_util_lock __asm__("_ZN7android9SingletonINS_17GraphicBufferUtilEE5sLockE");
extern void *g_util_s_instance
    __asm__("_ZN7android9SingletonINS_17GraphicBufferUtilEE9sInstanceE");
int g_util_lock;
void *g_util_s_instance = &g_util_instance;

void util_ctor(struct graphic_buffer_util *self) __asm__("_ZN7android17GraphicBufferUtilC1Ev");
void util_ctor(struct graphic_buffer_util *self) { (void)self; }
void util_ctor2(struct graphic_buffer_util *self) __asm__("_ZN7android17GraphicBufferUtilC2Ev");
void util_ctor2(struct graphic_buffer_util *self) { (void)self; }
void util_dtor(struct graphic_buffer_util *self) __asm__("_ZN7android17GraphicBufferUtilD1Ev");
void util_dtor(struct graphic_buffer_util *self) { (void)self; }
void util_dtor2(struct graphic_buffer_util *self) __asm__("_ZN7android17GraphicBufferUtilD2Ev");
void util_dtor2(struct graphic_buffer_util *self) { (void)self; }

int util_dump_handle(struct graphic_buffer_util *self, const native_handle_t *const *handle,
                     const char *prefix, const char *suffix)
    __asm__("_ZN7android17GraphicBufferUtil4dumpERKPK13native_handlePKcS7_");
int util_dump_handle(struct graphic_buffer_util *self, const native_handle_t *const *handle,
                     const char *prefix, const char *suffix) {
    (void)self;
    (void)handle;
    (void)prefix;
    (void)suffix;
    return 0;
}

int util_dump_info(struct graphic_buffer_util *self, const void *info, const char *prefix,
                   const char *suffix)
    __asm__("_ZN7android17GraphicBufferUtil4dumpERKNS_10BufferInfoEPKcS5_");
int util_dump_info(struct graphic_buffer_util *self, const void *info, const char *prefix,
                   const char *suffix) {
    (void)self;
    (void)info;
    (void)prefix;
    (void)suffix;
    return 0;
}

int util_get_bpp_format(struct graphic_buffer_util *self, int format)
    __asm__("_ZN7android17GraphicBufferUtil15getBitsPerPixelEi");
int util_get_bpp_format(struct graphic_buffer_util *self, int format) {
    /* Pixel formats of this phone: 32 bit for RGBA/RGBX/BGRA, 16 for RGB565,
     * 12 for 420, 16 for YUYV. */
    (void)self;
    switch (format) {
    case 1:
    case 2:
    case 5:
        return 32;
    case 4:
    case 0x10c:
        return 16;
    case 0x11:
    case 0x23:
    case 0x32315659:
    case 0x32315679:
    case 0x7f000001:
        return 12;
    default:
        return 0;
    }
}

int util_draw_line(struct graphic_buffer_util *self, const native_handle_t *const *handle,
                   unsigned char color, int x0, int y0, int x1)
    __asm__("_ZN7android17GraphicBufferUtil8drawLineERKPK13native_handlehiii");
int util_draw_line(struct graphic_buffer_util *self, const native_handle_t *const *handle,
                   unsigned char color, int x0, int y0, int x1) {
    (void)self;
    (void)handle;
    (void)color;
    (void)x0;
    (void)y0;
    (void)x1;
    return 0;
}
