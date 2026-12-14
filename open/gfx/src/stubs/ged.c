/*
 * ged.c - replacement for /system/lib/libged.so.
 *
 * GED is the MediaTek GPU power/DVFS glue: userspace reports work (frames,
 * fences, timestamps) to the ged_srv daemon or to /proc/ged and gets back
 * frequency hints. On this phone the consumers are:
 *
 *   hwcomposer.mt6737t.so : ged_log_connect, ged_log_disconnect, ged_log_tpt_print
 *   libgas.so             : ged_create, ged_destroy, ged_query_info
 *   libGLES_mali.so       : ged_swd_create, ged_swd_destroy, ged_swd_push_fence
 *   bin/ged_srv           : the eight above plus ged_dvfs_probe,
 *                           ged_dvfs_set_vsync_offset
 *
 * (from the import lists, see spec/SPEC-helpers.md). Everything else in the
 * stock library is the DVFS policy engine: it computes target frequencies
 * from frame timing and writes them through /proc/ged.
 *
 * What this file does and does not do
 * -----------------------------------
 * The stock library is a client of the MTK "ged" driver: ged_bridge_open()
 * opens /proc/ged and every call is one ioctl with a 24-byte
 * GED_BRIDGE_PACKAGE (libged 0x25d4, 0x2674; the kernel side is
 * ref318/drivers/misc/mediatek/gpu/ged/src/ged_main.c). The queries and the
 * log-buffer calls are reproduced here with the same ioctl numbers, the same
 * argument structures and the same return codes as the blob, because callers
 * branch on them: libgas.so branches on ged_query_info's return value at
 * 0x629a, and libged's own log writer returns 7 when it is handed a NULL
 * handle (libged 0x2744).
 *
 * What is *not* reproduced is the DVFS policy engine - ged_dvfs_policy(),
 * ged_notify_sw_vsync(), ged_boost_gpu_freq() and friends. Nothing in the
 * phone tree imports them except bin/ged_srv, and keeping the vendor's
 * thermal/power tuning out of a rewrite is deliberate: with no policy in
 * userspace the kernel's own devfreq governor stays in charge. Those entry
 * points stay no-ops returning 0, which is also what the blob returns when its
 * /proc/ged ioctl fails.
 *
 * The fence side (ged_swd_*) is bookkeeping only. The blob also starts a
 * worker thread that dups each pushed fence and waits on it before telling the
 * driver the work finished (ged_swd_push_fence, libged 0x3748); this file
 * keeps the handles and the return codes so that libGLES_mali.so can pass them
 * around, but does not run a waiter, so no GPU-timing information is produced.
 * libGLES_mali.so discards all three return values (0x263fdc, 0x263a54,
 * 0x2646d8, 0x263f14 all ignore r0), so this cannot break rendering.
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>

/* ---- the ged bridge ABI ----------------------------------------------
 * ref318/drivers/misc/mediatek/gpu/ged/include/ged_bridge.h:
 *   GED_IOWR(n) = _IOWR('g', n, GED_BRIDGE_PACKAGE) = 0xc01867nn
 */
#define GED_IO_LOG_BUF_GET   0xc0186700u
#define GED_IO_LOG_BUF_WRITE 0xc0186701u
#define GED_IO_LOG_BUF_RESET 0xc0186702u
#define GED_IO_QUERY_INFO    0xc0186705u
#define GED_IO_DVFS_PROBE    0xc0186707u

#define GED_ERROR_INVALID_PARAMS 7
#define GED_ERROR_FAIL           1
#define GED_PARAM_BUF_SIZE       0x140   /* GED_BRIDGE_IN_LOGBUF_SIZE */
#define GED_LOG_BUF_NAME_LEN     0x40

struct ged_bridge_pkg {
    unsigned int func;
    int size;
    void *in;
    int in_size;
    void *out;
    int out_size;
};

/* libged's private context: 0x48 bytes, [0] = /proc/ged fd, [4..0x44) = the
 * cmdline of the process that created it, [0x44] = the null-driver flag.
 * (ged_create, libged 0x2044; ged_check_null_driver_enable, 0x21ec.) */
struct ged_ctx {
    int fd;
    char name[GED_LOG_BUF_NAME_LEN];
    int null_driver;
};

/* ged_swd context: what libGLES_mali.so passes back to us. */
struct ged_swd {
    int count;                  /* arg0 of ged_swd_create (Mali passes 0x20) */
    int pushed;
    int used;
};

