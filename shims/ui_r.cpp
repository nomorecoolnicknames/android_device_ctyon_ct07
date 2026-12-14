// libshim_ct07_ui: libui and libgui entry points of Android 6.0 whose
// signature changed by Android 11.
#include <gui/SurfaceComposerClient.h>
#include <ui/GraphicBuffer.h>
#include <ui/GraphicBufferMapper.h>
#include <ui/Rect.h>

using android::GraphicBuffer;
using android::GraphicBufferMapper;
using android::IBinder;
using android::Rect;
using android::sp;
using android::status_t;
using android::SurfaceComposerClient;

// The blobs allocate a GraphicBuffer with the M size, operator new(136), and
// let the libui constructor fill it. jemalloc serves 136 bytes from its
// 160-byte class, so the larger Android 11 object still fits.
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
