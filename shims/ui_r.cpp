// libshim_ct07_ui: libui, libgui and libutils entry points of Android 6.0 whose
// signature changed or was removed by Android 13.
#define LOG_TAG "libshim_ct07_ui"

#include <stdint.h>
#include <string.h>

#include <gui/SurfaceComposerClient.h>
#include <log/log.h>
#include <ui/GraphicBuffer.h>
#include <ui/GraphicBufferMapper.h>
#include <ui/Rect.h>
#include <utils/String8.h>

using android::BAD_VALUE;
using android::GraphicBuffer;
using android::GraphicBufferMapper;
using android::IBinder;
using android::OK;
using android::Rect;
using android::sp;
using android::status_t;
using android::String8;
using android::SurfaceComposerClient;

// The blobs allocate a GraphicBuffer with the M size, operator new(136), and
// let the libui constructor fill it. jemalloc serves 136 bytes from its
// 160-byte class, so the larger Android 13 object still fits.
static_assert(sizeof(GraphicBuffer) <= 160, "GraphicBuffer outgrew the blobs' allocation");

status_t legacy_GraphicBuffer_lock(GraphicBuffer* self, uint32_t usage, void** vaddr)
    __asm__("_ZN7android13GraphicBuffer4lockEjPPv");
status_t legacy_GraphicBuffer_lock(GraphicBuffer* self, uint32_t usage, void** vaddr) {
  return self->lock(usage, vaddr);
}

status_t legacy_Mapper_lock(GraphicBufferMapper* self, buffer_handle_t handle, uint32_t usage,
                            const Rect& bounds, void** vaddr)
    __asm__("_ZN7android19GraphicBufferMapper4lockEPK13native_handlejRKNS_4RectEPPv");
status_t legacy_Mapper_lock(GraphicBufferMapper* self, buffer_handle_t handle, uint32_t usage,
                            const Rect& bounds, void** vaddr) {
  return self->lock(handle, usage, bounds, vaddr);
}

// getBuiltInDisplay(int32_t id): id 0 is the panel, the only display here.
sp<IBinder> legacy_getBuiltInDisplay(int32_t id)
    __asm__("_ZN7android21SurfaceComposerClient17getBuiltInDisplayEi");
sp<IBinder> legacy_getBuiltInDisplay(int32_t id) {
  return id == 0 ? SurfaceComposerClient::getInternalDisplayToken() : nullptr;
}

// String8::setPathName(const char*): removed in Android 13, imported by
// libui_ext.so (loaded by hwcomposer.mt6737t.so).
void legacy_String8_setPathName(String8* self, const char* path)
    __asm__("_ZN7android7String811setPathNameEPKc");
void legacy_String8_setPathName(String8* self, const char* path) {
  self->setTo(path ? path : "");
}

// SurfaceComposerClient::getDisplayInfo(const sp<IBinder>&, DisplayInfo*):
// removed in Android 13, imported by libgui_ext.so. Matches Android 6.0
// ui/DisplayInfo.h layout (48 bytes on ARM32; libgui_ext.so allocates 48 bytes
// on stack and reads w at +0 and h at +4).
struct LegacyDisplayInfo {
  uint32_t w;
  uint32_t h;
  float xdpi;
  float ydpi;
  float fps;
  float density;
  uint8_t orientation;
  bool secure;
  int64_t appVsyncOffset;
  int64_t presentationDeadline;
};
static_assert(sizeof(LegacyDisplayInfo) == 48, "Android 6.0 DisplayInfo must be 48 bytes");

status_t legacy_getDisplayInfo(const sp<IBinder>& display, LegacyDisplayInfo* info)
    __asm__("_ZN7android21SurfaceComposerClient14getDisplayInfoERKNS_2spINS_7IBinderEEEPNS_11DisplayInfoE");
status_t legacy_getDisplayInfo(const sp<IBinder>& /*display*/, LegacyDisplayInfo* info) {
  if (info == nullptr) {
    return BAD_VALUE;
  }
  memset(info, 0, sizeof(*info));
  info->w = 240;
  info->h = 320;
  info->xdpi = 160.0f;
  info->ydpi = 160.0f;
  info->fps = 60.0f;
  info->density = 1.0f;
  info->orientation = 0;
  info->secure = false;
  return OK;
}

// Surface::Surface(const sp<IGraphicBufferProducer>&, bool): replaced by a
// 3-arg constructor in Android 13. Do NOT forward to the Android 13 ctor:
// libmmsdkservice.feature.so allocates 1776 B for Surface, which overflows
// with the larger Android 13 Surface object.
void legacy_Surface_ctor(void* /*self*/, const void* /*bufferProducer*/, bool /*controlledByApp*/)
    __asm__("_ZN7android7SurfaceC1ERKNS_2spINS_22IGraphicBufferProducerEEEb");
void legacy_Surface_ctor(void* /*self*/, const void* /*bufferProducer*/, bool /*controlledByApp*/) {
  LOG_ALWAYS_FATAL("legacy Surface(IGraphicBufferProducer, bool) called; "
                   "caller allocation (1776 B) overflows Android 13 Surface");
}
