/*
 * panfrost_kbase.c - Panfrost DRM ioctl shim over ARM kbase r7p0 (UK 10.0)
 * and r12p1 (UK 10.2)
 *
 * See spec/SPEC.md for the kbase ABI and the kernel source references.
 */
#include "panfrost_kbase.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/system_properties.h>
#include <android/log.h>
#include <time.h>
#include <unistd.h>

/* ------------------------------------------------------------------ */
/* Panfrost UAPI (Mesa 20.3.4 / Linux DRM UAPI)                        */
/* ------------------------------------------------------------------ */
struct drm_panfrost_submit {
    uint64_t jc;
    uint64_t in_syncs;
    uint32_t in_sync_count;
    uint32_t out_sync;
    uint64_t bo_handles;
    uint32_t bo_handle_count;
    uint32_t requirements;
};
struct drm_panfrost_wait_bo {
    uint32_t handle;
    uint32_t pad;
    int64_t timeout_ns;
};
#define PANFROST_BO_NOEXEC 1u
#define PANFROST_BO_HEAP   2u
#define PANFROST_BO_WB_MMAP 4u
struct drm_panfrost_create_bo {
    uint32_t size;
    uint32_t flags;
    uint32_t handle;
    uint32_t pad;
    uint64_t offset;
};
struct drm_panfrost_mmap_bo {
    uint32_t handle;
    uint32_t flags;
    uint64_t offset;
};
enum drm_panfrost_param {
    DRM_PANFROST_PARAM_GPU_PROD_ID = 0,
    DRM_PANFROST_PARAM_GPU_REVISION,
    DRM_PANFROST_PARAM_SHADER_PRESENT,
    DRM_PANFROST_PARAM_TILER_PRESENT,
    DRM_PANFROST_PARAM_L2_PRESENT,
    DRM_PANFROST_PARAM_STACK_PRESENT,
    DRM_PANFROST_PARAM_AS_PRESENT,
    DRM_PANFROST_PARAM_JS_PRESENT,
    DRM_PANFROST_PARAM_L2_FEATURES,
    DRM_PANFROST_PARAM_CORE_FEATURES,
    DRM_PANFROST_PARAM_TILER_FEATURES,
    DRM_PANFROST_PARAM_MEM_FEATURES,
    DRM_PANFROST_PARAM_MMU_FEATURES,
    DRM_PANFROST_PARAM_THREAD_FEATURES,
    DRM_PANFROST_PARAM_MAX_THREADS,
    DRM_PANFROST_PARAM_THREAD_MAX_WORKGROUP_SZ,
    DRM_PANFROST_PARAM_THREAD_MAX_BARRIER_SZ,
    DRM_PANFROST_PARAM_COHERENCY_FEATURES,
    DRM_PANFROST_PARAM_TEXTURE_FEATURES0,
    DRM_PANFROST_PARAM_TEXTURE_FEATURES1,
    DRM_PANFROST_PARAM_TEXTURE_FEATURES2,
    DRM_PANFROST_PARAM_TEXTURE_FEATURES3,
    DRM_PANFROST_PARAM_JS_FEATURES0,
    DRM_PANFROST_PARAM_JS_FEATURES1,
    DRM_PANFROST_PARAM_JS_FEATURES2,
    DRM_PANFROST_PARAM_JS_FEATURES3,
    DRM_PANFROST_PARAM_JS_FEATURES4,
    DRM_PANFROST_PARAM_JS_FEATURES5,
    DRM_PANFROST_PARAM_JS_FEATURES6,
    DRM_PANFROST_PARAM_JS_FEATURES7,
    DRM_PANFROST_PARAM_JS_FEATURES8,
    DRM_PANFROST_PARAM_JS_FEATURES9,
    DRM_PANFROST_PARAM_JS_FEATURES10,
    DRM_PANFROST_PARAM_JS_FEATURES11,
    DRM_PANFROST_PARAM_JS_FEATURES12,
    DRM_PANFROST_PARAM_JS_FEATURES13,
    DRM_PANFROST_PARAM_JS_FEATURES14,
    DRM_PANFROST_PARAM_JS_FEATURES15,
    DRM_PANFROST_PARAM_NR_CORE_GROUPS,
    DRM_PANFROST_PARAM_THREAD_TLS_ALLOC,
};
struct drm_panfrost_get_param {
    uint32_t param;
    uint32_t pad;
    uint64_t value;
};
struct drm_panfrost_get_bo_offset {
    uint32_t handle;
    uint32_t pad;
    uint64_t offset;
};
#define PANFROST_MADV_WILLNEED 0u
#define PANFROST_MADV_DONTNEED 1u
struct drm_panfrost_madvise {
    uint32_t handle;
    uint32_t madv;
    uint32_t retained;
};
struct drm_gem_close {
    uint32_t handle;
    uint32_t pad;
};
struct drm_prime_handle {
    uint32_t handle;
    uint32_t flags;
    int32_t fd;
};

#define PF_DRM_IOWR(nr, type) _IOWR('d', (nr), type)
#define PF_DRM_IOW(nr, type)  _IOW('d', (nr), type)
#define PF_DRM_IOCTL_PANFROST_SUBMIT       PF_DRM_IOW(0x40 + 0x00, struct drm_panfrost_submit)
#define PF_DRM_IOCTL_PANFROST_WAIT_BO      PF_DRM_IOW(0x40 + 0x01, struct drm_panfrost_wait_bo)
#define PF_DRM_IOCTL_PANFROST_CREATE_BO    PF_DRM_IOWR(0x40 + 0x02, struct drm_panfrost_create_bo)
#define PF_DRM_IOCTL_PANFROST_MMAP_BO      PF_DRM_IOWR(0x40 + 0x03, struct drm_panfrost_mmap_bo)
#define PF_DRM_IOCTL_PANFROST_GET_PARAM    PF_DRM_IOWR(0x40 + 0x04, struct drm_panfrost_get_param)
#define PF_DRM_IOCTL_PANFROST_GET_BO_OFFSET PF_DRM_IOWR(0x40 + 0x05, struct drm_panfrost_get_bo_offset)
#define PF_DRM_IOCTL_PANFROST_MADVISE      PF_DRM_IOWR(0x40 + 0x08, struct drm_panfrost_madvise)
#define PF_DRM_IOCTL_GEM_CLOSE             PF_DRM_IOW(0x09, struct drm_gem_close)
#define PF_DRM_IOCTL_PRIME_HANDLE_TO_FD    PF_DRM_IOWR(0x2d, struct drm_prime_handle)
#define PF_DRM_IOCTL_PRIME_FD_TO_HANDLE    PF_DRM_IOWR(0x2e, struct drm_prime_handle)

/* ------------------------------------------------------------------ */
/* kbase r7p0 UK ABI (mali_uk.h / mali_kbase_uku.h / mali_base_kernel.h)*/
/* ------------------------------------------------------------------ */
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;

union pf_kbase_pointer {
    void *value;
    u32 compat_value;
    u64 sizer;
};
union pf_uk_header {
    u32 id;
    u32 ret;
    u64 sizer;
};
enum {
    PF_MALI_ERROR_NONE = 0,
    PF_MALI_ERROR_OUT_OF_GPU_MEMORY = 1,
    PF_MALI_ERROR_OUT_OF_MEMORY = 2,
    PF_MALI_ERROR_FUNCTION_FAILED = 3,
};
enum {
    PF_KBASE_FUNC_MEM_ALLOC = 512 + 0,
    PF_KBASE_FUNC_MEM_IMPORT = 512 + 1,
    PF_KBASE_FUNC_MEM_COMMIT = 512 + 2,
    PF_KBASE_FUNC_MEM_QUERY = 512 + 3,
    PF_KBASE_FUNC_MEM_FREE = 512 + 4,
    PF_KBASE_FUNC_STREAM_CREATE = 512 + 24,
    PF_KBASE_FUNC_JOB_SUBMIT = 512 + 28,
    PF_KBASE_FUNC_GET_CONTEXT_ID = 512 + 31,
    PF_KBASE_FUNC_GPU_PROPS_REG_DUMP = 512 + 14,
    PF_KBASE_FUNC_SET_FLAGS = 512 + 18,
    PF_KBASE_FUNC_GET_VERSION = 512 + 16,
};
/* kbase memory flags (mali_base_kernel.h enum) */
#define PF_BASE_MEM_PROT_CPU_RD       (1u << 0)
#define PF_BASE_MEM_PROT_CPU_WR       (1u << 1)
#define PF_BASE_MEM_PROT_GPU_RD       (1u << 2)
#define PF_BASE_MEM_PROT_GPU_WR       (1u << 3)
#define PF_BASE_MEM_PROT_GPU_EX       (1u << 4)
#define PF_BASE_MEM_GROW_ON_GPF       (1u << 9)
#define PF_BASE_MEM_COHERENT_SYSTEM   (1u << 10)
#define PF_BASE_MEM_COHERENT_LOCAL    (1u << 11)
#define PF_BASE_MEM_CACHED_CPU        (1u << 12)
#define PF_BASE_MEM_SAME_VA           (1u << 13)
#define PF_BASE_MEM_NEED_MMAP         (1u << 14)
#define PF_BASE_MEM_COHERENT_SYSTEM_REQUIRED (1u << 15)
#define PF_BASE_MEM_SECURE            (1u << 16)
#define PF_BASE_MEM_IMPORT_TYPE_UMM   2u

