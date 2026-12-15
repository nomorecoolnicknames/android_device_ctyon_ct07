/*
 * gsm0710muxd - command line, properties, device name selection, main loop.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <android/log.h>
#include <sys/system_properties.h>

#include "muxd.h"

#define PROP_RIL_MUX_EE_MD1 "ril.mux.ee.md1"
#define PROP_RIL_TELEPHONY_MODE "ril.telephony.mode"
#define PROP_RO_MTK_DT_SUPPORT "ro.mtk_dt_support"
#define PROP_RIL_MUX_DEBUGLOG "ril.mux.debuglog.enable"
#define PROP_RIL_MUX_REPORT_CASE "ril.mux.report.case"
#define PROP_RIL_MUX_REPORT "ril.muxreport"

#define CCCI_VERSION_FILE "/sys/kernel/ccci/version"
#define CCCI_NODE_DEFAULT "/dev/ttyC0"

int muxd_log_level = 6;
int muxd_exit_signal;
int muxd_advanced = 1;
int muxd_frame_size = 1509;
int muxd_ports = 2;
int muxd_ping_count;
int muxd_reset_timeout;
int muxd_pin_code = -1;
int muxd_baud_index = 5;
int muxd_daemonize;
int muxd_log_to_file;
int muxd_stop_muxd;

/*
 * -o: the blob creates /tmp/gsm0710muxd.log with fopen(..., "w+"), stores the
 * FILE * and prints one notice on stderr - and never writes a log line into it
 * (0x14ec..0x1548 create it, the log macro at 0x5f08 goes to
 * __android_log_buf_print only). Measured: 0 bytes after a full run, for the
 * blob and for this daemon.
 */
static FILE *log_file;

static const int baudrates[] = {
	0, 9600, 19200, 38400, 57600, 115200, 230400, 460800, 921600
};
static const char *const baudnames[] = {
	"0", "9600", "19200", "38400", "57600", "115200", "230400", "460800",
	"921600"
};

static int force_assert_flag;

int prop_get(const char *key, char *value, const char *default_value)
{
	char tmp[PROP_VALUE_MAX];

	memset(tmp, 0, sizeof(tmp));
	if (__system_property_get(key, tmp) <= 0) {
		snprintf(tmp, sizeof(tmp), "%s", default_value ? default_value : "");
	}
	snprintf(value, PROP_VALUE_MAX, "%s", tmp);
	return (int)strlen(value);
}

int prop_set(const char *key, const char *value)
{
	return __system_property_set(key, value);
}

void muxd_log(int level, const char *func, int line, const char *fmt, ...)
{
	char msg[512];
	va_list ap;

	(void)level;

	va_start(ap, fmt);
	vsnprintf(msg, sizeof(msg), fmt, ap);
	va_end(ap);
	__android_log_buf_print(LOG_ID_RADIO, ANDROID_LOG_DEBUG, "RILMUXD",
				"[gsm0710muxd] %d:%s(): %s", line, func, msg);
}

void muxd_usage(const char *progname)
{
	fprintf(stderr, "\tUsage: %s [options]\n", progname);
	fputs("Options:\n", stderr);
	fprintf(stderr, "\t-d: Fork, get a daemon [%s]\n",
		muxd_daemonize ? "no" : "yes");
	fprintf(stderr,
		"\t-v: Set verbose logging level. 0 (Silent) - 7 (Debug) [%d]\n",
		muxd_log_level);
	fprintf(stderr,
		"\t-s <serial port name>: Serial port device to connect to [%s]\n",
		mux.devicename);
	fprintf(stderr,
		"\t-t <timeout>: reset modem after this number of seconds of silence [%d]\n",
		muxd_reset_timeout);
	fprintf(stderr, "\t-P <pin-code>: PIN code to unlock SIM [%d]\n",
		muxd_pin_code);
	fprintf(stderr,
		"\t-p <number>: use ping and reset modem after this number of unanswered pings [%d]\n",
		muxd_ping_count);
	fprintf(stderr, "\t-b <baudrate>: mode baudrate [%s]\n",
		baudnames[muxd_baud_index < 0 ? 0 : muxd_baud_index]);
	fprintf(stderr, "\t-m <modem>: Mode (basic, advanced) [%s]\n",
		muxd_advanced ? "advanced" : "basic");
	fprintf(stderr, "\t-f <framsize>: Frame size [%d]\n", muxd_frame_size);
	fprintf(stderr,
		"\t-n <number of ports>: Number of virtual ports to create, must be in range 1-31 [%d]\n",
		muxd_ports);
	fprintf(stderr,
		"\t-o <output log to file>: Output log to /tmp/gsm0710muxd.log [%s]\n",
		muxd_log_to_file ? "yes" : "no");
	fprintf(stderr, "\t-h: Show this help message and show current settings.\n");
}

