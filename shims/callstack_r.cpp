// CallStack::toString for the stock audio blobs (libaudiocomponentengine.so);
// the rest of the CallStack stubs are in gfx.c. Returns an empty string.
#include <new>
#include <utils/String8.h>

// ARM EABI: the String8 result is returned through r0, `this` is in r1.
extern "C" void ct07_CallStack_toString(android::String8* out, const void* self,
                                        const char* prefix)
    __asm__("_ZNK7android9CallStack8toStringEPKc");
extern "C" void ct07_CallStack_toString(android::String8* out, const void*, const char*) {
  new (out) android::String8();
}