/* kbase job core requirements */
#define PF_BASE_JD_REQ_FS             (1u << 0)
#define PF_BASE_JD_REQ_CS             (1u << 1)
#define PF_BASE_JD_REQ_T              (1u << 2)
#define PF_BASE_JD_REQ_EXTERNAL_RESOURCES (1u << 8)
#define PF_BASE_JD_REQ_SOFT_FENCE_TRIGGER ((1u << 9) | 0x2)
#define PF_BASE_JD_DEP_TYPE_INVALID   0u
#define PF_BASE_JD_DEP_TYPE_DATA      1u
#define PF_BASE_JD_DEP_TYPE_ORDER     2u

struct pf_base_jd_udata { u64 blob[2]; };
struct pf_base_dependency { u8 atom_id; u8 dependency_type; };
struct pf_base_jd_atom_v2 {
    u64 jc;
    struct pf_base_jd_udata udata;
    union pf_kbase_pointer extres_list;
    u16 nr_extres;
    u16 core_req;
    struct pf_base_dependency pre_dep[2];
    u8 atom_number;
    u8 prio;
    u8 device_nr;
    u8 padding[5];
};
struct pf_base_external_resource { u64 ext_resource; };
struct pf_base_jd_event_v2 {
    u32 event_code;
    u8 atom_number;
    u8 pad[3];
    struct pf_base_jd_udata udata;
};
struct pf_uk_version_check {
    union pf_uk_header header;
    u16 major;
    u16 minor;
    u8 padding[4];
};
struct pf_uk_mem_alloc {
    union pf_uk_header header;
    u64 va_pages;
    u64 commit_pages;
    u64 extent;
    u64 flags;
    u64 gpu_va;
    u16 va_alignment;
    u8 padding[6];
};
struct pf_uk_mem_free {
    union pf_uk_header header;
    u64 gpu_addr;
};
struct pf_uk_mem_import {
    union pf_uk_header header;
    union pf_kbase_pointer phandle;
    u32 type;
    u32 padding;
    u64 flags;
    u64 gpu_va;
    u64 va_pages;
};
struct pf_uk_mem_query {
    union pf_uk_header header;
    u64 gpu_addr;
    u64 query;
    u64 value;
};
struct pf_uk_mem_commit {
    union pf_uk_header header;
    u64 gpu_addr;
    u64 pages;
    u32 result_subcode;
    u32 padding;
};
struct pf_uk_job_submit {
    union pf_uk_header header;
    union pf_kbase_pointer addr;
    u32 nr_atoms;
    u32 stride;
};
struct pf_uk_gpuprops {
    union pf_uk_header header;
    u8 props[528];
};
struct pf_uk_set_flags {
    union pf_uk_header header;
    u32 create_flags;
    u32 padding;
};
struct pf_uk_get_version {
    union pf_uk_header header;
    char version_buffer[64];
    u32 version_string_size;
    u32 padding;
};

/* offsets inside base_gpu_props (32-bit ARM, verified by layout test) */
#define PF_PROPS_CORE_PRODUCT_ID 0
#define PF_PROPS_CORE_VERSION_STATUS 4
#define PF_PROPS_CORE_MINOR_REV 6
#define PF_PROPS_CORE_MAJOR_REV 8
#define PF_PROPS_L2_PROPS 48
#define PF_PROPS_TILER_PROPS 64
#define PF_PROPS_THREAD_PROPS 72
#define PF_PROPS_RAW 96
#define PF_PROPS_RAW_SHADER_PRESENT (96 + 0)
#define PF_PROPS_RAW_TILER_PRESENT (96 + 8)
#define PF_PROPS_RAW_L2_PRESENT (96 + 16)
#define PF_PROPS_RAW_L2_FEATURES (96 + 32)
#define PF_PROPS_RAW_MEM_FEATURES (96 + 40)
#define PF_PROPS_RAW_MMU_FEATURES (96 + 44)
#define PF_PROPS_RAW_AS_PRESENT (96 + 48)
#define PF_PROPS_RAW_JS_PRESENT (96 + 52)
#define PF_PROPS_RAW_JS_FEATURES (96 + 56)
#define PF_PROPS_RAW_TILER_FEATURES (96 + 120)
#define PF_PROPS_RAW_TEXTURE_FEATURES (96 + 124)
#define PF_PROPS_RAW_GPU_ID (96 + 136)
#define PF_PROPS_RAW_THREAD_MAX_THREADS (96 + 140)
#define PF_PROPS_RAW_THREAD_FEATURES (96 + 152)
#define PF_PROPS_RAW_COHERENCY_FEATURES (96 + 156)
#define PF_PROPS_COHERENCY_INFO 256
#define PF_PROPS_COHERENCY_NUM_GROUPS (256 + 0)
#define PF_PROPS_COHERENCY_NUM_CORE_GROUPS (256 + 4)
#define PF_PROPS_COHERENCY_FEATURES (256 + 8)

static inline u32 rd32(const void *p, size_t off) { u32 v; memcpy(&v, (const u8 *)p + off, 4); return v; }
static inline u64 rd64(const void *p, size_t off) { u64 v; memcpy(&v, (const u8 *)p + off, 8); return v; }
static inline void wr32(void *p, size_t off, u32 v) { memcpy((u8 *)p + off, &v, 4); }

/* ------------------------------------------------------------------ */
/* per-device user-space state                                        */
/* ------------------------------------------------------------------ */
#define MAX_DEVS 16
#define MAX_BOS 1024
#define MAX_SYNCOBJS 256
#define MAX_TOKENS 1024
#define MAX_SYNCFILES 64
#define MAX_ATOMS 256

struct pf_token {
    int used;
    int done;
    int refs;
    u64 id;
};

struct pf_bo {
    int used;
    int closing;      /* handle already removed; waiting for pending to drain */
    uint32_t handle;
    uint64_t gpu_va;
    uint64_t size;
    uint64_t pages;
    uint32_t flags;
    int imported;
    int prime_fd;     /* dup of the imported dma-buf, for export; -1 if none */
    int pending;      /* submitted atoms referencing this BO */
};

struct pf_syncobj {
    int used;
    uint32_t handle;
    u64 token;        /* 0 == signaled */
};

struct pf_atom {
    int used;
    uint8_t number;
    u64 token;        /* 0 if no out_sync token */
    int *bos;         /* indices into dev->bo[] */
    int nbos;
    u64 seq;          /* submission order, 0 for soft (fence) atoms */
};

struct pf_syncfile {
    int used;
    int fd;
    u64 token;
};

struct pf_dev {
    int used;
    int fd;
    int32_t ctx_id;   /* kbase kctx->id, -1 if unknown */
    int stream_fd;    /* kbase sync timeline, -1 until the first fence */
    void *tracking;
    u16 uk_minor;     /* negotiated BASE_UK 10.<minor> */
    int have_props;
    u8 props[528];
    uint32_t next_bo_handle;
    uint32_t next_syncobj;
    u64 next_token;
    /* Last GPU atom submitted on this context. The panfrost DRM driver orders
     * jobs through implicit fences on the BOs they share; kbase does not, and
     * runs atoms on different slots at the same time. Mesa submits a batch's
     * fragment job without a dependency on its vertex/tiler job, so every GPU
     * atom here waits for the previous one. */
    u64 atom_seq;
    int last_gpu_atom;
    u64 last_gpu_seq;
    struct pf_bo bo[MAX_BOS];
    struct pf_syncobj sync[MAX_SYNCOBJS];
    struct pf_token tokens[MAX_TOKENS];
    struct pf_atom atoms[MAX_ATOMS];
    struct pf_syncfile syncfiles[MAX_SYNCFILES];
};

static struct pf_dev g_devs[MAX_DEVS];

/* setprop debug.ct07.pfkbase 1: log submits and completion events */
static int pf_debug(void)
{
    static int v = -1;
    if (v < 0) {
        char b[PROP_VALUE_MAX] = "";
        __system_property_get("debug.ct07.pfkbase", b);
        v = b[0] == '1';
    }
    return v;
}
#define PFLOG(...) do { if (pf_debug()) __android_log_print(ANDROID_LOG_INFO, "pfkbase", __VA_ARGS__); } while (0)
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

/* Is fd an open /dev/mali0 (any descriptor, ours or a dup)? */
static int is_mali_fd(int fd)
{
    static dev_t mali_rdev;
    static int have_rdev;
    struct stat st;
    if (fd < 0 || fstat(fd, &st) < 0 || !S_ISCHR(st.st_mode))
        return 0;
    if (!have_rdev) {
        struct stat dev;
        if (stat("/dev/mali0", &dev) < 0)
            return 0;
        mali_rdev = dev.st_rdev;
        have_rdev = 1;
    }
    return st.st_rdev == mali_rdev;
}

