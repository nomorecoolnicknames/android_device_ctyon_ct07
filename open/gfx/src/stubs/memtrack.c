/*
 * memtrack.c - replacement for /system/lib/hw/memtrack.mt6737t.so.
 *
 * Written against the phone's blob, not against a guess: the disassembly of
 * /system/lib/hw/memtrack.mt6737t.so (Thumb; function entries from
 * `readelf -sW`) and the kernel side in ref318 give the layout below, and
 * tests/t6-memtrack/run.sh compares this file with the blob under an
 * LD_PRELOAD stand-in for the two debugfs files, which do not exist here.
 *
 * THE MODULE (all addresses in the blob)
 *   HMI at 0x5004, 136 bytes: 128-byte hw_module_t + init + getMemory. So the
 *   module has exactly two methods in both hardware/memtrack.h generations;
 *   there is no getGfxMemory anywhere (that name does not exist in either
 *   header - the blob's per-type workers are plain functions, below).
 *     tag 0x48574d54, module_api_version 1, hal_api_version 0x0100,
 *     id "memtrack", name "MediaTek Memory Tracker HAL" (0x29e9),
 *     author "The Android Open Source Project" (0x2a05),
 *     methods -> a hw_module_methods_t whose open is NULL (0x50a0, .bss, never
 *     written), which is what android.hardware.memtrack@1.0-impl takes to mean
 *     "the module itself is the memtrack_module_t".
 *     init = mtk_memtrack_init (0xcd9), getMemory = mtk_memtrack_get_memory
 *     (0xce7).
 *
 *   mtk_memtrack_init calls gl_memtrack_init then graphic_memtrack_init (both
 *   are the same `movs r0,#0; bx lr` at 0xfb1) and returns 0.
 *
 *   mtk_memtrack_get_memory(module, pid, type, records, num_records) forwards
 *   (pid, type, records, num_records) to the worker and returns:
 *     type 1 (MEMTRACK_TYPE_GL)        -> gl_memtrack_get_memory (0xfb5)
 *     type 2 (MEMTRACK_TYPE_GRAPHICS)  -> graphic_memtrack_get_memory (0xd95)
 *     anything else                    -> -EINVAL (mvn r0,#0x15 at 0xcfe),
 *                                         *num_records and records untouched.
 *
 * GL: /sys/kernel/debug/mali0/gpu_memory, fopen(..., "r") at 0xfe8.
 *   Lines from mali-r7p0 mali_kbase_gpu_memory_debugfs.c: the device line is
 *   "%-16s  %10u", each kbase context is "  %s-0x%p %10u %10u" =
 *   "<name> <used_pages> <tgid>". The blob
 *     - sets *num_records = 2 unconditionally, keeps n = min(in, 2), and
 *       returns 0 without reading anything when n == 0 (0xfc8..0xfde),
 *     - returns -errno and touches no record if the open fails,
 *     - copies min(n,2) 8-byte records out of record_templates (0x5088),
 *     - skips a line unless it starts with two spaces (0x101e/0x1024) and
 *       sscanf("  %*s %u %u") returns 2,
 *     - stops at the FIRST line whose second field equals the pid: it writes
 *       records[0].size_in_bytes = 0, and if n == 2 records[1].size_in_bytes =
 *       pages << 12 (0x105e..0x1064), then fclose and return 0. Later lines are
 *       not read; pages << 12 is a 32-bit shift, so it wraps.
 *   The two records are { 0, 0x122 } and { pages<<12, 0x124 }.
 *
 * GRAPHICS: /d/ion/clients/ is a *directory* whose entries ion.c names
 *   "%u-%d" of the group leader pid (ion_open -> ion_client_create), e.g.
 *   "1234-0". The blob
 *     - sets *num_records = 1 and returns 0 when the caller passed 0,
 *     - walk_dir() (0xd05, exported as travel_dir) memsets the 64 KB global
 *       filename, zeroes file_num, opendir()s dir_path ("/d/ion/clients/",
 *       0x2ad0), logs "open dir: %s.\n" at ERROR and returns -1 when the
 *       opendir fails, and otherwise copies every entry that does not start
 *       with '.' into filename[i*256],
 *     - the caller ignores that result: a failed opendir just means no
 *       matches, so GRAPHICS never returns an error for a missing debugfs,
 *     - picks the entries whose name, cut at the first '-' (strtok) and read
 *       with atoi(), equals the pid and is not 0 - so pid 0 and kernel-side
 *       names like "mali-0" never match,
 *     - opens each match as "/d/ion/clients/<entry>" and, per line, runs
 *       sscanf("%s %d %8zu %d\n") requiring all four fields and the first
 *       token to be exactly "ion_mm_heap", then adds size / handle_count
 *       (udiv, so a zero divisor adds 0) and logs
 *       "%s match %d: %s : %d %d %zu %d %d\n" at INFO,
 *     - a failed open returns -errno after logging
 *       "%s error to open /sys/kernel/debug/ion/clients/%d: %s\n" at ERROR,
 *     - finally records[0] = { total, 0x14c } and *num_records = 1, return 0.
 *   ref318's ion.c prints the heap name with "%16.s" - precision 0 - so the
 *   per-handle lines start with the pid and the first token is never
 *   "ion_mm_heap", and the per-heap total lines end the name with ':'. With
 *   that kernel the blob therefore always answers 0 for GRAPHICS; with a
 *   kernel that prints "%16s" it sums size/handle_count. Both are reproduced
 *   verbatim here, and both are tested (scenarios "kernel" and "named").
 *
 * Record flags. The blob's three constants are 0x122, 0x124 and 0x14c, and
 * they are copied here as they are. They are the 2016 (Android 6-era)
 * hardware/memtrack.h numbering, where 0x100 is SMAPS_ACCOUNTED; Android 11
 * renumbers the flags (SMAPS_ACCOUNTED becomes 1<<1). Only bit 2 is read by
 * either tree's libmemtrack - it selects the records whose size counts as PSS
 * (SMAPS_UNACCOUNTED in Android 11, SHARED_PSS in the 2016 header) - and the
 * blob's values already have bit 2 where the sum belongs (0x124, 0x14c) and
 * not where it does not (0x122). Emitting them unchanged is therefore both
 * what the blob answers and what the Android 11 framework expects to see.
 *
 * What this file deliberately does not reproduce, because the blob corrupts
 * memory there: more than 151 matching ion entries (the blob's 0x10400-byte
 * slot array), more than 256 directory entries (its 64 KB filename), and a
 * NULL records pointer with *num_records != 0 (the blob writes through it).
 * The bounds are enforced here instead.
 */
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <hardware/hardware.h>
#include <hardware/memtrack.h>
#include <log/log.h>