#define GED_MAX_SWD 64

static struct ged_swd g_swd[GED_MAX_SWD];
static pthread_mutex_t g_swd_lock = PTHREAD_MUTEX_INITIALIZER;

/* ---- bridge ---------------------------------------------------------- */
int ged_bridge_open(void)
{
    int fd = open("/proc/ged", O_RDONLY);

    if (fd < 0) {
        /* same message as the blob (libged 0x5c10) */
        return -1;
    }
    /* the blob sets FD_CLOEXEC and closes the fd again if that fails */
    if (fcntl(fd, F_SETFD, 1 /* FD_CLOEXEC */) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

int ged_bridge_close(int fd)
{
    if (fd < 0)
        return fd;
    return close(fd);
}

/*
 * ged_bridge_call - one GED_BRIDGE_PACKAGE ioctl.
 *
 * libged 0x2674 builds {func, 0x18, pvParamIn, i32InBufferSize, pvParamOut,
 * i32OutBufferSize} and issues ioctl(fd, func, &pkg). It returns 0 when the
 * ioctl succeeded and 1 otherwise (both failure paths, fd < 0 included, end up
 * at 0x270c with r0 = 1), which is what every caller below tests.
 */
int ged_bridge_call(int fd, unsigned int func, void *in, int in_size,
                    void *out, int out_size)
{
    struct ged_bridge_pkg pkg;
    int rc;

    if (fd < 0)
        return GED_ERROR_FAIL;
    pkg.func = func;
    pkg.size = sizeof(pkg);
    pkg.in = in;
    pkg.in_size = in_size;
    pkg.out = out;
    pkg.out_size = out_size;
    rc = ioctl(fd, func, &pkg);
    if (rc != 0)
        return GED_ERROR_FAIL;
    return 0;
}

/* ---- lifecycle ------------------------------------------------------- */
void *ged_create(void)
{
    struct ged_ctx *c;
    char path[GED_LOG_BUF_NAME_LEN];
    int fd, cmdline;

    c = calloc(1, sizeof(*c));
    if (!c)
        return NULL;
    fd = ged_bridge_open();
    if (fd < 0) {                       /* libged 0x2100: free + NULL */
        free(c);
        return NULL;
    }
    c->fd = fd;
    c->null_driver = 0;
    /* The blob overwrites its own buffer with "/proc/<pid>/cmdline" and then
     * reads that file into the same 64 bytes (libged 0x2094..0x20dc); the
     * string is the tag this process shows up under in dumpsys. */
    snprintf(path, sizeof(path), "/proc/%d/cmdline", (int)getpid());
    cmdline = open(path, O_RDONLY);
    if (cmdline >= 0) {
        (void)read(cmdline, c->name, sizeof(c->name));
        close(cmdline);
    }
    c->name[sizeof(c->name) - 1] = '\0';
    return c;
}

/*
 * ged_destroy and ged_log_disconnect are the same function in the blob (both
 * symbols have value 0x2160): close the fd, free the block. A NULL argument
 * returns 0; a context whose fd is already negative is only freed.
 */
int ged_destroy(void *p)
{
    struct ged_ctx *c = p;

    if (!c)
        return 0;
    if (c->fd >= 0)
        ged_bridge_close(c->fd);
    free(c);
    return 0;
}

int ged_log_disconnect(void *p)
{
    return ged_destroy(p);
}

/* ---- queries --------------------------------------------------------- */
/*
 * ged_query_info(ged, info, size, out) - libged 0x247c.
 *   info > 0x11, ged == NULL or out == NULL -> GED_ERROR_INVALID_PARAMS (7)
 *   the ioctl fails                        -> 1
 *   otherwise 0, and *out is written when size == 4.
 * libgas.so branches on the return value (0x6296: cbz r0 -> success path) and
 * then reads the 4-byte answer, so a stub that always answered -1 made it
 * report failure for every frame. The value itself comes from the driver and
 * is passed through here; nothing in this file invents it.
 */
int ged_query_info(void *ged, int info, int size, unsigned int *out)
{
    struct ged_ctx *c = ged;
    int in = info;
    int val = 0;

    if (!c || info > 0x11 || !out)
        return GED_ERROR_INVALID_PARAMS;
    if (ged_bridge_call(c->fd, GED_IO_QUERY_INFO, &in, sizeof(in),
                        &val, sizeof(val)) != 0)
        return GED_ERROR_FAIL;
    if (size == 4)
        *out = (unsigned int)val;
    return 0;
}

/* ---- log buffers ----------------------------------------------------- */
/*
 * ged_log_connect(name) - libged 0x27c4. Opens /proc/ged, asks the driver for
 * the log buffer called `name` (GED_BRIDGE_IN_LOGBUFGET is a 64-byte name;
 * the blob snprintf's the name through "%s", see 0x5d48) and returns a small
 * handle {fd, hLogBuf}, or 0 if any step failed.
 */
void *ged_log_connect(void *name)
{
    struct { int fd; int handle; } *h;
    char buf[GED_LOG_BUF_NAME_LEN];
    struct { int err; int handle; } out;
    int fd;

    fd = ged_bridge_open();
    if (fd < 0)
        return NULL;
    snprintf(buf, sizeof(buf), "%s", name ? (const char *)name : "");
    memset(&out, 0, sizeof(out));
    if (ged_bridge_call(fd, GED_IO_LOG_BUF_GET, buf, sizeof(buf),
                        &out, sizeof(out)) != 0
        || out.err != 0 || out.handle == 0) {
        ged_bridge_close(fd);
        return NULL;
    }
    h = calloc(1, sizeof(*h));
    if (!h) {
        ged_bridge_close(fd);
        return NULL;
    }
    h->fd = fd;
    h->handle = out.handle;
    return h;
}

/*
 * The log writer behind ged_log_print/ged_log_tpt_print (libged 0x2728):
 *   handle == NULL                        -> 7
 *   ioctl fails                           -> 1
 *   driver reports a non-zero eError      -> 1
 *   otherwise                             -> 0
 * GED_BRIDGE_IN_LOGBUFWRITE is {hLogBuf, attrs, char text[320]} = 0x148 bytes;
 * attrs is 0 for ged_log_print and 0x200 for ged_log_tpt_print.
 */
static int ged_log_write(void *p, int attrs, const char *fmt, va_list ap)
{
    struct { int fd; int handle; } *h = p;
    struct {
        int handle;
        int attrs;
        char text[GED_PARAM_BUF_SIZE];
    } in;
    int out = 0;

    if (!h)
        return GED_ERROR_INVALID_PARAMS;
    memset(&in, 0, sizeof(in));
    in.handle = h->handle;
    in.attrs = attrs;
    vsnprintf(in.text, sizeof(in.text), fmt, ap);
    if (ged_bridge_call(h->fd, GED_IO_LOG_BUF_WRITE, &in, sizeof(in),
                        &out, sizeof(out)) != 0)
        return GED_ERROR_FAIL;
    return out != 0 ? GED_ERROR_FAIL : 0;
}

int ged_log_print(void *p, const char *fmt, ...)
{
    va_list ap;
    int rc;

    va_start(ap, fmt);
    rc = ged_log_write(p, 0, fmt, ap);
    va_end(ap);
    return rc;
}

int ged_log_tpt_print(void *p, const char *fmt, ...)
{
    va_list ap;
    int rc;

    va_start(ap, fmt);
    rc = ged_log_write(p, 0x200, fmt, ap);
    va_end(ap);
    return rc;
}

/* not exported by the blob; kept so the export list does not change */
int ged_log_tpt_print_ex(void *p, const char *fmt, ...)
{
    va_list ap;
    int rc;

    va_start(ap, fmt);
    rc = ged_log_write(p, 0x200, fmt, ap);
    va_end(ap);
    return rc;
}

/* ged_log_reset(handle) - libged 0x2998: {hLogBuf} in, eError out. */
int ged_log_reset(void *p)
{
    struct { int fd; int handle; } *h = p;
    int in;
    int out = 0;

    if (!h)
        return GED_ERROR_INVALID_PARAMS;
    in = h->handle;
    if (ged_bridge_call(h->fd, GED_IO_LOG_BUF_RESET, &in, sizeof(in),
                        &out, sizeof(out)) != 0)
        return GED_ERROR_FAIL;
    return out != 0 ? GED_ERROR_FAIL : 0;
}

/* ---- software dependency (fence bookkeeping used by Mali) -------------
 * ged_swd_create(count, name) - libged 0x36ac. The blob allocates 0x10 bytes,
 * opens its own bridge, starts the fence worker and returns the handle; it
 * returns NULL if any of that fails. We keep the handle and `count` so the
 * queue-full answer below is the same, but run no worker.
 */
void *ged_swd_create(int count, const char *name)
{
    struct ged_swd *s = NULL;
    int i;

    (void)name;
    pthread_mutex_lock(&g_swd_lock);
    for (i = 0; i < GED_MAX_SWD; i++) {
        if (!g_swd[i].used) {
            memset(&g_swd[i], 0, sizeof(g_swd[i]));
            g_swd[i].count = count;
            g_swd[i].used = 1;
            s = &g_swd[i];
            break;
        }
    }
    pthread_mutex_unlock(&g_swd_lock);
    return s;
}

/*
 * ged_swd_push_fence(swd, mode, fence) - libged 0x3748.
 *   swd == NULL, or fence negative (a fd number)  -> 7
 *   the worker is already holding swd->count tasks -> 4
 *   mode 0 or 1                                    -> 0, after handing the
 *                                                     fence to the worker
 *   any other mode                                 -> 0, nothing handed over
 * libGLES_mali.so calls this with mode 0 (0x263a54) and mode 1 (0x2646d8) and
 * a real fence fd, and does not look at the answer.
 */
int ged_swd_push_fence(void *swd, int mode, int fence)
{
    struct ged_swd *s = swd;

    if (!s || fence < 0)
        return GED_ERROR_INVALID_PARAMS;
    pthread_mutex_lock(&g_swd_lock);
    if (s->pushed >= s->count) {
        pthread_mutex_unlock(&g_swd_lock);
        return 4;           /* queue full, libged 0x37c0 */
    }
    if (mode == 0 || mode == 1)
        s->pushed++;
    pthread_mutex_unlock(&g_swd_lock);
    return 0;
}

int ged_swd_destroy(void *swd)
{
    struct ged_swd *s = swd;

    if (!s)
        return 0;
    pthread_mutex_lock(&g_swd_lock);
    memset(s, 0, sizeof(*s));
    pthread_mutex_unlock(&g_swd_lock);
    return 0;
}

/* ---- the dvfs entry points ged_srv calls ------------------------------
 * ged_dvfs_probe(ged, pid) - libged 0x23bc: ged == NULL -> 7, ioctl failure
 * -> 1, else the driver's eError != 0. Forwarded here for the same reason as
 * ged_query_info; it is a query, not a policy decision.
 */
int ged_dvfs_probe(void *ged, int pid)
{
    struct ged_ctx *c = ged;
    int out = 0;

    if (!c)
        return GED_ERROR_INVALID_PARAMS;
    if (ged_bridge_call(c->fd, GED_IO_DVFS_PROBE, &pid, sizeof(pid),
                        &out, sizeof(out)) != 0)
        return GED_ERROR_FAIL;
    return out != 0 ? GED_ERROR_FAIL : 0;
}

/*
 * ged_dvfs_set_vsync_offset(offset) - libged 0x29fc: fopen
 * /d/ged/hal/vsync_offset_level for writing, fprintf("%d"), fclose. It returns
 * fclose()'s result, or 0 straight away when the file is missing - so 0 in
 * both cases. Writing the file is the vendor's vsync-offset knob and belongs
 * to the policy we are not reproducing; the one caller (bin/ged_srv 0x1608)
 * ignores the return value.
 */
int ged_dvfs_set_vsync_offset(int offset)
{
    (void)offset;
    return 0;
}

int ged_dvfs_um_return(void) { return 0; }
int ged_notify_sw_vsync(void) { return 0; }
int ged_boost_gpu_freq(void) { return 0; }
int ged_boost_host_event(void) { return 0; }
int ged_event_notify(void) { return 0; }
int ged_vsync_notify(void) { return 0; }
int ged_vsync_calibration(void) { return 0; }

/* ged_check_null_driver_enable(ged) - libged 0x21ec: ged->null_driver. */
int ged_check_null_driver_enable(void *ged)
{
    struct ged_ctx *c = ged;

    return c ? c->null_driver : 0;
}

/* ged_update_null_driver_enable(ged) - libged 0x21f8: reads the
 * ged.nulldriver.enable / ged.nulldriver.target properties into
 * ged->null_driver and returns the flag. No importer in the phone tree; left
 * as a no-op that keeps the field at 0 (the property is not set on this
 * phone - nothing in the device tree or system.prop defines it). */
int ged_update_null_driver_enable(void *ged)
{
    struct ged_ctx *c = ged;

    return c ? c->null_driver : 0;
}
