/*
 * __xlog_buf_printf - MTK's xlog entry point on top of liblog.
 *
 * The level lookup is the one the stock library has: the packed tag levels come
 * from /proc/xlog/setfil (open, ioctl 13, close) and fall back to the default
 * 0x00223222 when the node is missing or the ioctl fails. The node does exist
 * on this tree - drivers/misc/mediatek/xlog is built because
 * CONFIG_HAVE_XLOG_SUPPORT defaults to y and the defconfig does not override
 * it - and xlog_ioctl(XLOGF_GET_LEVEL) copies xlog_global_tag_level, which
 * xlog_filter_init() sets to XLOGF_DEFAULT_LEVEL (xlog_filter.c:20, :355).
 *
 * What is not reproduced: the per-tag table behind the same mmap
 * (xlogf_tag_set_level / XLOGF_TAG_SET_LEVEL) and the write back end, which the
 * stock implements as /dev/pmsg0 records and which here goes through liblog.
 * No blob on this device calls the tag-level functions and nothing sets a tag
 * level, so both differences are latent; see spec/libccci_util.SPEC.md.
 */
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <log/log.h>

#include "ccci_util.h"

#define XLOG_LEVEL_FILE  "/proc/xlog/setfil"
/* XLOGF_GET_LEVEL (xlog_internal.h:17): copy xlog_global_tag_level to user */
#define XLOG_GET_LEVEL   13
/* XLOGF_DEFAULT_LEVEL (xlog_internal.h:13) */
#define XLOG_DEFAULT_LEVELS 0x00223222

/*
 * xlogf_get_level() (stock 0x2154): the default goes on the stack first, the
 * ioctl overwrites it when /proc/xlog/setfil opens, and the same value is
 * returned whether the open failed (0x215e, 0x2176) or succeeded.
 */
unsigned int xlogf_get_level(void)
{
	unsigned int level = XLOG_DEFAULT_LEVELS;
	int fd;

	fd = open(XLOG_LEVEL_FILE, O_RDONLY);
	if (fd >= 0) {
		ioctl(fd, XLOG_GET_LEVEL, &level);
		close(fd);
	}
	return level;
}

/*
 * The four is_on helpers read one nibble each out of the packed level word:
 * native_tag = bits 8..11 (stock 0x22f8), native_xtag = bits 12..15 (0x2324),
 * java_tag = bits 16..19 (0x230a), java_xtag = bits 20..23 (0x233a).
 * __xlog_buf_printf only uses the native_xtag one (0x23de).
 */
static int xlog_is_on(int bit, int level)
{
	unsigned int packed = xlogf_get_level();

	return (unsigned int)level >= ((packed >> bit) & 0xf);
}

int xlogf_native_tag_is_on(const char *tag, int level)
{
	(void)tag;
	return xlog_is_on(8, level);
}

int xlogf_native_xtag_is_on(const char *tag, int level)
{
	(void)tag;
	return xlog_is_on(12, level);
}

int xlogf_java_tag_is_on(const char *tag, int level)
{
	(void)tag;
	return xlog_is_on(16, level);
}

int xlogf_java_xtag_is_on(const char *tag, int level)
{
	(void)tag;
	return xlog_is_on(20, level);
}

int __xlog_buf_printf(int log_id, const struct xlog_record *rec, ...)
{
	char tmp[1024];
	const char *tag;
	va_list ap;
	int ret;

	tag = rec->tag_str ? rec->tag_str : "";

	if (!xlogf_native_xtag_is_on(tag, rec->prio))
		return -1;

	va_start(ap, rec);
	vsnprintf(tmp, sizeof(tmp), rec->fmt_str, ap);
	va_end(ap);

	ret = __android_log_buf_write(log_id, rec->prio, tag, tmp);

	if (rec->prio == ANDROID_LOG_FATAL)
		abort();
	return ret;
}