#define MALI_GPU_MEMORY "/sys/kernel/debug/mali0/gpu_memory"
#define ION_CLIENTS_PATH "/d/ion/clients/%s"
#define LOG_TAG_GRAPHIC "memtrack_graphic"
#define FUNC_GRAPHIC "graphic_memtrack_get_memory"

/* Slots the blob reserves: 0x10400/256 = 260 names of 256 bytes on the stack,
 * and 64 KB of .bss for the directory listing. */
#define SLOT_LEN 256
#define MAX_SLOTS 260
#define MAX_NAMES 256
#define LINE_LEN 1024

/* The blob's record templates (0x5088) and the flags of GRAPHICS, verbatim. */
#define FLAG_RECORD_0 0x122u
#define FLAG_RECORD_1 0x124u
#define FLAG_GRAPHICS 0x14cu

/* The blob's exported data. dir_path is a pointer variable in .data, file_num
 * is the number of entries the last walk found, and filename holds them 256
 * bytes apart; nothing outside the module reads them, but they are part of the
 * object's symbol table and are kept with the same sizes. */
char *dir_path = (char *)"/d/ion/clients/";
int file_num;
char filename[65536];
struct memtrack_record record_templates[2] = {
    {.size_in_bytes = 0, .flags = FLAG_RECORD_0},
    {.size_in_bytes = 0, .flags = FLAG_RECORD_1},
};

int graphic_memtrack_get_memory(pid_t pid, int type, struct memtrack_record *records,
                                size_t *num_records);

/* 0xd05. Returns 0 on success, -1 when the directory cannot be opened; the
 * only caller ignores it (see graphic_memtrack_get_memory). */
int travel_dir(void) {
    DIR *d;
    struct dirent *e;

    memset(filename, 0, sizeof(filename));
    file_num = 0;
    d = opendir(dir_path);
    if (d == NULL) {
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG_GRAPHIC, "open dir: %s.\n", dir_path);
        return -1;
    }
    while ((e = readdir(d)) != NULL) {
        char *slot;

        if (e->d_name[0] == '.') continue;
        if (file_num >= MAX_NAMES) continue;
        slot = filename + (size_t)file_num * SLOT_LEN;
        strcpy(slot, e->d_name);
        file_num++;
    }
    closedir(d);
    return 0;
}

int gl_memtrack_init(void) {
    return 0;
}

int graphic_memtrack_init(void) {
    return 0;
}

int mtk_memtrack_init(const struct memtrack_module *module) {
    (void)module;
    gl_memtrack_init();
    graphic_memtrack_init();
    return 0;
}

