/*
 * __xlog_buf_printf - MTK's xlog entry point on top of liblog.
 *
 * The stock library carries its own copy of liblog and its own copy of the
 * xlog level table, which lives behind /proc/xlog/setfil (xlogf_set_level,
 * xlogf_tag_set_level, xlogf_get_level, xlogf_*_is_on).  This kernel does not
 * build that driver, so the level lookup degrades to "everything is filtered
 * out" and __xlog_buf_printf() returns -1 without logging.  That is the
 * behaviour reproduced here; the formatting and the actual write are delegated
 * to liblog.so instead of a private copy.
 */
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include <log/log.h>

#include "ccci_util.h"

#define XLOG_LEVEL_FILE  "/proc/xlog/setfil"
/* value xlogf_get_level() returns when the xlog driver answered ioctl 0xd */
#define XLOG_DEFAULT_LEVELS 0x00223222

/*
 * xlogf_get_level() (stock 0x2154) returns the packed default level whether or
 * not /proc/xlog/setfil could be opened: the value is written to the stack slot
 * before the open and returned from it in both cases (0x215e, 0x2176).
 */
static int xlog_tag_levels(const char *tag)
{
	int fd;

	(void)tag;
	fd = open(XLOG_LEVEL_FILE, O_RDONLY);
	if (fd >= 0)
		close(fd);
	return XLOG_DEFAULT_LEVELS;
}

static int xlog_native_xtag_is_on(const char *tag, int level)
{
	unsigned int packed = (unsigned int)xlog_tag_levels(tag);

	return (unsigned int)level >= ((packed >> 20) & 0xf);
}

int __xlog_buf_printf(int log_id, const struct xlog_record *rec, ...)
{
	char tmp[1024];
	const char *tag;
	va_list ap;
	int ret;

	tag = rec->tag_str ? rec->tag_str : "";

	if (!xlog_native_xtag_is_on(tag, rec->prio))
		return -1;

	va_start(ap, rec);
	vsnprintf(tmp, sizeof(tmp), rec->fmt_str, ap);
	va_end(ap);

	ret = __android_log_buf_write(log_id, rec->prio, tag, tmp);

	if (rec->prio == ANDROID_LOG_FATAL)
		abort();
	return ret;
}
