// libshim_ct07_thread: Android 11 libutils aborts in Thread::run() when the name
// is null; the stock libcam.client.so (PreviewClient::init) passes null.
#include <dlfcn.h>
#include <stddef.h>
#include <stdint.h>

typedef int32_t (*thread_run_t)(void* self, const char* name, int32_t prio, size_t stack);

extern "C" int32_t ct07_thread_run(void* self, const char* name, int32_t prio, size_t stack)
    __asm__("_ZN7android6Thread3runEPKcij");
extern "C" int32_t ct07_thread_run(void* self, const char* name, int32_t prio, size_t stack) {
  static thread_run_t real;
  if (!real) {
    void* utils = dlopen("libutils.so", RTLD_NOW | RTLD_NOLOAD);
    real = reinterpret_cast<thread_run_t>(dlsym(utils, "_ZN7android6Thread3runEPKcij"));
  }
  return real(self, name ? name : "mtkcam", prio, stack);
}