/* 0xfb5 */
int gl_memtrack_get_memory(pid_t pid, int type, struct memtrack_record *records,
                           size_t *num_records) {
    FILE *f;
    char line[LINE_LEN];
    size_t n = *num_records;

    (void)type;
    if (n > 2) n = 2;
    *num_records = 2;
    if (n == 0) return 0;

    f = fopen(MALI_GPU_MEMORY, "r");
    if (f == NULL) return -errno;

    memcpy(records, record_templates, n * sizeof(record_templates[0]));
    while (fgets(line, sizeof(line), f) != NULL) {
        unsigned int pages, tgid;

        if (line[0] != ' ' || line[1] != ' ') continue;
        if (sscanf(line, "  %*s %u %u", &pages, &tgid) != 2) continue;
        if ((unsigned int)pid != tgid) continue; /* raw bit compare, as the blob */
        records[0].size_in_bytes = 0;
        if (n == 2) records[1].size_in_bytes = (size_t)(unsigned int)(pages << 12);
        break; /* the blob stops at the first match, it does not sum */
    }
    fclose(f);
    return 0;
}

/* 0xd95 */
int graphic_memtrack_get_memory(pid_t pid, int type, struct memtrack_record *records,
                                size_t *num_records) {
    static char slots[MAX_SLOTS][SLOT_LEN];
    size_t nslots = 0;
    size_t total = 0;
    int i;

    (void)type;
    if (*num_records == 0) {
        *num_records = 1;
        return 0;
    }

    travel_dir(); /* result ignored, as in the blob */

    for (i = 0; i < file_num && i < MAX_NAMES; i++) {
        char tmp[LINE_LEN];
        const char *name = filename + (size_t)i * SLOT_LEN;

        int v;

        snprintf(tmp, sizeof(tmp), "%s", name);
        strtok(tmp, "-");
        v = atoi(tmp);
        if (v == 0 || v != (int)pid) continue;
        if (nslots >= MAX_SLOTS) break;
        snprintf(slots[nslots], SLOT_LEN, "%s", name);
        nslots++;
    }

    for (i = 0; i < (int)nslots; i++) {
        char path[LINE_LEN];
        char line[LINE_LEN];
        FILE *f;

        snprintf(path, sizeof(path), ION_CLIENTS_PATH, slots[i]);
        f = fopen(path, "r");
        if (f == NULL) {
            int e = errno;

            __android_log_print(ANDROID_LOG_ERROR, LOG_TAG_GRAPHIC,
                                "%s error to open /sys/kernel/debug/ion/clients/%d: %s\n",
                                FUNC_GRAPHIC, (int)pid, strerror(e));
            return -e;
        }
        while (fgets(line, sizeof(line), f) != NULL) {
            char token[LINE_LEN];
            int id = 0;
            size_t size = 0;
            int count = 0;

            if (sscanf(line, "%s %d %8zu %d\n", token, &id, &size, &count) != 4) continue;
            if (strcmp(token, "ion_mm_heap") != 0) continue;
            /* udiv: a zero divisor contributes 0, it does not trap */
            if (count != 0) total += size / (unsigned int)count;
            __android_log_print(ANDROID_LOG_INFO, LOG_TAG_GRAPHIC,
                                "%s match %d: %s : %d %d %zu %d %d\n", FUNC_GRAPHIC, 4, line,
                                (int)pid, id, size, count, (int)total);
        }
        fclose(f);
    }

    if (*num_records != 0) {
        records[0].size_in_bytes = total;
        records[0].flags = FLAG_GRAPHICS;
    }
    *num_records = 1;
    return 0;
}

/* 0xce7 */
int mtk_memtrack_get_memory(const struct memtrack_module *module, pid_t pid, int type,
                            struct memtrack_record *records, size_t *num_records) {
    (void)module;
    switch (type) {
    case MEMTRACK_TYPE_GL:
        return gl_memtrack_get_memory(pid, type, records, num_records);
    case MEMTRACK_TYPE_GRAPHICS:
        return graphic_memtrack_get_memory(pid, type, records, num_records);
    default:
        return -EINVAL;
    }
}

static struct hw_module_methods_t memtrack_module_methods = {
    .open = NULL,
};

struct memtrack_module HAL_MODULE_INFO_SYM = {
    .common =
        {
            .tag = HARDWARE_MODULE_TAG,
            .module_api_version = MEMTRACK_MODULE_API_VERSION_0_1,
            .hal_api_version = HARDWARE_HAL_API_VERSION,
            .id = MEMTRACK_HARDWARE_MODULE_ID,
            .name = "MediaTek Memory Tracker HAL",
            .author = "The Android Open Source Project",
            .methods = &memtrack_module_methods,
        },
    .init = mtk_memtrack_init,
    .getMemory = mtk_memtrack_get_memory,
};
