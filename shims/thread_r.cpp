// libshim_ct07_thread: Android 11 libutils aborts in Thread::run() when the name
// is null; the stock libcam.client.so (PreviewClient::init) passes null. Its
// Thread::run import is renamed to Thread::rux (patches/blobs/camclient_rux.py).
#include <utils/Thread.h>

extern "C" android::status_t ct07_thread_rux(android::Thread* self, const char* name,
                                             int32_t prio, size_t stack)
    __asm__("_ZN7android6Thread3ruxEPKcij");
extern "C" android::status_t ct07_thread_rux(android::Thread* self, const char* name,
                                             int32_t prio, size_t stack) {
  // Qualified, so not a virtual call: the vtable of the blob class points to rux.
  return self->android::Thread::run(name ? name : "mtkcam", prio, stack);
}