static int uk_ioctl(int fd, u32 fid, void *msg, size_t len);

/* kbase_uk_context_id: the kernel's per-context id (kctx->id), unique per open */
struct pf_uk_context_id {
    u32 header[2];
    int32_t id;
    u32 pad;
};

static int ctx_id_of(int fd, int32_t *id)
{
    struct pf_uk_context_id c;
    memset(&c, 0, sizeof(c));
    if (uk_ioctl(fd, PF_KBASE_FUNC_GET_CONTEXT_ID, &c, sizeof(c)) < 0)
        return -1;
    *id = c.id;
    return 0;
}

static void *dev_release_locked(struct pf_dev *d);

/*
 * Caller holds g_lock. Descriptors are matched by the kbase context behind
 * them, not by number: EGL, Gallium's pipe loader and the Panfrost winsys
 * each keep their own dup, and EGL closes its descriptor with plain close(),
 * so a number can come back naming a different context.
 */
static struct pf_dev *dev_get(int fd)
{
    if (!is_mali_fd(fd))
        return NULL;
    int32_t id;
    if (ctx_id_of(fd, &id) < 0)
        return NULL;
    struct pf_dev *hit = NULL;
    for (int i = 0; i < MAX_DEVS; i++) {
        struct pf_dev *d = &g_devs[i];
        if (!d->used)
            continue;
        if (d->ctx_id == id) {
            hit = d;
        } else if (d->fd == fd) {
            /* its descriptor was closed behind our back and the number reused */
            PFLOG("dropping stale dev %d (fd %d, ctx %d; fd now ctx %d)", i, fd, d->ctx_id, id);
            void *tr = dev_release_locked(d);
            if (tr)
                munmap(tr, 4096);
        }
    }
    return hit;
}

int panfrost_kbase_is_kbase_fd(int fd)
{
    return is_mali_fd(fd);
}

int panfrost_kbase_dup(int fd)
{
    int nfd = fcntl(fd, F_DUPFD_CLOEXEC, 3);
    PFLOG("dup fd %d -> %d", fd, nfd);
    return nfd;
}

