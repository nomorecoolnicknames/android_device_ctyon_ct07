/*
 * libshim_ct07_gfx: what gralloc.mt6737t.so, libGLES_mali.so and
 * libcam_utils.so import and Android 11 dropped. gralloc and Mali are loaded
 * into every app, so this library depends on nothing but libc.
 *
 * android::CallStack moved to libutilscallstack, which nothing in these load
 * groups links. The blobs use it only to log a backtrace on their own errors:
 * the stubs print nothing. All members the blobs import are defined here, so
 * real and stub members never meet on one object.
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define U __attribute__((unused))

/* CallStack is a single Vector<String8>: 20 bytes on 32-bit. */
#define CALLSTACK_SIZE 20

void *ct07_CallStack_ctor(void *self) __asm__("_ZN7android9CallStackC1Ev");
void *ct07_CallStack_ctor(void *self)
{
    return memset(self, 0, CALLSTACK_SIZE);
}

void *ct07_CallStack_ctor_tag(void *self, const char *tag, int32_t depth)
    __asm__("_ZN7android9CallStackC1EPKci");
void *ct07_CallStack_ctor_tag(void *self, const char *tag U, int32_t depth U)
{
    return memset(self, 0, CALLSTACK_SIZE);
}

void *ct07_CallStack_dtor(void *self) __asm__("_ZN7android9CallStackD1Ev");
void *ct07_CallStack_dtor(void *self)
{
    return self;
}

void ct07_CallStack_update(void *self, int32_t depth, int tid)
    __asm__("_ZN7android9CallStack6updateEii");
void ct07_CallStack_update(void *self U, int32_t depth U, int tid U)
{
}

void ct07_CallStack_log(const void *self, const char *tag, int prio,
                        const char *prefix)
    __asm__("_ZNK7android9CallStack3logEPKc19android_LogPriorityS2_");
void ct07_CallStack_log(const void *self U, const char *tag U, int prio U,
                        const char *prefix U)
{
}

/* libcutils until Android 10; size is in bytes. */
void android_memset16(uint16_t *dst, uint16_t value, size_t size)
{
    for (size >>= 1; size; size--)
        *dst++ = value;
}
