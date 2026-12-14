/*
 * libccci_util - the parts of the MediaTek CCCI userspace support library that
 * other blobs still bind to.  See spec/libccci_util.SPEC.md.
 *
 * Export map (kept binary compatible with lib/libccci_util.so):
 *   query_kcfg_setting, query_prj_cfg_setting, __xlog_buf_printf,
 *   property_get, property_set, property_get_bool, property_get_int32,
 *   property_get_int64, property_list
 */
#ifndef CCCI_UTIL_H
#define CCCI_UTIL_H

#include <stdint.h>
#include <sys/cdefs.h>
#include <sys/system_properties.h>

#include <log/log.h>

#define CCCI_LOG(prio, ...) __android_log_print(prio, "ccci_lib", __VA_ARGS__)

__BEGIN_DECLS

/*
 * cutils wrappers carried by the stock library.  The declared types are the
 * ones the stock binary implements (property_get_bool takes and returns int,
 * property_list returns int), not the int8_t/void variants some trees ship.
 */
int property_get(const char *key, char *value, const char *default_value);
int property_set(const char *key, const char *value);
int property_get_bool(const char *key, int default_value);
int32_t property_get_int32(const char *key, int32_t default_value);
int64_t property_get_int64(const char *key, int64_t default_value);
int property_list(void (*propfn)(const char *key, const char *value, void *cookie),
		  void *cookie);

/* sysfs file written by the kernel's ccci_util (ccci_util_lib_sys.c:503) */
#define CCCI_KCFG_PATH "/sys/kernel/ccci/kcfg_setting"

/*
 * Returns 0 when name was found and buf holds the value, -1 when it was not
 * found (or the file could not be opened), -2 when the read buffer could not be
 * allocated, -3 when read() failed.
 */
int query_kcfg_setting(const char *name, char *buf, int len);

/*
 * Returns 0 on success and -1 for an unknown name or a property that is not
 * "1".  Known names: BOOTUP_MODE_SLOT1, BOOTUP_MODE_SLOT2, MTK_IMS_SUPPORT,
 * MTK_VOLTE_SUPPORT.
 */
int query_prj_cfg_setting(const char *name, char *buf, int len);

/* MTK xlog record; prio is the Android log priority of the message. */
struct xlog_record {
	const char *tag_str;
	const char *fmt_str;
	int prio;
};

/*
 * Log through the xlog level filter.  Returns -1 when the message is filtered
 * out, otherwise the result of the write.
 */
int __xlog_buf_printf(int log_id, const struct xlog_record *rec, ...);

__END_DECLS

#endif
