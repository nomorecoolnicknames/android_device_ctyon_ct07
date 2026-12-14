/*
 * property_get / property_set / property_get_bool / property_get_int32 /
 * property_get_int64 / property_list.
 *
 * These are the cutils wrappers the stock library carries.  Nothing in the
 * phone tree binds to them from here (libcutils.so comes first in every
 * consumer's DT_NEEDED list), they are exported for ABI parity.
 */
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <inttypes.h>

#include "ccci_util.h"

int property_get(const char *key, char *value, const char *default_value)
{
	int len;

	len = __system_property_get(key, value);
	if (len > 0)
		return len;

	if (default_value) {
		len = strlen(default_value);
		if (len >= PROP_VALUE_MAX - 1)
			len = PROP_VALUE_MAX - 1;
		memcpy(value, default_value, len);
		value[len] = '\0';
	}
	return len;
}

int property_set(const char *key, const char *value)
{
	return __system_property_set(key, value);
}

int property_get_bool(const char *key, int default_value)
{
	char prop_val[PROP_VALUE_MAX];
	int len;

	if (!key)
		return default_value;

	memset(prop_val, 0, sizeof(prop_val));
	len = property_get(key, prop_val, "");
	if (len == 1) {
		if (prop_val[0] == '0' || prop_val[0] == 'n')
			return 0;
		if (prop_val[0] == '1' || prop_val[0] == 'y')
			return 1;
	} else if (len > 1) {
		if (!strcmp(prop_val, "no") || !strcmp(prop_val, "false") ||
		    !strcmp(prop_val, "off"))
			return 0;
		if (!strcmp(prop_val, "yes") || !strcmp(prop_val, "true") ||
		    !strcmp(prop_val, "on"))
			return 1;
	}
	return default_value;
}

static int64_t property_get_int_common(const char *key, int64_t default_value)
{
	char prop_val[PROP_VALUE_MAX];
	int64_t value;
	char *end;
	int saved_errno;
	int len;

	memset(prop_val, 0, sizeof(prop_val));
	len = property_get(key, prop_val, "");
	if (len <= 0)
		return default_value;

	saved_errno = errno;
	errno = 0;
	end = NULL;
	value = strtoimax(prop_val, &end, 0);
	if (errno == ERANGE || end == prop_val)
		return default_value;
	errno = saved_errno;
	return value;
}

int32_t property_get_int32(const char *key, int32_t default_value)
{
	return (int32_t)property_get_int_common(key, default_value);
}

int64_t property_get_int64(const char *key, int64_t default_value)
{
	return property_get_int_common(key, default_value);
}

struct prop_list_ctx {
	void (*fn)(const char *key, const char *value, void *cookie);
	void *cookie;
};

static void prop_list_cb(const prop_info *pi, void *cookie)
{
	struct prop_list_ctx *ctx = cookie;
	char name[PROP_NAME_MAX];
	char value[PROP_VALUE_MAX];

	if (__system_property_read(pi, name, value) < 0)
		return;
	ctx->fn(name, value, ctx->cookie);
}

int property_list(void (*propfn)(const char *key, const char *value, void *cookie),
		  void *cookie)
{
	struct prop_list_ctx ctx;

	ctx.fn = propfn;
	ctx.cookie = cookie;
	return __system_property_foreach(prop_list_cb, &ctx);
}
