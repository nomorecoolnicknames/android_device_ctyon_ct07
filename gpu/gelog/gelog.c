/* ct07 debug: log what a client (the stock Mali EGL) tells MTK gralloc_extra. LD_PRELOAD only. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdint.h>
#include <android/log.h>

#define L(...) __android_log_print(ANDROID_LOG_INFO, "gelog", __VA_ARGS__)
typedef const void *handle_t;

static void *next(const char *n) { return dlsym(RTLD_NEXT, n); }

static void dump(const char *tag, const void *p, int words) {
    const int32_t *w = p;
    if (!p) return;
    for (int i = 0; i < words; i += 8)
        L("%s +%02d: %08x %08x %08x %08x %08x %08x %08x %08x", tag, i * 4,
          w[i], w[i+1], w[i+2], w[i+3], w[i+4], w[i+5], w[i+6], w[i+7]);
}

int gralloc_extra_query(handle_t h, int attr, void *out) {
    static int (*f)(handle_t, int, void *);
    if (!f) f = next("gralloc_extra_query");
    int r = f ? f(h, attr, out) : -2;
    L("query h=%p attr=%d -> %d out0=%08x", h, attr, r, out ? *(int32_t *)out : 0);
    if (r == 0 && attr == 100) dump("query-sf", out, 16);
    return r;
}

int gralloc_extra_perform(handle_t h, int attr, void *in) {
    static int (*f)(handle_t, int, void *);
    if (!f) f = next("gralloc_extra_perform");
    L("perform h=%p attr=%d in0=%08x", h, attr, in ? *(int32_t *)in : 0);
    dump("perform-in", in, 16);
    return f ? f(h, attr, in) : -2;
}

int gralloc_extra_sf_set_status(void *sf, int32_t mask, int32_t value) {
    static int (*f)(void *, int32_t, int32_t);
    if (!f) f = next("gralloc_extra_sf_set_status");
    L("sf_set_status mask=%08x value=%08x", mask, value);
    return f ? f(sf, mask, value) : -22;
}

int gralloc_extra_sf_set_status2(void *sf, int32_t mask, int32_t value) {
    static int (*f)(void *, int32_t, int32_t);
    if (!f) f = next("gralloc_extra_sf_set_status2");
    L("sf_set_status2 mask=%08x value=%08x", mask, value);
    return f ? f(sf, mask, value) : -22;
}
