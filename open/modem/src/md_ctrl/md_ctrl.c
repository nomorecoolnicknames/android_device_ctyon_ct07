/*
 * md_ctrl - gate muxreport behind the vold encryption state.
 *
 * See spec/md_ctrl.SPEC.md.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cutils/properties.h>
#include <log/log.h>

#define TAG "md_ctrl"

#define MUXREPORT_PATH "/system/bin/muxreport"

/* logwrap.h: LOG_NONE 0, LOG_ALOG 1, LOG_KLOG 2, LOG_FILE 4 */
#define LOGWRAP_ALOG 1

/* logwrap: seven arguments; only the first three and the count are load bearing. */
#ifdef MD_CTRL_A11_LOGWRAP
/*
 * Android 11 renamed the entry point to logwrap_fork_execvp() and made the two
 * flag halves bool. Same seven arguments in the same order.
 */
#include <logwrap/logwrap.h>

static int android_fork_execvp_ext(int argc, char *argv[], int *status,
				   int forward_signals, int log_target,
				   int abbreviated, const char *file_path)
{
	return logwrap_fork_execvp(argc, (const char *const *)argv, status,
				   forward_signals != 0, log_target,
				   abbreviated != 0, file_path);
}
#else
extern int android_fork_execvp_ext(int argc, char *argv[], int *status,
				   int forward_signals, int log_target,
				   int abbreviated, const char *file_path);
#endif

#define LOGI(...) __android_log_buf_print(LOG_ID_SYSTEM, ANDROID_LOG_INFO, TAG, __VA_ARGS__)
#define LOGE(...) __android_log_buf_print(LOG_ID_SYSTEM, ANDROID_LOG_ERROR, TAG, __VA_ARGS__)
#define LOGD(...) __android_log_buf_print(LOG_ID_SYSTEM, ANDROID_LOG_DEBUG, TAG, __VA_ARGS__)

static int run_muxreport(char *arg)
{
	char *argv[2] = { (char *)MUXREPORT_PATH, arg };
	int status = 0;

	return android_fork_execvp_ext(2, argv, &status, 0, LOGWRAP_ALOG, 0, NULL);
}

static void stop_modem(void)
{
	LOGD("Use muxreport to stop modem\n");
	if (run_muxreport("3"))
		LOGE("stop md1 failed due to logwrap error");
	if (run_muxreport("7"))
		LOGE("stop md2 failed due to logwrap error");
}

static void start_modem(void)
{
	LOGD("Just use muxreport to start modem\n");
	if (run_muxreport("4"))
		LOGE("start md1 failed due to logwrap error");
	if (run_muxreport("8"))
		LOGE("start md2 failed due to logwrap error");
}

static void usage(void)
{
	fprintf(stderr, "%s\n%s\n",
		"usage: md_ctrl 0,   stop modem",
		"       md_ctrl 1,   start modem");
	exit(1);
}

int main(int argc, char **argv)
{
	char crypto[PROP_VALUE_MAX];
	char decrypt[PROP_VALUE_MAX];
	char enctype[PROP_VALUE_MAX];

	if (argc != 2)
		usage();
	if ((unsigned char)(argv[1][0] - '0') > 1)
		usage();

	property_get("ro.crypto.state", crypto, "");
	property_get("vold.decrypt", decrypt, "");
	property_get("vold.encryption.type", enctype, "");
	LOGI("ro.crypto.state=%s, vold.decrypt=%s, vold.encryption.type=%s, start/stop=%c",
	     crypto, decrypt, enctype, argv[1][0]);

	if (!crypto[0]) {
		LOGI("this is first boot and will to encrypt. set vold.encryption.type to default");
		property_set("vold.encryption.type", "default");
		LOGE("ccci is waiting. No need to start/stop modem");
		return -1;
	}

	if (!strcmp(crypto, "encrypted")) {
		if (!strcmp(decrypt, "trigger_restart_min_framework")) {
			property_set("vold.encryption.type", "not_default");
			property_get("vold.encryption.type", enctype, "");
		} else if (strcmp(enctype, "not_default") &&
			   !strcmp(decrypt, "trigger_restart_framework")) {
			property_set("vold.encryption.type", "default");
		}

		if (!strcmp(enctype, "not_default")) {
			if (!strcmp(decrypt, "trigger_restart_min_framework")) {
				LOGE("encryption.type is NOT default. ccci is waiting. No need to start/stop modem");
				return -1;
			}
		} else if (!strcmp(enctype, "default")) {
			LOGE("encryption.type is default. ccci is waiting. No need to start/stop modem");
			return -1;
		}
	}

	if (argv[1][0] == '0')
		stop_modem();
	if (argv[1][0] == '1')
		start_modem();

	return 0;
}
