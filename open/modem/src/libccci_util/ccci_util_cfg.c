/*
 * query_kcfg_setting / query_prj_cfg_setting.
 *
 * The kcfg file is produced by kcfg_setting_show() in
 * ref318/drivers/misc/mediatek/ccci_util/ccci_util_lib_sys.c:503 and consists of
 * "[name]:value\n" lines, e.g.
 *
 *   [modem num]:1
 *   [modem en]:1-0-0-0-0
 *   [EVDO_DT_SUPPORT]:0
 *
 * query_kcfg_setting("modem en", buf, len) copies the value of the matching
 * line into buf.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "ccci_util.h"

#define TAG "ccci_lib"

#define KCFG_READ_SIZE 0x1000
#define FIELD_MAX      32

enum parse_state {
	ST_SEEK_OPEN = 0,
	ST_IN_NAME,
	ST_SEEK_COLON,
	ST_IN_VALUE,
	ST_COMPARE,
};

int query_kcfg_setting(const char *name, char *buf, int len)
{
	char field_name[FIELD_MAX];
	char field_value[FIELD_MAX];
	char *data;
	char *p;
	char *end;
	int fd;
	int n;
	int ret;
	int state;
	int idx;

	fd = open(CCCI_KCFG_PATH, O_RDONLY);
	if (fd < 0) {
		CCCI_LOG(ANDROID_LOG_ERROR, "open sys file fail(%d)", errno);
		return -1;
	}

	data = malloc(KCFG_READ_SIZE);
	if (!data) {
		CCCI_LOG(ANDROID_LOG_ERROR, "allock memory fail");
		close(fd);
		return -2;
	}

	n = read(fd, data, KCFG_READ_SIZE);
	if (n <= 0) {
		CCCI_LOG(ANDROID_LOG_ERROR, "read info fail ret%d(%d)", n, errno);
		free(data);
		close(fd);
		return -3;
	}
	CCCI_LOG(ANDROID_LOG_DEBUG, "read info:%s", data);
	CCCI_LOG(ANDROID_LOG_DEBUG, "parse_info name:%s", name);

	ret = -1;
	state = ST_SEEK_OPEN;
	idx = 0;
	memset(field_name, 0, sizeof(field_name));
	memset(field_value, 0, sizeof(field_value));

	for (p = data, end = data + n; p < end; p++) {
		switch (state) {
		case ST_SEEK_OPEN:
			if (*p == '[') {
				state = ST_IN_NAME;
				idx = 0;
			}
			break;
		case ST_IN_NAME:
			if (*p == ']') {
				field_name[idx] = '\0';
				state = ST_SEEK_COLON;
				idx = 0;
			} else if (*p == '\r' || *p == '\n') {
				state = ST_SEEK_OPEN;
				idx = 0;
			} else {
				field_name[idx++] = *p;
			}
			break;
		case ST_SEEK_COLON:
			if (*p == ':') {
				field_value[0] = '\0';
				state = ST_IN_VALUE;
			}
			break;
		case ST_IN_VALUE:
			if (*p == '\r' || *p == '\n') {
				field_value[idx] = '\0';
				idx = 0;
				state = ST_COMPARE;
			} else {
				field_value[idx++] = *p;
			}
			break;
		default:
			break;
		}

		if (state != ST_COMPARE)
			continue;

		if (!strcmp(field_name, name)) {
			snprintf(buf, len, "%s", field_value);
			ret = 0;
			goto out;
		}
		state = ST_SEEK_OPEN;
		idx = 0;
	}

out:
	free(data);
	close(fd);
	return ret;
}

int query_prj_cfg_setting(const char *name, char *buf, int len)
{
	char value[PROP_VALUE_MAX];

	memset(value, 0, sizeof(value));

	if (!strcmp(name, "BOOTUP_MODE_SLOT1")) {
		snprintf(buf, len, "%s", "0");
		return 0;
	}
	if (!strcmp(name, "BOOTUP_MODE_SLOT2")) {
		snprintf(buf, len, "%s", "1");
		return 0;
	}
	if (!strcmp(name, "MTK_IMS_SUPPORT")) {
		property_get("ro.mtk_ims_support", value, "");
		if (!strcmp(value, "1")) {
			snprintf(buf, len, "%s", "1");
			return 0;
		}
		return -1;
	}
	if (!strcmp(name, "MTK_VOLTE_SUPPORT")) {
		property_get("ro.mtk_volte_support", value, "");
		if (!strcmp(value, "1")) {
			snprintf(buf, len, "%s", "1");
			return 0;
		}
		return -1;
	}
	return -1;
}