/*
 * Device name selection. The stock binary ignores -s and asks the kernel
 * which CCCI port version is installed; /sys/kernel/ccci/version holds
 * "%d\n" with the port version (3 on this kernel, ccci_util_lib_sys.c:150).
 */
static const char *ccci_node_table[] = {
	"/dev/ttyC0",		/* version 1 */
	"/dev/ttyC0",		/* version 2 */
	"/dev/ttyC0",		/* version 3 - MT6735 CCCI */
	"/dev/ccci2_tty0",	/* version 4, not selected by this build */
	"/dev/null"		/* version 5 */
};

static const char *ccci_get_node_name(void)
{
	char buf[2];
	int fd;
	int n;
	int version;
	const char *name;

	fd = open(CCCI_VERSION_FILE, O_RDONLY);
	if (fd < 0) {
		version = 1;
	} else {
		n = read(fd, buf, 2);
		close(fd);
		version = (n > 0) ? (buf[0] - '0') : 0;
	}

	switch (version) {
	case 1:
		name = ccci_node_table[0];
		break;
	case 2:
		name = ccci_node_table[1];
		break;
	case 3:
	case 5:
		name = ccci_node_table[2];
		break;
	default:
		name = NULL;
		break;
	}
	if (name && strcmp(name, "/dev/null") == 0)
		name = NULL;
	return name;
}

static int prop_int(const char *name, int def)
{
	char buf[92];

	prop_get(name, buf, "0");
	if (buf[0] == '\0')
		return def;
	return atoi(buf);
}

static int is_dual_talk_support(void)
{
	int mode = prop_int(PROP_RIL_TELEPHONY_MODE, 0);
	int ret;

	if (mode == 0)
		ret = prop_int(PROP_RO_MTK_DT_SUPPORT, 0);
	else
		ret = (mode > 4) ? 1 : 0;
	MUX_LOG(5, "isDualTalkSupport", "isDualTalkSupport:%d", ret);
	return ret;
}

static void signal_treatment(int signo)
{
	switch (signo) {
	case SIGTERM:
		muxd_exit_signal = SIGTERM;
		alarm(0);
		break;
	case SIGUSR2:
		muxd_stop_muxd = 1;
		break;
	case SIGALRM:
		break;
	default:
		break;
	}
}

static void install_signals(void)
{
	signal(SIGHUP, signal_treatment);
	signal(SIGPIPE, signal_treatment);
	signal(SIGKILL, signal_treatment);	/* always fails, as in the stock binary */
	signal(SIGINT, signal_treatment);
	signal(SIGUSR1, signal_treatment);
	signal(SIGUSR2, signal_treatment);
	signal(SIGTERM, signal_treatment);
	signal(SIGALRM, signal_treatment);
}

static void log_options(void)
{
	MUX_LOG(5, "main", "\t-d: Fork, get a daemon [%s]",
		muxd_daemonize ? "no" : "yes");
	MUX_LOG(5, "main", "\t-v: Set verbose logging level. 0 (Silent) - 7 (Debug) [%d]",
		muxd_log_level);
	MUX_LOG(5, "main", "\t-s <serial port name>: Serial port device to connect to [%s]",
		mux.devicename);
	MUX_LOG(5, "main", "\t-t <timeout>: reset modem after this number of seconds of silence [%d]",
		muxd_reset_timeout);
	MUX_LOG(5, "main", "\t-P <pin-code>: PIN code to unlock SIM [%d]",
		muxd_pin_code);
	MUX_LOG(5, "main", "\t-p <number>: use ping and reset modem after this number of unanswered pings [%d]",
		muxd_ping_count);
	MUX_LOG(5, "main", "\t-b <baudrate>: mode baudrate [%s]",
		baudnames[muxd_baud_index < 0 ? 0 : muxd_baud_index]);
	MUX_LOG(5, "main", "\t-m <modem>: Mode (basic, advanced) [%s]",
		muxd_advanced ? "advanced" : "basic");
	MUX_LOG(5, "main", "\t-f <framsize>: Frame size [%d]", muxd_frame_size);
	MUX_LOG(5, "main", "\t-n <number of ports>: Number of virtual ports to create, must be in range 1-31 [%d]",
		muxd_ports);
	MUX_LOG(5, "main", "\t-o <output log to file>: Output log to /tmp/gsm0710muxd.log [%s]",
		muxd_log_to_file ? "yes" : "no");
}