static int uk_ioctl(int fd, u32 fid, void *msg, size_t len)
{
    wr32(msg, 0, fid);
    unsigned long req = (3UL << 30) |
                        (((unsigned long)len & 0x3fffUL) << 16) |
                        (((0x80UL | ((unsigned long)(fid >> 8) & 0x7fUL)) & 0xffUL) << 8) |
                        ((unsigned long)fid & 0xffUL);
    if (ioctl(fd, (int)req, msg) < 0)
        return -1;
    u32 ret = rd32(msg, 0);
    if (ret != PF_MALI_ERROR_NONE) {
        errno = (ret == PF_MALI_ERROR_OUT_OF_GPU_MEMORY ||
                 ret == PF_MALI_ERROR_OUT_OF_MEMORY) ? ENOMEM : EINVAL;
        return -1;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* tokens                                                             */
/* ------------------------------------------------------------------ */
static u64 token_new(struct pf_dev *d, int done)
{
    for (int i = 0; i < MAX_TOKENS; i++) {
        if (!d->tokens[i].used) {
            u64 id = ++d->next_token;
            if (id == 0)
                id = ++d->next_token;
            d->tokens[i].used = 1;
            d->tokens[i].done = done;
            d->tokens[i].refs = 1;
            d->tokens[i].id = id;
            return id;
        }
    }
    return 0;
}

static struct pf_token *token_find(struct pf_dev *d, u64 id)
{
    if (id == 0)
        return NULL;
    for (int i = 0; i < MAX_TOKENS; i++)
        if (d->tokens[i].used && d->tokens[i].id == id)
            return &d->tokens[i];
    return NULL;
}

static void token_ref(struct pf_dev *d, u64 id)
{
    struct pf_token *t = token_find(d, id);
    if (t)
        t->refs++;
}

static void token_unref(struct pf_dev *d, u64 id)
{
    struct pf_token *t = token_find(d, id);
    if (t && --t->refs <= 0)
        memset(t, 0, sizeof(*t));
}

static int token_done(struct pf_dev *d, u64 id)
{
    if (id == 0)
        return 1;
    struct pf_token *t = token_find(d, id);
    return t ? t->done : 1;
}

/* ------------------------------------------------------------------ */
/* BO helpers                                                         */
/* ------------------------------------------------------------------ */
static struct pf_bo *bo_find(struct pf_dev *d, uint32_t handle)
{
    if (handle == 0)
        return NULL;
    for (int i = 0; i < MAX_BOS; i++)
        if (d->bo[i].used && !d->bo[i].closing && d->bo[i].handle == handle)
            return &d->bo[i];
    return NULL;
}

static int bo_index(struct pf_dev *d, struct pf_bo *bo)
{
    return (int)(bo - d->bo);
}

static int bo_free_kernel(struct pf_dev *d, struct pf_bo *bo)
{
    struct pf_uk_mem_free mf;
    memset(&mf, 0, sizeof(mf));
    mf.gpu_addr = bo->gpu_va;
    int ret = uk_ioctl(d->fd, PF_KBASE_FUNC_MEM_FREE, &mf, sizeof(mf));
    PFLOG("free bo %u va 0x%llx -> %d", bo->handle, (unsigned long long)bo->gpu_va, ret);
    return ret;
}

static void bo_release_slot(struct pf_dev *d, struct pf_bo *bo)
{
    if (bo->prime_fd >= 0)
        close(bo->prime_fd);
    memset(bo, 0, sizeof(*bo));
    bo->prime_fd = -1;
    (void)d;
}

static void bo_finish_close(struct pf_dev *d, struct pf_bo *bo)
{
    if (!bo->used || !bo->closing || bo->pending > 0)
        return;
    (void)bo_free_kernel(d, bo);
    bo_release_slot(d, bo);
}

static void bo_pending_dec(struct pf_dev *d, int idx)
{
    if (idx < 0 || idx >= MAX_BOS)
        return;
    struct pf_bo *bo = &d->bo[idx];
    if (bo->pending > 0)
        bo->pending--;
    if (bo->closing && bo->pending == 0)
        bo_finish_close(d, bo);
}

/* ------------------------------------------------------------------ */
/* GPU properties                                                     */
/* ------------------------------------------------------------------ */
static int fetch_props(struct pf_dev *d)
{
    if (d->have_props)
        return 0;
    struct pf_uk_gpuprops *gp = calloc(1, sizeof(*gp));
    if (!gp) {
        errno = ENOMEM;
        return -1;
    }
    if (uk_ioctl(d->fd, PF_KBASE_FUNC_GPU_PROPS_REG_DUMP, gp, sizeof(*gp)) < 0) {
        free(gp);
        return -1;
    }
    memcpy(d->props, gp->props, sizeof(d->props));
    d->have_props = 1;
    free(gp);
    return 0;
}

/* ------------------------------------------------------------------ */
/* completion events                                                  */
/* ------------------------------------------------------------------ */
static struct pf_atom *atom_find(struct pf_dev *d, u8 num)
{
    for (int i = 0; i < MAX_ATOMS; i++)
        if (d->atoms[i].used && d->atoms[i].number == num)
            return &d->atoms[i];
    return NULL;
}

static void pump_events(struct pf_dev *d)
{
    u8 buf[sizeof(struct pf_base_jd_event_v2) * 64];
    for (;;) {
        /* the descriptor may have lost O_NONBLOCK: only read what is there */
        struct pollfd pq;
        pq.fd = d->fd;
        pq.events = POLLIN;
        pq.revents = 0;
        if (poll(&pq, 1, 0) <= 0 || !(pq.revents & POLLIN))
            break;
        ssize_t n = read(d->fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (n < (ssize_t)sizeof(struct pf_base_jd_event_v2))
            break;
        size_t cnt = (size_t)n / sizeof(struct pf_base_jd_event_v2);
        for (size_t i = 0; i < cnt; i++) {
            struct pf_base_jd_event_v2 ev;
            memcpy(&ev, buf + i * sizeof(ev), sizeof(ev));
            PFLOG("event atom %u code 0x%x", ev.atom_number, ev.event_code);
            struct pf_atom *a = atom_find(d, ev.atom_number);
            if (!a)
                continue;
            if (a->token != 0) {
                struct pf_token *t = token_find(d, a->token);
                if (t)
                    t->done = 1;
            }
            for (int j = 0; j < a->nbos; j++)
                bo_pending_dec(d, a->bos[j]);
            if (a->token)
                token_unref(d, a->token);
            free(a->bos);
            memset(a, 0, sizeof(*a));
        }
    }
}

/* ------------------------------------------------------------------ */
/* prime import                                                       */
/* ------------------------------------------------------------------ */
static int import_fd_locked(struct pf_dev *d, int prime_fd, uint32_t *out_handle)
{
    if (prime_fd < 0) {
        errno = EBADF;
        return -1;
    }
    int local_fd = prime_fd;
    struct pf_uk_mem_import imp;
    memset(&imp, 0, sizeof(imp));
    imp.phandle.value = &local_fd;
    imp.type = PF_BASE_MEM_IMPORT_TYPE_UMM;
    imp.flags = PF_BASE_MEM_PROT_CPU_RD | PF_BASE_MEM_PROT_CPU_WR |
                PF_BASE_MEM_PROT_GPU_RD | PF_BASE_MEM_PROT_GPU_WR;
    if (uk_ioctl(d->fd, PF_KBASE_FUNC_MEM_IMPORT, &imp, sizeof(imp)) < 0)
        return -1;
    if (imp.gpu_va == 0 || imp.va_pages == 0) {
        errno = EINVAL;
        return -1;
    }
    struct pf_bo *bo = NULL;
    for (int i = 0; i < MAX_BOS; i++) {
        if (!d->bo[i].used) {
            bo = &d->bo[i];
            break;
        }
    }
    if (!bo) {
        struct pf_uk_mem_free mf;
        memset(&mf, 0, sizeof(mf));
        mf.gpu_addr = imp.gpu_va;
        (void)uk_ioctl(d->fd, PF_KBASE_FUNC_MEM_FREE, &mf, sizeof(mf));
        errno = ENOMEM;
        return -1;
    }
    uint32_t handle = ++d->next_bo_handle;
    if (handle == 0)
        handle = ++d->next_bo_handle;
    memset(bo, 0, sizeof(*bo));
    bo->used = 1;
    bo->handle = handle;
    bo->gpu_va = imp.gpu_va;
    bo->pages = imp.va_pages;
    bo->size = imp.va_pages * 4096ULL;
    bo->flags = (uint32_t)imp.flags;
    bo->imported = 1;
    bo->prime_fd = fcntl(prime_fd, F_DUPFD_CLOEXEC, 0);
    *out_handle = handle;
    PFLOG("import bo %u va 0x%llx pages %llu", handle, (unsigned long long)bo->gpu_va,
          (unsigned long long)bo->pages);
    return 0;
}

/* ------------------------------------------------------------------ */
/* public open/close/version                                          */
/* ------------------------------------------------------------------ */
int panfrost_kbase_open(void)
{
    int fd = open("/dev/mali0", O_RDWR | O_CLOEXEC);
    if (fd < 0)
        return -1;

    int fl = fcntl(fd, F_GETFL, 0);
    if (fl >= 0)
        (void)fcntl(fd, F_SETFL, fl | O_NONBLOCK);

    /* Ask for 10.2: r12p1 has it, r7p0 answers min(0, 2) = 10.0, and the
     * same major-10 request negotiates both kernels. */
    struct pf_uk_version_check vc;
    memset(&vc, 0, sizeof(vc));
    vc.major = 10;
    vc.minor = 2;
    if (uk_ioctl(fd, 0, &vc, sizeof(vc)) < 0) {
        int e = errno;
        close(fd);
        errno = e;
        return -1;
    }
    if (vc.major != 10 || vc.minor > 2) {
        close(fd);
        errno = ENODEV;
        return -1;
    }
    u16 uk_minor = vc.minor;

    void *tracking = mmap(NULL, 4096, PROT_NONE, MAP_SHARED, fd, 0x3000);
    if (tracking == MAP_FAILED) {
        int e = errno;
        close(fd);
        errno = e;
        return -1;
    }

    struct pf_uk_set_flags sf;
    memset(&sf, 0, sizeof(sf));
    sf.create_flags = 0;
    if (uk_ioctl(fd, PF_KBASE_FUNC_SET_FLAGS, &sf, sizeof(sf)) < 0) {
        int e = errno;
        munmap(tracking, 4096);
        close(fd);
        errno = e;
        return -1;
    }

    pthread_mutex_lock(&g_lock);
    struct pf_dev *d = NULL;
    for (int i = 0; i < MAX_DEVS; i++) {
        if (!g_devs[i].used) {
            d = &g_devs[i];
            break;
        }
    }
    if (!d) {
        pthread_mutex_unlock(&g_lock);
        munmap(tracking, 4096);
        close(fd);
        errno = ENOMEM;
        return -1;
    }
    memset(d, 0, sizeof(*d));
    d->used = 1;
    d->fd = fd;
    d->ctx_id = -1;
    d->stream_fd = -1;
    d->tracking = tracking;
    d->uk_minor = uk_minor;
    d->next_bo_handle = 0;
    d->next_syncobj = 0;
    d->next_token = 0;
    for (int i = 0; i < MAX_BOS; i++)
        d->bo[i].prime_fd = -1;
    if (ctx_id_of(fd, &d->ctx_id) < 0)
        d->ctx_id = -1;
    if (fetch_props(d) < 0) {
        int e = errno;
        d->used = 0;
        pthread_mutex_unlock(&g_lock);
        munmap(tracking, 4096);
        close(fd);
        errno = e;
        return -1;
    }
    pthread_mutex_unlock(&g_lock);
    PFLOG("open fd %d dev %d", fd, (int)(d - g_devs));
    return fd;
}

/* Caller holds g_lock: forget the device's state; returns its tracking page to unmap. */
static void *dev_release_locked(struct pf_dev *d)
{
    for (int i = 0; i < MAX_ATOMS; i++) {
        if (d->atoms[i].used) {
            free(d->atoms[i].bos);
            memset(&d->atoms[i], 0, sizeof(d->atoms[i]));
        }
    }
    for (int i = 0; i < MAX_BOS; i++) {
        if (d->bo[i].used) {
            if (d->bo[i].prime_fd >= 0)
                close(d->bo[i].prime_fd);
        }
    }
    for (int i = 0; i < MAX_SYNCFILES; i++) {
        if (d->syncfiles[i].used) {
            token_unref(d, d->syncfiles[i].token);
            memset(&d->syncfiles[i], 0, sizeof(d->syncfiles[i]));
        }
    }
    /* tokens owned by syncobjs */
    memset(d->tokens, 0, sizeof(d->tokens));
    if (d->stream_fd >= 0)
        close(d->stream_fd);
    d->stream_fd = -1;
    void *tracking = d->tracking;
    d->tracking = NULL;
    d->used = 0;
    return tracking;
}

void panfrost_kbase_close(int fd)
{
    pthread_mutex_lock(&g_lock);
    struct pf_dev *d = dev_get(fd);
    PFLOG("close fd %d dev %d%s", fd, d ? (int)(d - g_devs) : -1, d && d->fd != fd ? " (dup)" : "");
    if (!d || d->fd != fd) {
        /* not ours, or a dup: the device stays open on its own descriptor */
        pthread_mutex_unlock(&g_lock);
        close(fd);
        return;
    }
    void *tracking = dev_release_locked(d);
    pthread_mutex_unlock(&g_lock);
    if (tracking)
        munmap(tracking, 4096);
    close(fd);
}

struct panfrost_kbase_version *panfrost_kbase_get_version(int fd)
{
    struct panfrost_kbase_version *v = calloc(1, sizeof(*v));
    if (!v) {
        errno = ENOMEM;
        return NULL;
    }
    v->version_major = 1;
    v->version_minor = 1;
    v->version_patchlevel = 0;
    v->name = "panfrost-kbase";
    pthread_mutex_lock(&g_lock);
    struct pf_dev *d = dev_get(fd);
    u16 minor = d ? d->uk_minor : 0;
    pthread_mutex_unlock(&g_lock);
    if (minor >= 2) {
        v->date = "kbase r12p1 BASE_UK 10.2";
        v->desc = "Panfrost DRM ioctl compatibility on ARM kbase r12p1";
    } else {
        v->date = "kbase r7p0 BASE_UK 10.0";
        v->desc = "Panfrost DRM ioctl compatibility on ARM kbase r7p0";
    }
    return v;
}

void panfrost_kbase_free_version(struct panfrost_kbase_version *v)
{
    free(v);
}

/* ------------------------------------------------------------------ */
/* Panfrost ioctls                                                    */
/* ------------------------------------------------------------------ */
static int get_param_locked(struct pf_dev *d, struct drm_panfrost_get_param *a)
{
    if (a->pad != 0) {
        errno = EINVAL;
        return -1;
    }
    if (fetch_props(d) < 0)
        return -1;
    u64 val = 0;
    switch (a->param) {
    case DRM_PANFROST_PARAM_GPU_PROD_ID:
        val = rd32(d->props, PF_PROPS_CORE_PRODUCT_ID);
        break;
    case DRM_PANFROST_PARAM_GPU_REVISION: {
        u32 raw = rd32(d->props, PF_PROPS_RAW_GPU_ID);
        val = (raw & 0xFFFFu);
        break;
    }
    case DRM_PANFROST_PARAM_SHADER_PRESENT:
        val = rd64(d->props, PF_PROPS_RAW_SHADER_PRESENT);
        break;
    case DRM_PANFROST_PARAM_TILER_PRESENT:
        val = rd64(d->props, PF_PROPS_RAW_TILER_PRESENT);
        break;
    case DRM_PANFROST_PARAM_L2_PRESENT:
        val = rd64(d->props, PF_PROPS_RAW_L2_PRESENT);
        break;
    case DRM_PANFROST_PARAM_STACK_PRESENT:
        val = 0; /* not exposed by the r7p0 base_gpu_props structure */
        break;
    case DRM_PANFROST_PARAM_AS_PRESENT:
        val = rd32(d->props, PF_PROPS_RAW_AS_PRESENT);
        break;
    case DRM_PANFROST_PARAM_JS_PRESENT:
        val = rd32(d->props, PF_PROPS_RAW_JS_PRESENT);
        break;
    case DRM_PANFROST_PARAM_L2_FEATURES:
        val = rd32(d->props, PF_PROPS_RAW_L2_FEATURES);
        break;
    case DRM_PANFROST_PARAM_CORE_FEATURES:
        val = 0; /* absent in base_gpu_props; Mesa 20.3.4 does not use it */
        break;
    case DRM_PANFROST_PARAM_TILER_FEATURES:
        val = rd32(d->props, PF_PROPS_RAW_TILER_FEATURES);
        break;
    case DRM_PANFROST_PARAM_MEM_FEATURES:
        val = rd32(d->props, PF_PROPS_RAW_MEM_FEATURES);
        break;
    case DRM_PANFROST_PARAM_MMU_FEATURES:
        val = rd32(d->props, PF_PROPS_RAW_MMU_FEATURES);
        break;
    case DRM_PANFROST_PARAM_THREAD_FEATURES:
        val = rd32(d->props, PF_PROPS_RAW_THREAD_FEATURES);
        break;
    case DRM_PANFROST_PARAM_MAX_THREADS:
        val = rd32(d->props, PF_PROPS_THREAD_PROPS + 0);
        break;
    case DRM_PANFROST_PARAM_THREAD_MAX_WORKGROUP_SZ:
        val = rd32(d->props, PF_PROPS_THREAD_PROPS + 4);
        break;
    case DRM_PANFROST_PARAM_THREAD_MAX_BARRIER_SZ:
        val = rd32(d->props, PF_PROPS_THREAD_PROPS + 8);
        break;
    case DRM_PANFROST_PARAM_COHERENCY_FEATURES:
        if (d->uk_minor >= 2) {
            /* UK 10.2 GPU_PROPS raw+156 is coherency_mode, the selected
             * mode (COHERENCY_NONE = 31), not the raw coherency_features
             * bitmap that 10.0 returns.  The 10.2 UK interface does not
             * expose the raw bitmap; report a feature bit only for a
             * selected ACE_LITE (0) or ACE (1) mode. */
            u32 mode = rd32(d->props, PF_PROPS_RAW_COHERENCY_FEATURES);
            val = (mode <= 1) ? (1u << mode) : 0;
        } else {
            val = rd32(d->props, PF_PROPS_RAW_COHERENCY_FEATURES);
        }
        break;
    case DRM_PANFROST_PARAM_TEXTURE_FEATURES0:
    case DRM_PANFROST_PARAM_TEXTURE_FEATURES1:
    case DRM_PANFROST_PARAM_TEXTURE_FEATURES2:
    case DRM_PANFROST_PARAM_TEXTURE_FEATURES3: {
        uint32_t i = a->param - DRM_PANFROST_PARAM_TEXTURE_FEATURES0;
        if (i < 3)
            val = rd32(d->props, PF_PROPS_RAW_TEXTURE_FEATURES + i * 4);
        else
            val = 0;
        break;
    }
    case DRM_PANFROST_PARAM_JS_FEATURES0 ... DRM_PANFROST_PARAM_JS_FEATURES15: {
        uint32_t i = a->param - DRM_PANFROST_PARAM_JS_FEATURES0;
        if (i < 16)
            val = rd32(d->props, PF_PROPS_RAW_JS_FEATURES + i * 4);
        break;
    }
    case DRM_PANFROST_PARAM_NR_CORE_GROUPS:
        val = rd32(d->props, PF_PROPS_COHERENCY_NUM_CORE_GROUPS);
        break;
    case DRM_PANFROST_PARAM_THREAD_TLS_ALLOC:
        /* r7p0 has no TLS_ALLOC property; Mesa uses its Midgard default
         * (256) when this query fails, so return that same answer. */
        val = rd32(d->props, PF_PROPS_THREAD_PROPS + 0);
        break;
    default:
        errno = EINVAL;
        return -1;
    }
    a->value = val;
    return 0;
}

static int create_bo_locked(struct pf_dev *d, struct drm_panfrost_create_bo *a)
{
    if (a->size == 0 || a->pad != 0 ||
        (a->flags & ~(PANFROST_BO_NOEXEC | PANFROST_BO_HEAP | PANFROST_BO_WB_MMAP))) {
        errno = EINVAL;
        return -1;
    }
    if ((a->flags & PANFROST_BO_HEAP) && !(a->flags & PANFROST_BO_NOEXEC)) {
        errno = EINVAL;
        return -1;
    }
    uint64_t pages = ((uint64_t)a->size + 4095ULL) / 4096ULL;
    if (pages == 0 || pages > ((uint64_t)0xffffffffU)) {
        errno = EINVAL;
        return -1;
    }
    uint64_t bflags = PF_BASE_MEM_PROT_CPU_RD | PF_BASE_MEM_PROT_CPU_WR |
                      PF_BASE_MEM_PROT_GPU_RD | PF_BASE_MEM_PROT_GPU_WR;
    uint64_t commit = pages;
    uint64_t extent = 0;
    if (!(a->flags & PANFROST_BO_NOEXEC)) {
        if (a->flags & PANFROST_BO_HEAP) {
            errno = EINVAL;
            return -1;
        }
        bflags &= ~PF_BASE_MEM_PROT_GPU_WR;
        bflags |= PF_BASE_MEM_PROT_GPU_EX;
    }
    if (a->flags & PANFROST_BO_HEAP) {
        bflags |= PF_BASE_MEM_GROW_ON_GPF;
        commit = 0;
        extent = 1;
    }
    struct pf_uk_mem_alloc ma;
    memset(&ma, 0, sizeof(ma));
    ma.va_pages = pages;
    ma.commit_pages = commit;
    ma.extent = extent;
    ma.flags = bflags;
    if (uk_ioctl(d->fd, PF_KBASE_FUNC_MEM_ALLOC, &ma, sizeof(ma)) < 0)
        return -1;
    if (ma.gpu_va == 0) {
        errno = ENOMEM;
        return -1;
    }
    struct pf_bo *bo = NULL;
    for (int i = 0; i < MAX_BOS; i++) {
        if (!d->bo[i].used) {
            bo = &d->bo[i];
            break;
        }
    }
    if (!bo) {
        struct pf_uk_mem_free mf;
        memset(&mf, 0, sizeof(mf));
        mf.gpu_addr = ma.gpu_va;
        (void)uk_ioctl(d->fd, PF_KBASE_FUNC_MEM_FREE, &mf, sizeof(mf));
        errno = ENOMEM;
        return -1;
    }
    uint32_t handle = ++d->next_bo_handle;
    if (handle == 0)
        handle = ++d->next_bo_handle;
    memset(bo, 0, sizeof(*bo));
    bo->used = 1;
    bo->handle = handle;
    bo->gpu_va = ma.gpu_va;
    bo->size = a->size;
    bo->pages = pages;
    bo->flags = (uint32_t)ma.flags;
    bo->prime_fd = -1;
    a->handle = handle;
    a->offset = ma.gpu_va;
    PFLOG("create bo %u va 0x%llx size %u", handle, (unsigned long long)ma.gpu_va,
          (unsigned)a->size);
    return 0;
}

static int close_bo_locked(struct pf_dev *d, uint32_t handle)
{
    struct pf_bo *bo = bo_find(d, handle);
    if (!bo) {
        errno = ENOENT;
        return -1;
    }
    bo->handle = 0;
    bo->closing = 1;
    if (bo->pending == 0) {
        int r = bo_free_kernel(d, bo);
        bo_release_slot(d, bo);
        if (r < 0)
            return -1;
    }
    return 0;
}

static int submit_locked(struct pf_dev *d, struct drm_panfrost_submit *a)
{
    if (a->jc == 0 || (a->requirements & ~1u)) {
        errno = EINVAL;
        return -1;
    }
    struct pf_syncobj *out = NULL;
    if (a->out_sync != 0) {
        for (int i = 0; i < MAX_SYNCOBJS; i++) {
            if (d->sync[i].used && d->sync[i].handle == a->out_sync) {
                out = &d->sync[i];
                break;
            }
        }
        if (!out) {
            errno = ENODEV;
            return -1;
        }
    }

    struct pf_syncobj *ins[2] = { NULL, NULL };
    int nins = 0;
    if (a->in_sync_count != 0) {
        if (!a->in_syncs || a->in_sync_count > 16) {
            errno = EINVAL;
            return -1;
        }
        u32 *h = (u32 *)(uintptr_t)a->in_syncs;
        for (u32 i = 0; i < a->in_sync_count; i++) {
            struct pf_syncobj *s = NULL;
            for (int j = 0; j < MAX_SYNCOBJS; j++) {
                if (d->sync[j].used && d->sync[j].handle == h[i]) {
                    s = &d->sync[j];
                    break;
                }
            }
            if (!s) {
                errno = ENOENT;
                return -1;
            }
            if (nins < 2)
                ins[nins++] = s;
        }
    }

    uint32_t nb = a->bo_handle_count;
    u32 *handles = NULL;
    if (nb != 0) {
        if (!a->bo_handles || nb > 256) {
            errno = EINVAL;
            return -1;
        }
        handles = (u32 *)(uintptr_t)a->bo_handles;
    }

    int *bo_idx = NULL;
    int *bo_used = NULL;
    int nbo = 0;
    struct pf_base_external_resource *ext = NULL;
    int nextres = 0;
    if (nb) {
        bo_idx = calloc(nb, sizeof(int));
        bo_used = calloc(nb, sizeof(int));
        ext = calloc(nb, sizeof(*ext));
        if (!bo_idx || !bo_used || !ext) {
            free(bo_idx); free(bo_used); free(ext);
            errno = ENOMEM;
            return -1;
        }
    }
    for (uint32_t i = 0; i < nb; i++) {
        struct pf_bo *bo = bo_find(d, handles[i]);
        if (!bo) {
            free(bo_idx); free(bo_used); free(ext);
            errno = ENOENT;
            return -1;
        }
        int idx = bo_index(d, bo);
        int dup = 0;
        for (int j = 0; j < nbo; j++)
            if (bo_idx[j] == idx)
                dup = 1;
        if (!dup)
            bo_idx[nbo++] = idx;
        if (bo->imported) {
            /* one external resource per imported BO; duplicates are harmless
             * but kbase wants each resource listed at most once */
            int seen = 0;
            for (int j = 0; j < nextres; j++) {
                if (ext[j].ext_resource == bo->gpu_va)
                    seen = 1;
            }
            if (!seen)
                ext[nextres++].ext_resource = bo->gpu_va;
        }
        bo_used[i] = 1;
    }

    /* find a free atom number (0 is reserved as the dependency sentinel) */
    int anum = -1;
    for (int i = 1; i < 256; i++) {
        int busy = 0;
        for (int j = 0; j < MAX_ATOMS; j++)
            if (d->atoms[j].used && d->atoms[j].number == i) {
                busy = 1;
                break;
            }
        if (!busy) {
            anum = i;
            break;
        }
    }
    if (anum < 0) {
        pump_events(d);
        for (int i = 1; i < 256; i++) {
            int busy = 0;
            for (int j = 0; j < MAX_ATOMS; j++)
                if (d->atoms[j].used && d->atoms[j].number == i) {
                    busy = 1;
                    break;
                }
            if (!busy) { anum = i; break; }
        }
        if (anum < 0) {
            free(bo_idx); free(bo_used); free(ext);
            errno = EAGAIN;
            return -1;
        }
    }

    int deps[2] = { 0, 0 };
    int ndep = 0;
    for (int i = 0; i < nins; i++) {
        u64 tok = ins[i]->token;
        if (token_done(d, tok))
            continue;
        struct pf_atom *dep = NULL;
        for (int j = 0; j < MAX_ATOMS; j++) {
            if (d->atoms[j].used && d->atoms[j].token == tok) {
                dep = &d->atoms[j];
                break;
            }
        }
        if (dep && ndep < 2)
            deps[ndep++] = dep->number;
    }
    u8 dtype[2] = { PF_BASE_JD_DEP_TYPE_DATA, PF_BASE_JD_DEP_TYPE_DATA };
    if (d->last_gpu_atom && ndep < 2 &&
        !(ndep == 1 && deps[0] == d->last_gpu_atom)) {
        for (int j = 0; j < MAX_ATOMS; j++) {
            if (d->atoms[j].used && d->atoms[j].number == d->last_gpu_atom &&
                d->atoms[j].seq == d->last_gpu_seq) {
                dtype[ndep] = PF_BASE_JD_DEP_TYPE_ORDER;
                deps[ndep++] = d->last_gpu_atom;
                break;
            }
        }
    }

    struct pf_atom *aslot = NULL;
    for (int j = 0; j < MAX_ATOMS; j++) {
        if (!d->atoms[j].used) {
            aslot = &d->atoms[j];
            break;
        }
    }
    if (!aslot) {
        free(bo_idx); free(bo_used); free(ext);
        errno = ENOMEM;
        return -1;
    }

    u64 newtok = 0;
    u64 oldtok = out ? out->token : 0;
    if (out) {
        newtok = token_new(d, 0);
        if (!newtok) {
            free(bo_idx); free(bo_used); free(ext);
            errno = ENOMEM;
            return -1;
        }
        token_ref(d, newtok); /* second reference: atom holds it until event read */
        out->token = newtok;
    }

    memset(aslot, 0, sizeof(*aslot));
    aslot->used = 1;
    aslot->number = (uint8_t)anum;
    aslot->token = newtok;
    aslot->bos = malloc(sizeof(int) * (nbo ? nbo : 1));
    if (!aslot->bos) {
        aslot->used = 0;
        if (out) {
            out->token = oldtok;
            token_unref(d, newtok);
            token_unref(d, newtok);
        }
        free(bo_idx); free(bo_used); free(ext);
        errno = ENOMEM;
        return -1;
    }
    memcpy(aslot->bos, bo_idx, sizeof(int) * nbo);
    aslot->nbos = nbo;
    for (int j = 0; j < nbo; j++)
        d->bo[bo_idx[j]].pending++;

    struct pf_base_jd_atom_v2 atom;
    memset(&atom, 0, sizeof(atom));
    atom.jc = a->jc;
    atom.udata.blob[0] = newtok;
    atom.udata.blob[1] = 0;
    atom.extres_list.value = nextres ? (void *)ext : NULL;
    atom.nr_extres = (u16)nextres;
    atom.core_req = (u16)((a->requirements & 1u) ? PF_BASE_JD_REQ_FS
                                                : (PF_BASE_JD_REQ_CS | PF_BASE_JD_REQ_T));
    if (nextres)
        atom.core_req |= PF_BASE_JD_REQ_EXTERNAL_RESOURCES;
    for (int j = 0; j < 2; j++) {
        if (j < ndep) {
            atom.pre_dep[j].atom_id = (u8)deps[j];
            atom.pre_dep[j].dependency_type = dtype[j];
        } else {
            atom.pre_dep[j].atom_id = 0;
            atom.pre_dep[j].dependency_type = PF_BASE_JD_DEP_TYPE_INVALID;
        }
    }
    atom.atom_number = (u8)anum;
    atom.prio = 0; /* BASE_JD_PRIO_MEDIUM */
    atom.device_nr = 0;

    struct pf_uk_job_submit js;
    memset(&js, 0, sizeof(js));
    js.addr.value = &atom;
    js.nr_atoms = 1;
    js.stride = sizeof(atom);

    int r = uk_ioctl(d->fd, PF_KBASE_FUNC_JOB_SUBMIT, &js, sizeof(js));
    PFLOG("submit atom %d jc 0x%llx req 0x%x bos %d deps %d/%d -> %d", anum,
          (unsigned long long)a->jc, (unsigned)atom.core_req, nbo,
          atom.pre_dep[0].atom_id, atom.pre_dep[1].atom_id, r);
    if (r < 0) {
        int e = errno;
        if (out) {
            out->token = oldtok;
            token_unref(d, newtok);
            token_unref(d, newtok);
        }
        for (int j = 0; j < nbo; j++)
            d->bo[bo_idx[j]].pending--;
        free(aslot->bos);
        memset(aslot, 0, sizeof(*aslot));
        free(bo_idx); free(bo_used); free(ext);
        errno = e;
        return -1;
    }
    aslot->seq = ++d->atom_seq;
    d->last_gpu_atom = anum;
    d->last_gpu_seq = aslot->seq;
    if (out) {
        if (oldtok)
            token_unref(d, oldtok);
    }
    free(bo_idx);
    free(bo_used);
    free(ext);
    return 0;
}

static int wait_bo_locked(struct pf_dev *d, struct drm_panfrost_wait_bo *a)
{
    if (a->pad != 0) {
        errno = EINVAL;
        return -1;
    }
    struct pf_bo *bo = bo_find(d, a->handle);
    if (!bo) {
        errno = ENOENT;
        return -1;
    }
    int64_t timeout_ns = a->timeout_ns;
    for (;;) {
        pump_events(d);
        bo = bo_find(d, a->handle); /* another thread may have freed it while we slept */
        if (!bo || bo->pending == 0)
            return 0;
        if (timeout_ns == 0) {
            errno = ETIMEDOUT;
            return -1;
        }
        int64_t wait_ms = 20;
        if (timeout_ns != INT64_MAX) {
            struct timespec ts;
            clock_gettime(CLOCK_MONOTONIC, &ts);
            int64_t now = (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
            int64_t rem = timeout_ns - now;
            if (rem <= 0) {
                errno = ETIMEDOUT;
                return -1;
            }
            int64_t ms = (rem + 999999LL) / 1000000LL;
            if (ms < wait_ms)
                wait_ms = ms;
        }
        struct pollfd pfd;
        pfd.fd = d->fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        /* sleep without g_lock, so the process's other GL threads can run */
        pthread_mutex_unlock(&g_lock);
        int pr = poll(&pfd, 1, (int)wait_ms);
        pthread_mutex_lock(&g_lock);
        if (pr < 0 && errno != EINTR)
            return -1;
    }
}

static int syncobj_ready_locked(struct pf_dev *d, const uint32_t *handles,
                                uint32_t n, uint32_t flags, uint32_t *first)
{
    int all = (flags & PANFROST_KBASE_SYNCOBJ_WAIT_FLAGS_WAIT_ALL) != 0;
    int any = 0;
    for (uint32_t i = 0; i < n; i++) {
        struct pf_syncobj *s = NULL;
        for (int j = 0; j < MAX_SYNCOBJS; j++) {
            if (d->sync[j].used && d->sync[j].handle == handles[i]) {
                s = &d->sync[j];
                break;
            }
        }
        if (!s)
            return -2;
        if (token_done(d, s->token)) {
            if (first)
                *first = handles[i];
            any = 1;
            if (!all)
                return 1;
        } else if (all) {
            return 0;
        }
    }
    return all ? 1 : any;
}

static int syncobj_wait_locked(struct pf_dev *d, const uint32_t *handles,
                               uint32_t n, int64_t timeout_ns, uint32_t flags,
                               uint32_t *first)
{
    if (n == 0) {
        errno = EINVAL;
        return -1;
    }
    if (flags & ~(PANFROST_KBASE_SYNCOBJ_WAIT_FLAGS_WAIT_ALL |
                  PANFROST_KBASE_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT)) {
        errno = EINVAL;
        return -1;
    }
    for (;;) {
        pump_events(d);
        int r = syncobj_ready_locked(d, handles, n, flags, first);
        if (r == 1)
            return 0;
        if (r == -2) {
            errno = ENOENT;
            return -1;
        }
        if (timeout_ns == 0) {
            errno = ETIMEDOUT;
            return -1;
        }
        int64_t wait_ms = 20;
        if (timeout_ns != INT64_MAX) {
            struct timespec ts;
            clock_gettime(CLOCK_MONOTONIC, &ts);
            int64_t now = (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
            int64_t rem = timeout_ns - now;
            if (rem <= 0) {
                errno = ETIMEDOUT;
                return -1;
            }
            int64_t ms = (rem + 999999LL) / 1000000LL;
            if (ms < wait_ms)
                wait_ms = ms;
        }
        struct pollfd pfd;
        pfd.fd = d->fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        /* sleep without g_lock, so the process's other GL threads can run */
        pthread_mutex_unlock(&g_lock);
        int pr = poll(&pfd, 1, (int)wait_ms);
        pthread_mutex_lock(&g_lock);
        if (pr < 0 && errno != EINTR)
            return -1;
    }
}

static int syncobj_create_locked(struct pf_dev *d, uint32_t flags, uint32_t *h)
{
    if (flags & ~PANFROST_KBASE_SYNCOBJ_CREATE_SIGNALED) {
        errno = EINVAL;
        return -1;
    }
    struct pf_syncobj *s = NULL;
    for (int i = 0; i < MAX_SYNCOBJS; i++) {
        if (!d->sync[i].used) {
            s = &d->sync[i];
            break;
        }
    }
    if (!s) {
        errno = ENOMEM;
        return -1;
    }
    u32 handle = ++d->next_syncobj;
    if (handle == 0)
        handle = ++d->next_syncobj;
    u64 tok = 0;
    if (!(flags & PANFROST_KBASE_SYNCOBJ_CREATE_SIGNALED)) {
        tok = token_new(d, 0);
        if (!tok) {
            errno = ENOMEM;
            return -1;
        }
    }
    memset(s, 0, sizeof(*s));
    s->used = 1;
    s->handle = handle;
    s->token = tok;
    *h = handle;
    return 0;
}

static int syncobj_destroy_locked(struct pf_dev *d, uint32_t handle)
{
    for (int i = 0; i < MAX_SYNCOBJS; i++) {
        if (d->sync[i].used && d->sync[i].handle == handle) {
            if (d->sync[i].token)
                token_unref(d, d->sync[i].token);
            memset(&d->sync[i], 0, sizeof(d->sync[i]));
            return 0;
        }
    }
    errno = ENOENT;
    return -1;
}

static struct pf_syncobj *syncobj_find(struct pf_dev *d, uint32_t handle)
{
    for (int i = 0; i < MAX_SYNCOBJS; i++)
        if (d->sync[i].used && d->sync[i].handle == handle)
            return &d->sync[i];
    return NULL;
}

/* Real sync files from kbase (CONFIG_SYNC): a soft FENCE_TRIGGER atom that
 * waits for the job behind the token; the kernel signals the fence when that
 * job is done, so consumers (composer, screencap) really wait for the GPU. */
struct pf_base_fence { int32_t fd; int32_t stream_fd; };
struct pf_uk_stream_create {
    union pf_uk_header header;
    char name[32];
    int32_t fd;
    u32 padding;
};

static int atom_number_free(struct pf_dev *d)
{
    for (int i = 1; i < 256; i++) {
        int busy = 0;
        for (int j = 0; j < MAX_ATOMS; j++)
            if (d->atoms[j].used && d->atoms[j].number == i) {
                busy = 1;
                break;
            }
        if (!busy)
            return i;
    }
    return -1;
}

static int fence_for_token_locked(struct pf_dev *d, u64 tok)
{
    if (d->stream_fd < 0) {
        struct pf_uk_stream_create sc;
        memset(&sc, 0, sizeof(sc));
        strcpy(sc.name, "panfrost");
        if (uk_ioctl(d->fd, PF_KBASE_FUNC_STREAM_CREATE, &sc, sizeof(sc)) < 0)
            return -1;
        if (sc.fd < 0) {
            errno = EINVAL;
            return -1;
        }
        d->stream_fd = sc.fd;
    }
    int dep = 0;
    if (!token_done(d, tok)) {
        for (int j = 0; j < MAX_ATOMS; j++)
            if (d->atoms[j].used && d->atoms[j].token == tok) {
                dep = d->atoms[j].number;
                break;
            }
    }
    int anum = atom_number_free(d);
    if (anum < 0) {
        pump_events(d);
        anum = atom_number_free(d);
    }
    struct pf_atom *aslot = NULL;
    for (int j = 0; j < MAX_ATOMS && anum >= 0; j++)
        if (!d->atoms[j].used) {
            aslot = &d->atoms[j];
            break;
        }
    if (!aslot) {
        errno = EAGAIN;
        return -1;
    }
    memset(aslot, 0, sizeof(*aslot));
    aslot->used = 1;
    aslot->number = (uint8_t)anum;

    struct pf_base_fence f;
    f.fd = -1;
    f.stream_fd = d->stream_fd;
    struct pf_base_jd_atom_v2 atom;
    memset(&atom, 0, sizeof(atom));
    atom.jc = (u64)(uintptr_t)&f;
    atom.core_req = (u16)PF_BASE_JD_REQ_SOFT_FENCE_TRIGGER;
    if (dep) {
        atom.pre_dep[0].atom_id = (u8)dep;
        atom.pre_dep[0].dependency_type = PF_BASE_JD_DEP_TYPE_ORDER;
    }
    atom.atom_number = (u8)anum;

    struct pf_uk_job_submit js;
    memset(&js, 0, sizeof(js));
    js.addr.value = &atom;
    js.nr_atoms = 1;
    js.stride = sizeof(atom);
    int r = uk_ioctl(d->fd, PF_KBASE_FUNC_JOB_SUBMIT, &js, sizeof(js));
    PFLOG("fence atom %d after %d -> %d fd %d", anum, dep, r, f.fd);
    if (r < 0 || f.fd < 0) {
        memset(aslot, 0, sizeof(*aslot));
        if (r == 0)
            errno = EINVAL;
        return -1;
    }
    return f.fd;
}

static int syncobj_export_locked(struct pf_dev *d, uint32_t handle, int *outfd)
{
    struct pf_syncobj *s = syncobj_find(d, handle);
    if (!s) {
        errno = ENOENT;
        return -1;
    }
    int kfd = fence_for_token_locked(d, s->token);
    if (kfd >= 0) {
        *outfd = kfd;
        return 0;
    }
    PFLOG("kbase fence failed (%d), exporting a placeholder", errno);
    int fd = open("/dev/null", O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        int p[2];
        if (pipe(p) < 0)
            return -1;
        close(p[0]);
        fd = p[1];
    }
    struct pf_syncfile *sf = NULL;
    for (int i = 0; i < MAX_SYNCFILES; i++) {
        if (!d->syncfiles[i].used) {
            sf = &d->syncfiles[i];
            break;
        }
    }
    if (!sf) {
        close(fd);
        errno = ENOMEM;
        return -1;
    }
    sf->used = 1;
    sf->fd = fd;
    sf->token = s->token;
    token_ref(d, sf->token);
    *outfd = fd;
    return 0;
}

static int syncobj_import_locked(struct pf_dev *d, uint32_t handle, int sync_fd)
{
    struct pf_syncobj *s = syncobj_find(d, handle);
    if (!s) {
        errno = ENOENT;
        return -1;
    }
    struct pf_syncfile *sf = NULL;
    for (int i = 0; i < MAX_SYNCFILES; i++) {
        if (d->syncfiles[i].used && d->syncfiles[i].fd == sync_fd) {
            sf = &d->syncfiles[i];
            break;
        }
    }
    if (!sf) {
        errno = EINVAL;
        return -1;
    }
    u64 tok = sf->token;
    if (s->token)
        token_unref(d, s->token);
    s->token = tok;
    token_ref(d, tok);
    token_unref(d, tok);
    memset(sf, 0, sizeof(*sf));
    return 0;
}

int panfrost_kbase_ioctl(int fd, unsigned long request, void *arg)
{
    if (!arg) {
        errno = EFAULT;
        return -1;
    }
    pthread_mutex_lock(&g_lock);
    struct pf_dev *d = dev_get(fd);
    if (!d) {
        pthread_mutex_unlock(&g_lock);
        PFLOG("ioctl 0x%lx on unknown fd %d", request, fd);
        errno = EBADF;
        return -1;
    }
    int r = -1;
    switch (request) {
    case PF_DRM_IOCTL_PANFROST_GET_PARAM:
        r = get_param_locked(d, (struct drm_panfrost_get_param *)arg);
        break;
    case PF_DRM_IOCTL_PANFROST_CREATE_BO:
        r = create_bo_locked(d, (struct drm_panfrost_create_bo *)arg);
        break;
    case PF_DRM_IOCTL_PANFROST_MMAP_BO: {
        struct drm_panfrost_mmap_bo *a = arg;
        if (a->flags != 0) {
            errno = EINVAL;
            r = -1;
            break;
        }
        struct pf_bo *bo = bo_find(d, a->handle);
        if (!bo) {
            errno = ENOENT;
            r = -1;
            break;
        }
        if (bo->flags & PF_BASE_MEM_GROW_ON_GPF) {
            errno = EINVAL;
            r = -1;
            break;
        }
        a->offset = bo->gpu_va;
        r = 0;
        break;
    }
    case PF_DRM_IOCTL_PANFROST_GET_BO_OFFSET: {
        struct drm_panfrost_get_bo_offset *a = arg;
        struct pf_bo *bo = bo_find(d, a->handle);
        if (!bo) {
            errno = ENOENT;
            r = -1;
            break;
        }
        a->offset = bo->gpu_va;
        r = 0;
        break;
    }
    case PF_DRM_IOCTL_PANFROST_SUBMIT:
        r = submit_locked(d, (struct drm_panfrost_submit *)arg);
        break;
    case PF_DRM_IOCTL_PANFROST_WAIT_BO:
        r = wait_bo_locked(d, (struct drm_panfrost_wait_bo *)arg);
        break;
    case PF_DRM_IOCTL_PANFROST_MADVISE: {
        struct drm_panfrost_madvise *a = arg;
        if (a->madv != PANFROST_MADV_WILLNEED && a->madv != PANFROST_MADV_DONTNEED) {
            errno = EINVAL;
            r = -1;
            break;
        }
        struct pf_bo *bo = bo_find(d, a->handle);
        if (!bo) {
            errno = ENOENT;
            r = -1;
            break;
        }
        /* kbase has no reclaim/shrinker interface; backing pages are never
         * dropped behind the client's back, so they are always retained. */
        a->retained = 1;
        r = 0;
        break;
    }
    case PF_DRM_IOCTL_GEM_CLOSE: {
        struct drm_gem_close *a = arg;
        r = close_bo_locked(d, a->handle);
        break;
    }
    case PF_DRM_IOCTL_PRIME_HANDLE_TO_FD: {
        struct drm_prime_handle *a = arg;
        struct pf_bo *bo = bo_find(d, a->handle);
        if (!bo) {
            errno = ENOENT;
            r = -1;
            break;
        }
        if (!bo->imported || bo->prime_fd < 0) {
            /* kbase r7p0 has no native-allocation export interface */
            errno = EOPNOTSUPP;
            r = -1;
            break;
        }
        int nfd = fcntl(bo->prime_fd, F_DUPFD_CLOEXEC, 0);
        if (nfd < 0) {
            r = -1;
            break;
        }
        a->fd = nfd;
        r = 0;
        break;
    }
    case PF_DRM_IOCTL_PRIME_FD_TO_HANDLE: {
        struct drm_prime_handle *a = arg;
        r = import_fd_locked(d, a->fd, &a->handle);
        break;
    }
    default:
        errno = ENOTTY;
        r = -1;
        break;
    }
    int e = errno;
    pthread_mutex_unlock(&g_lock);
    if (r < 0) {
        PFLOG("ioctl 0x%lx fd %d failed: errno %d", request, fd, e);
        errno = e;
    }
    return r;
}

int panfrost_kbase_prime_fd_to_handle(int fd, int prime_fd, uint32_t *handle)
{
    if (!handle) {
        errno = EFAULT;
        return -1;
    }
    pthread_mutex_lock(&g_lock);
    struct pf_dev *d = dev_get(fd);
    if (!d) {
        pthread_mutex_unlock(&g_lock);
        errno = EBADF;
        return -1;
    }
    int r = import_fd_locked(d, prime_fd, handle);
    pthread_mutex_unlock(&g_lock);
    return r;
}

int panfrost_kbase_syncobj_create(int fd, uint32_t flags, uint32_t *handle)
{
    if (!handle) {
        errno = EFAULT;
        return -1;
    }
    pthread_mutex_lock(&g_lock);
    struct pf_dev *d = dev_get(fd);
    if (!d) {
        pthread_mutex_unlock(&g_lock);
        errno = EBADF;
        return -1;
    }
    int r = syncobj_create_locked(d, flags, handle);
    pthread_mutex_unlock(&g_lock);
    return r;
}

int panfrost_kbase_syncobj_destroy(int fd, uint32_t handle)
{
    pthread_mutex_lock(&g_lock);
    struct pf_dev *d = dev_get(fd);
    if (!d) {
        pthread_mutex_unlock(&g_lock);
        errno = EBADF;
        return -1;
    }
    int r = syncobj_destroy_locked(d, handle);
    pthread_mutex_unlock(&g_lock);
    return r;
}

int panfrost_kbase_syncobj_wait(int fd, const uint32_t *handles,
                                uint32_t num_handles, int64_t timeout_ns,
                                uint32_t flags, uint32_t *first_signaled)
{
    if (!handles) {
        errno = EFAULT;
        return -1;
    }
    pthread_mutex_lock(&g_lock);
    struct pf_dev *d = dev_get(fd);
    if (!d) {
        pthread_mutex_unlock(&g_lock);
        errno = EBADF;
        return -1;
    }
    int r = syncobj_wait_locked(d, handles, num_handles, timeout_ns, flags,
                                first_signaled);
    pthread_mutex_unlock(&g_lock);
    return r;
}

int panfrost_kbase_syncobj_export_sync_file(int fd, uint32_t handle,
                                            int *sync_file_fd)
{
    if (!sync_file_fd) {
        errno = EFAULT;
        return -1;
    }
    pthread_mutex_lock(&g_lock);
    struct pf_dev *d = dev_get(fd);
    if (!d) {
        pthread_mutex_unlock(&g_lock);
        errno = EBADF;
        return -1;
    }
    int r = syncobj_export_locked(d, handle, sync_file_fd);
    pthread_mutex_unlock(&g_lock);
    return r;
}

int panfrost_kbase_syncobj_import_sync_file(int fd, uint32_t handle,
                                            int sync_file_fd)
{
    pthread_mutex_lock(&g_lock);
    struct pf_dev *d = dev_get(fd);
    if (!d) {
        pthread_mutex_unlock(&g_lock);
        errno = EBADF;
        return -1;
    }
    int ours = 0;
    for (int i = 0; i < MAX_SYNCFILES; i++)
        if (d->syncfiles[i].used && d->syncfiles[i].fd == sync_file_fd)
            ours = 1;
    if (ours) {
        int r = syncobj_import_locked(d, handle, sync_file_fd);
        pthread_mutex_unlock(&g_lock);
        return r;
    }
    pthread_mutex_unlock(&g_lock);

    /* a real sync file (ours from kbase, or another driver's): wait for it on
     * the CPU without the global lock, then the syncobj is signalled */
    struct pollfd pq;
    pq.fd = sync_file_fd;
    pq.events = POLLIN;
    pq.revents = 0;
    while (poll(&pq, 1, 3000) < 0 && errno == EINTR)
        ;
    pthread_mutex_lock(&g_lock);
    d = dev_get(fd);
    struct pf_syncobj *s = d ? syncobj_find(d, handle) : NULL;
    if (!s) {
        pthread_mutex_unlock(&g_lock);
        errno = d ? ENOENT : EBADF;
        return -1;
    }
    if (s->token)
        token_unref(d, s->token);
    s->token = 0;
    pthread_mutex_unlock(&g_lock);
    return 0;
}