static void parse_args(int argc, char **argv)
{
	int c;

	while ((c = getopt(argc, argv, "dov:s:t:p:f:n:h?m:b:P:")) > 0) {
		switch (c) {
		case 'd':
			muxd_daemonize = !muxd_daemonize;
			break;
		case 'o':
			/*
			 * A toggle, as in the blob (0x154e-0x155e: the flag is set to
			 * "was zero"), and it takes no argument - the fall-through that
			 * used to follow this case read optarg for -o and crashed.
			 * The blob prints one notice and appends every log line to
			 * /tmp/gsm0710muxd.log; both happen here too.
			 */
			muxd_log_to_file = !muxd_log_to_file;
			if (muxd_log_to_file && !log_file) {
				fputs("gsm0710muxd log is output to "
				      "/tmp/gsm0710muxd.log\n", stderr);
				log_file = fopen("/tmp/gsm0710muxd.log", "w+");
			}
			break;
		case 'v':
			muxd_log_level = atoi(optarg);
			if (muxd_log_level < 0 || muxd_log_level > 7)
				goto bad_option;
			break;
		case 's':
			/*
			 * Parsed and discarded: the device name always comes from
			 * ccci_get_node_name(), exactly as the stock binary does.
			 */
			break;
		case 't':
			muxd_reset_timeout = atoi(optarg);
			break;
		case 'P':
			muxd_pin_code = atoi(optarg);
			break;
		case 'p':
			muxd_ping_count = atoi(optarg);
			break;
		case 'f':
			muxd_frame_size = atoi(optarg);
			break;
		case 'n':
			/* the stock binary ignores the argument and stores 12 */
			muxd_ports = 12;
			break;
		case 'b': {
			int value = atoi(optarg);
			int i;

			muxd_baud_index = -1;
			for (i = 0; i < (int)(sizeof(baudrates) / sizeof(baudrates[0])); i++) {
				if (baudrates[i] == value) {
					muxd_baud_index = i;
					break;
				}
			}
			break;
		}
		case 'm':
			if (strcmp(optarg, "basic") == 0)
				muxd_advanced = 0;
			else if (strcmp(optarg, "advanced") == 0)
				muxd_advanced = 1;
			else
				muxd_advanced = 0;
			break;
		default:
			goto bad_option;
		}
	}
	if (c < 0)
		return;

bad_option:
	muxd_usage(argv[0]);
	exit(0);
}

int main(int argc, char **argv)
{
	char value[92];
	const char *name;
	int i;

	MUX_LOG(3, "main", "Enter");

	/* -s is documented but not stored; keep the field printable. */
	mux.devicename = CCCI_NODE_DEFAULT;

	prop_get(PROP_RIL_MUX_DEBUGLOG, value, "0");
	if (value[0] == '1') {
		MUX_LOG(3, "main", "Enable full log");
		muxd_log_level = 7;
	}

	prop_set(PROP_RIL_MUX_EE_MD1, "0");

	is_dual_talk_support();

	name = ccci_get_node_name();
	if (name) {
		mux.devicename = name;
		MUX_LOG(5, "main", "ccci_get_node_name=%s", name);
	} else {
		mux.devicename = CCCI_NODE_DEFAULT;
	}

	parse_args(argc, argv);

	MUX_LOG(3, "main", "%s %s starting", argv[0], "$Rev: 1 $");
	MUX_LOG(5, "main", "Called with following options:");
	log_options();

	umask(0);
	install_signals();
	mux.fd = -1;
	mux.state = MUX_STATE_CLOSED;

	while (!muxd_stop_muxd) {
		if (muxd_run() != 0)
			break;
		MUX_LOG(6, "main", "Frames received/dropped: %lu/%lu",
			(unsigned long)mux.frames_in,
			(unsigned long)mux.frames_dropped);
		if (muxd_stop_muxd || muxd_exit_signal)
			break;
		sleep(5);
	}

	/* shutdown walks the channels in DLCI order, unlike the setup */
	for (i = 1; i < GSM0710_MAX_CHANNELS; i++)
		logical_channel_close(&muxd_channels[i]);
	close_serial_device();
	MUX_LOG(6, "main", "Received %ld frames and dropped %ld received frames during the mux-mode",
		(long)mux.frames_in, (long)mux.frames_dropped);
	MUX_LOG(2, "main", "Terminating Gsm0710Muxd process ...");

	if (force_assert_flag) {
		prop_set(PROP_RIL_MUX_REPORT_CASE, "1");
		prop_set(PROP_RIL_MUX_REPORT, "1");
		alarm(5);
		MUX_LOG(2, "main", "return from alarm() then  wait for signal to wake up from pause()");
		pause();
	}

	MUX_LOG(2, "main", "%s finished", argv[0]);
	return 0;
}
