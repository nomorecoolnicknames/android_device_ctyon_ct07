/*
 * ccci_mdinit - CCCI modem monitor for the Ctyon CT07 (MT6737T).
 *
 * Replacement for the closed /system/bin/ccci_mdinit. It opens the CCCI
 * control device of one modem, powers that modem on through
 * /sys/kernel/ccci/boot, waits for the boot-stage messages the kernel
 * delivers on /dev/ccci_monitor and publishes the mtk.md<N>.status
 * property that init.ct07.rc keys off.
 *
 * See spec/ccci_mdinit.SPEC.md for the evidence behind every step.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <signal.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <pthread.h>

#if defined(__ANDROID__)
#include <android/log.h>
int __system_property_get(const char *name, char *value);
int __system_property_set(const char *name, const char *value);
#else
#define ANDROID_LOG_INFO 4
#define ANDROID_LOG_ERROR 6
static int __android_log_print(int prio, const char *tag, const char *fmt, ...);
#endif

/* Character device, kernel drivers/misc/mediatek/eccci/port_cfg.c */
#define MD_DEV_MAX 3
static const char *const md_monitor_dev[MD_DEV_MAX] = {
	"/dev/ccci_monitor", "/dev/ccci2_monitor", "/dev/ccci3_monitor",
};

/*
 * Monitor read failures. The stock blob retries a failed read forever; on a
 * port whose device is gone that is a busy loop. This daemon pauses 100 ms
 * between attempts and exits after 5 s of consecutive failures.
 */
#define MON_READ_PAUSE_MS 100
#define MON_READ_LIMIT 50

#define CCCI_BOOT_NODE "/sys/kernel/ccci/boot"
#define CCCI_VERSION_NODE "/sys/kernel/ccci/version"
#define CCCI_KCFG_NODE "/sys/kernel/ccci/kcfg_setting"

/* mt_ccci_common.h:328 and following */
#define CCCI_IOC_MAGIC 'C'
#define CCCI_IOC_MD_RESET _IO(CCCI_IOC_MAGIC, 0)
#define CCCI_IOC_DO_MD_RST _IO(CCCI_IOC_MAGIC, 6)
#define CCCI_IOC_SEND_RUN_TIME_DATA _IO(CCCI_IOC_MAGIC, 7)
#define CCCI_IOC_GET_MD_INFO _IOR(CCCI_IOC_MAGIC, 8, unsigned int)
#define CCCI_IOC_SEND_STOP_MD_REQUEST _IO(CCCI_IOC_MAGIC, 10)
#define CCCI_IOC_SEND_START_MD_REQUEST _IO(CCCI_IOC_MAGIC, 11)
#define CCCI_IOC_DO_STOP_MD _IO(CCCI_IOC_MAGIC, 12)
#define CCCI_IOC_DO_START_MD _IO(CCCI_IOC_MAGIC, 13)
#define CCCI_IOC_SEND_BATTERY_INFO _IO(CCCI_IOC_MAGIC, 21)
#define CCCI_IOC_SET_MD_IMG_EXIST _IOW(CCCI_IOC_MAGIC, 29, unsigned int)
#define CCCI_IOC_SEND_SIGNAL_TO_USER _IOW(CCCI_IOC_MAGIC, 43, unsigned int)
/*
 * The mdlog boot-data call the stock blob makes after building
 * /data/mdlog/mdlog<md+1>_config - _IOW('C', 47, 64), a request number this
 * kernel's header does not define (measured from the daemon, request
 * 0x4040432f). Inert there: the kernel answers ENOTTY.
 */
#define CCCI_IOC_MDLOG_BOOT_DATA _IOW(CCCI_IOC_MAGIC, 47, unsigned char[64])
/* first word of that buffer with no mdlog config file: measured "2" */
#define MDLOG_BOOT_DATA 2u

/* mt_ccci_common.h:622 */
#define CCCI_MD_MSG_BOOT_READY 0xFAF50001u
#define CCCI_MD_MSG_BOOT_UP 0xFAF50002u
#define CCCI_MD_MSG_EXCEPTION 0xFAF50003u
#define CCCI_MD_MSG_RESET 0xFAF50004u
#define CCCI_MD_MSG_RESET_RETRY 0xFAF50005u
#define CCCI_MD_MSG_READY_TO_RESET 0xFAF50006u
#define CCCI_MD_MSG_BOOT_TIMEOUT 0xFAF50007u
#define CCCI_MD_MSG_STOP_MD_REQUEST 0xFAF50008u
#define CCCI_MD_MSG_START_MD_REQUEST 0xFAF50009u
#define CCCI_MD_MSG_ENTER_FLIGHT_MODE 0xFAF5000Au
#define CCCI_MD_MSG_LEAVE_FLIGHT_MODE 0xFAF5000Bu
#define CCCI_MD_MSG_SEND_BATTERY_INFO 0xFAF5000Eu
#define CCCI_MD_MSG_NOTIFY 0xFAF5000Fu
#define CCCI_MD_MSG_CFG_UPDATE 0xFAF50011u

/* ccci_core.h:18, port_char.c:187 */
#define CCCI_MAGIC_NUM 0xFFFFFFFFu
#define CCCI_MONITOR_CH_ID 0xF0000000u

/*
 * mt_ccci_common.h:75. channel:16, seq_num:15, assert_bit:1 share one word,
 * and port_char.c:192 overwrites that whole word with CCCI_MONITOR_CH_ID for
 * this port, so the daemon compares 32 bits.
 */
struct ccci_header {
	unsigned int data[2];
	unsigned int chan_seq;
	unsigned int reserved;
} __attribute__((packed));

/* md state, mt_ccci_common.h:652 */
enum md_state {
	MD_STATE_INVALID = 0,
	MD_STATE_BOOTING = 1,
	MD_STATE_READY = 2,
	MD_STATE_EXCEPTION = 3,
};

/* published status, derived from the string table at 0xcaab..0xcaf2 */
enum md_status {
	ST_INIT = -2,
	ST_INIT_DONE = -1,
	ST_READY = 0,
	ST_BOOTUP = 1,
	ST_RESET = 2,
	ST_WAIT_RESET = 3,
	ST_WAIT_STOP = 4,
	ST_STOP = 5,
	ST_FLIGHT = 6,
};

static const char *status_name(int st)
{
	switch (st) {
	case ST_INIT: return "init";
	case ST_INIT_DONE: return "init_done";
	case ST_READY: return "ready";
	case ST_BOOTUP: return "bootup";
	case ST_RESET: return "reset";
	case ST_WAIT_RESET: return "wait to reset";
	case ST_WAIT_STOP: return "wait to stop";
	case ST_STOP: return "stop";
	case ST_FLIGHT: return "flightmode";
	default: return "undefined";
	}
}

static int g_md;
static int g_status;
static time_t g_bootup_time;
static char g_tag[24];
static int g_mon_fd = -1;

static void logp(int prio, const char *fmt, ...)
{
	char buf[256];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	__android_log_print(prio, g_tag, "%s", buf);
}

static int prop_get(const char *name, char *value, const char *def)
{
	int n;

	value[0] = 0;
	n = __system_property_get(name, value);
	if (n <= 0 && def) {
		snprintf(value, 92, "%s", def);
		return (int)strlen(value);
	}
	return n;
}

static void set_status(int st)
{
	char key[40];

	g_status = st;
	snprintf(key, sizeof(key), "mtk.md%d.status", g_md + 1);
	logp(ANDROID_LOG_INFO, "set md status:%s=%s ", key, status_name(st));
	__system_property_set(key, status_name(st));
	/*
	 * The third modem also feeds net.cdma.mdmstat, FUN_000055f8+0xe8 in the
	 * stock blob.
	 */
	if (g_md == 2) {
		logp(ANDROID_LOG_INFO, "set md status:%s=%s", "net.cdma.mdmstat",
		     status_name(st));
		__system_property_set("net.cdma.mdmstat", status_name(st));
	}
}

/*
 * wait_for_property: poll a property every 100 ms, at most wait_msec/100
 * times. Returns 1 when the wanted value (or any value, when want == NULL)
 * showed up.
 */
static int wait_for_property(const char *name, const char *want, int wait_msec)
{
	char value[96];
	int loops = wait_msec / 100;
	int i;

	if (loops < 1)
		loops = 1;
	for (i = 0; i < loops; i++) {
		int n = prop_get(name, value, NULL);

		if (n > 0 && (want == NULL || !strcmp(value, want)))
			return 1;
		usleep(100 * 1000);
	}
	logp(ANDROID_LOG_ERROR, "wait_for_property() failed!name:%s, desired_value:%s",
	     name, want ? want : "(any)");
	return 0;
}

/* /sys/kernel/ccci/version: one digit, the CCCI port version. */
static int port_version(void)
{
	char buf[2];
	int fd, n;

	fd = open(CCCI_VERSION_NODE, O_RDONLY);
	if (fd < 0)
		return 1;
	n = (int)read(fd, buf, 2);
	close(fd);
	if (n <= 0)
		return 0;
	return buf[0] - '0';
}

/* kcfg_setting: "[KEY]:VALUE" lines, see ccci_util_lib_sys.c:503 */
static int kcfg_value(const char *key, int def)
{
	char buf[1024];
	char pat[48];
	char *p;
	int fd, n;

	fd = open(CCCI_KCFG_NODE, O_RDONLY);
	if (fd < 0)
		return def;
	n = (int)read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (n <= 0)
		return def;
	buf[n] = 0;
	snprintf(pat, sizeof(pat), "[%s]:", key);
	p = strstr(buf, pat);
	if (!p)
		return def;
	return atoi(p + strlen(pat));
}

/*
 * The modem images the daemon looks for, in the order the stock blob probes
 * them (FUN_00005714). The value handed to CCCI_IOC_SET_MD_IMG_EXIST is a
 * bitmap; the bits for the two images that exist in the CT07 firmware drop
 * are 5 (lwg) and 6 (ltg), see the spec.
 */
struct md_img {
	const char *name;
	unsigned int bits;
};

static const struct md_img md_imgs[] = {
	{ "modem_1_2g_n.img", 0x1 },
	{ "modem_1_3g_n.img", 0x2 },
	{ "modem_1_wg_n.img", 0x4 },
	{ "modem_1_tg_n.img", 0x4 },
	{ "modem_1_lwg_n.img", 0x5 },
	{ "modem_1_ltg_n.img", 0x6 },
	{ "modem_1_sglte_n.img", 0x4 },
};

static unsigned int probe_md_images(void)
{
	unsigned int exist = 0;
	char path[128];
	size_t i;

	for (i = 0; i < sizeof(md_imgs) / sizeof(md_imgs[0]); i++) {
		snprintf(path, sizeof(path), "/custom/etc/firmware/%s",
			 md_imgs[i].name);
		if (access(path, F_OK) == 0) {
			exist |= md_imgs[i].bits;
			logp(ANDROID_LOG_INFO, "looking for %s...find %s", path,
			     md_imgs[i].name);
			continue;
		}
		snprintf(path, sizeof(path), "/etc/firmware/%s", md_imgs[i].name);
		if (access(path, F_OK) == 0) {
			exist |= md_imgs[i].bits;
			logp(ANDROID_LOG_INFO, "looking for %s...find %s", path,
			     md_imgs[i].name);
		}
	}
	return exist;
}

static int open_monitor(void)
{
	int tries = 600;

	while (tries-- > 0) {
		int fd = open(md_monitor_dev[g_md], O_RDWR);

		if (fd >= 0)
			return fd;
		usleep(10 * 1000);
	}
	return -1;
}

static void boot_modem(void)
{
	char id = (char)('0' + g_md);
	int fd = open(CCCI_BOOT_NODE, O_RDWR);

	logp(ANDROID_LOG_INFO, "boot modem%d", g_md + 1);
	if (fd < 0) {
		logp(ANDROID_LOG_ERROR, "fail to open %s: %d", CCCI_BOOT_NODE, errno);
		perror(CCCI_BOOT_NODE);
		return;
	}
	if (write(fd, &id, 1) != 1) {
		logp(ANDROID_LOG_ERROR, "fail to write %s to %s: %d", "md id",
		     CCCI_BOOT_NODE, errno);
		perror(CCCI_BOOT_NODE);
	}
	close(fd);
}

static int ccci_ioctl(unsigned long req, unsigned int *arg)
{
	unsigned int zero = 0;
	int ret;

	ret = ioctl(g_mon_fd, req, arg ? arg : &zero);
	if (ret < 0)
		logp(ANDROID_LOG_ERROR, "ioctl 0x%lx failed, errno=%d", req, errno);
	return ret;
}

/*
 * The time-sync port. The stock blob starts a thread at 0x98a
 * (pthread_create(FUN_00009e40)) that opens /dev/ccci_ipc_5 and answers the
 * modem's CCCI_IPC_UPDATE_TIME{,_W,_ZONE} messages; measured, it does that
 * right after the sim-mode setup and before the mdlog boot data, and on this
 * tree the open fails with ENOENT ("Open ipc port 2 fail"). The port is opened
 * here the same way, but no reply is implemented: the byte layout of the
 * answer is not measured (spec section 8), and this work does not put invented
 * bytes on a modem port. The visible consequence is that the AP clock is not
 * set from the modem.
 */
static void *time_sync_thread(void *arg)
{
	struct ccci_header hdr;
	int fd = (int)(long)arg, n;

	for (;;) {
		n = (int)read(fd, &hdr, sizeof(hdr));
		if (n != (int)sizeof(hdr)) {
			if (n < 0 && errno == EINTR)
				continue;
			logp(ANDROID_LOG_ERROR, "ipc read fail ret=%d", n);
			break;
		}
		logp(ANDROID_LOG_INFO, "ipc msg:0x%08x (no reply implemented)",
		     hdr.data[1]);
	}
	close(fd);
	return NULL;
}

static void start_time_sync(void)
{
	pthread_t th;
	int fd;

	logp(ANDROID_LOG_INFO, "time_srv_init++");
	fd = open("/dev/ccci_ipc_5", O_RDWR);
	if (fd < 0) {
		logp(ANDROID_LOG_ERROR, "Open ipc port %d fail", 2);
		return;
	}
	if (pthread_create(&th, NULL, time_sync_thread, (void *)(long)fd) == 0)
		pthread_detach(th);
	else
		close(fd);
}

/*
 * The mdlog boot data write. Measured on the stock blob: with no
 * /data/mdlog/mdlog<md+1>_config it logs "Open md_log_config file failed,
 * errno=2", then "set md boot data:2" and sends a 64-byte buffer whose first
 * word is 2 (request 0x4040432f). It does that once before the boot node write
 * and once on CCCI_MD_MSG_START_MD_REQUEST. This kernel has no such request on
 * the monitor port, so the call is answered with ENOTTY and changes nothing;
 * it is issued because the stock blob issues it and the dispatcher is
 * compared call for call.
 */
static void mdlog_boot_data(void)
{
	unsigned char buf[64];

	memset(buf, 0, sizeof(buf));
	buf[0] = (unsigned char)MDLOG_BOOT_DATA;
	ccci_ioctl(CCCI_IOC_MDLOG_BOOT_DATA, (unsigned int *)buf);
}

/*
 * start_service / stop_service: what the stock blob does around
 * "start all ccci up layer services" and "stop all up layer service" - write
 * the init command property and poll init.svc.<name> for the wanted state.
 * The names and the wait budgets are measured from the blob's own log lines
 * (emdlogger1 0 ms, gsm0710muxd 2000 ms, ccci_fsd 2000 ms at start;
 * ril-daemon-mtk 300 ms, ccci_fsd 0, gsm0710muxd 0, emdlogger1 2000 ms at
 * stop).
 */
static void service_cmd(const char *cmd, const char *name, const char *prop,
			const char *want, int wait_msec)
{
	char value[96];
	int n = prop_get(prop, value, NULL);

	/*
	 * The command property is written even when the service is already in
	 * the wanted state: measured, the stock blob sends all four ctl.stop
	 * writes while init.svc.* already reads "stopped". Only the wait is
	 * conditional.
	 */
	logp(ANDROID_LOG_INFO, "%s %s, current state:%s", cmd, prop,
	     n > 0 ? value : "(none)");
	__system_property_set(cmd, name);
	if (n > 0 && !strcmp(value, want))
		return;
	wait_for_property(prop, want, wait_msec);
	if (wait_msec >= 1000)
		wait_for_property(prop, want, wait_msec);
}

static void start_service(const char *name, int wait_msec)
{
	char prop[64];

	snprintf(prop, sizeof(prop), "init.svc.%s", name);
	service_cmd("ctl.start", name, prop, "running", wait_msec);
}

static void stop_service(const char *name, int wait_msec)
{
	char prop[64];

	snprintf(prop, sizeof(prop), "init.svc.%s", name);
	service_cmd("ctl.stop", name, prop, "stopped", wait_msec);
}

/* measured order at "stop all up layer service" */
static void stop_up_layers(void)
{
	logp(ANDROID_LOG_INFO, "stop all up layer service");
	stop_service("ril-daemon-mtk", 300);
	stop_service("ccci_fsd", 0);
	stop_service("gsm0710muxd", 0);
	stop_service("emdlogger1", 2000);
}

/* measured order at "start all ccci up layer services" */
static void start_up_layers(void)
{
	logp(ANDROID_LOG_INFO, "start all ccci up layer services");
	logp(ANDROID_LOG_INFO, "start mdlogger");
	start_service("emdlogger1", 0);
	logp(ANDROID_LOG_INFO, "Current muxd: %s, rild:%s", "gsm0710muxd",
	     "ril-daemon-mtk");
	start_service("gsm0710muxd", 2000);
}

/*
 * Boot-stage timing, FUN_000095b0 in the stock blob: the BOOT_UP message
 * records time(NULL) at 0x95d4, the BOOT_READY message writes
 * "mtk.md<md+1>.starttime" = snprintf("%lds %s", now - bootup_time,
 * ctime(&now)) at 0x9600..0x96c8. ctime() keeps its trailing newline.
 */
#define STARTTIME_LEN 0x5c

static void record_bootup_time(void)
{
	time(&g_bootup_time);
}

static void publish_starttime(void)
{
	char key[40], value[STARTTIME_LEN];
	time_t now;

	if (g_bootup_time == 0)
		return;
	time(&now);
	snprintf(key, sizeof(key), "mtk.md%d.starttime", g_md + 1);
	snprintf(value, sizeof(value), "%lds %s", (long)(now - g_bootup_time),
		 ctime(&now));
	logp(ANDROID_LOG_INFO, "set %s", key);
	__system_property_set(key, value);
}

/* CCCI_MD_MSG_BOOT_UP: hand the kernel the runtime data pointer. */
static void boot_up(void)
{
	int tries;

	record_bootup_time();
	set_status(ST_BOOTUP);
	logp(ANDROID_LOG_INFO, "modem boot up, set runtime data");
	for (tries = 0; tries < 10; tries++) {
		if (ccci_ioctl(CCCI_IOC_SEND_RUN_TIME_DATA, NULL) == 0)
			return;
		logp(ANDROID_LOG_ERROR, "Set runtime data fail, try again after 1s ");
		sleep(1);
	}
}

/*
 * MD EE notification, FUN_000078b0 in the stock blob. The delay property is
 * read with "none" as the default and both "none" and "0" mean "do not touch
 * rild"; only a positive delay sends the signal, and the sleep happens after
 * the ioctl.
 */
static void notify_rild(void)
{
	char key[24], value[32], delay[16];
	unsigned int sig;
	int pid, seconds;

	if (prop_get("persist.ril.ee.delay", delay, "none") <= 0 ||
	    !strcmp(delay, "none")) {
		logp(ANDROID_LOG_INFO, "Do not notify rild about MD EE");
		return;
	}
	seconds = atoi(delay);
	logp(ANDROID_LOG_INFO, "Wait rild %ds to aware MD EE", seconds);
	if (seconds <= 0)
		return;

	snprintf(key, sizeof(key), "ril.pid.%d", g_md + 1);
	if (prop_get(key, value, NULL) <= 0) {
		logp(ANDROID_LOG_ERROR,
		     "get rild_pid property failed. rild_pid_key=%s", key);
		return;
	}
	pid = atoi(value);
	if (pid <= 0)
		return;
	sig = ((unsigned int)SIGUSR2 << 16) | (unsigned int)(pid & 0xFFFF);
	logp(ANDROID_LOG_INFO, "send SIGUSR2 to ril %d/%d", pid, SIGUSR2);
	ccci_ioctl(CCCI_IOC_SEND_SIGNAL_TO_USER, &sig);
	sleep(seconds);
}

/*
 * CCCI_MD_MSG_EXCEPTION. The blob publishes no mtk.md status here for md1
 * (only the CDMA slot gets net.cdma.mdmstat="exception"); the reset that
 * follows is driven by the CCCI_MD_MSG_READY_TO_RESET message, see spec
 * section 4.
 */
static void exception(void)
{
	logp(ANDROID_LOG_ERROR, "CCCI_MD_MSG_EXCEPTION");
	notify_rild();
}

/*
 * The blob reads /sys/class/BOOT/BOOT/boot/boot_mode right before starting the
 * upper layers and before a stop; it only logs "fail to open" when absent.
 */
static void boot_mode_read(void)
{
	char b[8];
	int fd = open("/sys/class/BOOT/BOOT/boot/boot_mode", O_RDONLY);

	if (fd < 0) {
		logp(ANDROID_LOG_INFO, "fail to open %s: %d",
		     "/sys/class/BOOT/BOOT/boot/boot_mode", errno);
		return;
	}
	(void)read(fd, b, sizeof(b));
	close(fd);
}

static void ready(void)
{
	if (g_status == ST_BOOTUP || g_status == ST_INIT_DONE) {
		logp(ANDROID_LOG_INFO, "modem ready");
		/*
		 * Measured order: mtk.md<md+1>.starttime first, then the status,
		 * then the upper layers. The blob does *not* write
		 * ril.mux.report.case on this path (round 1 assumed it did).
		 */
		publish_starttime();
		set_status(ST_READY);
		boot_mode_read();
		start_up_layers();
	}
}


static void monitor_loop(void)
{
	struct ccci_header hdr;
	unsigned int read_fail = 0;
	int n;

	for (;;) {
		n = (int)read(g_mon_fd, &hdr, sizeof(hdr));
		if (n != (int)sizeof(hdr)) {
			if (n < 0 && errno == EINTR)
				continue;
			/*
			 * A failure here is not a lost message but a broken
			 * port: nothing is drained by retrying, and the round-1
			 * loop retried it at full speed, so a monitor fd that
			 * keeps failing burned a core for the life of the
			 * service. Pause between attempts and give up: after
			 * MON_READ_LIMIT failures (5 s of trying) the daemon
			 * exits, which is visible to init instead of silent.
			 */
			read_fail++;
			logp(ANDROID_LOG_ERROR, "read fail ret=%d errno=%d (%u/%d)",
			     n, errno, read_fail, MON_READ_LIMIT);
			if (read_fail >= MON_READ_LIMIT) {
				logp(ANDROID_LOG_ERROR,
				     "monitor read failed %u times, giving up",
				     read_fail);
				exit(1);
			}
			usleep(MON_READ_PAUSE_MS * 1000);
			continue;
		}
		read_fail = 0;
		if (hdr.data[0] != CCCI_MAGIC_NUM || hdr.chan_seq != CCCI_MONITOR_CH_ID) {
			logp(ANDROID_LOG_ERROR,
			     "[Error]Invalid pattern, data[0]:%08x channel:%08x",
			     hdr.data[0], hdr.chan_seq);
			continue;
		}
		switch (hdr.data[1]) {
		case CCCI_MD_MSG_SEND_BATTERY_INFO:
			if (ccci_ioctl(CCCI_IOC_SEND_BATTERY_INFO, NULL) == 0)
				logp(ANDROID_LOG_INFO, "send md battery info OK");
			break;
		case CCCI_MD_MSG_NOTIFY:
			logp(ANDROID_LOG_INFO, "Get notify case: %d", hdr.reserved);
			break;
		case CCCI_MD_MSG_CFG_UPDATE:
			logp(ANDROID_LOG_INFO, "CFG UPDATE: 0x%x", hdr.reserved);
			break;
		case CCCI_MD_MSG_BOOT_UP:
			boot_up();
			break;
		case CCCI_MD_MSG_BOOT_READY:
			ready();
			break;
		case CCCI_MD_MSG_EXCEPTION:
			exception();
			break;
		case CCCI_MD_MSG_RESET:
		case CCCI_MD_MSG_RESET_RETRY:
			logp(ANDROID_LOG_INFO, "reset modem at reset state, get retry message");
			sleep(1);
			ccci_ioctl(CCCI_IOC_MD_RESET, NULL);
			break;
		case CCCI_MD_MSG_READY_TO_RESET:
			if (g_status == ST_WAIT_STOP) {
				/*
				 * Measured: a stop needs no ioctl - the services
				 * are already down and the kernel stops the
				 * modem when the last user closes the port.
				 */
				logp(ANDROID_LOG_INFO,
				     "All up layer ready, the stop is complete");
				set_status(ST_STOP);
			} else {
				logp(ANDROID_LOG_INFO, "All up layer ready, begin to reset");
				if (ccci_ioctl(CCCI_IOC_MD_RESET, NULL) != 0) {
					sleep(1);
					ccci_ioctl(CCCI_IOC_MD_RESET, NULL);
				}
				set_status(ST_RESET);
			}
			break;
		case CCCI_MD_MSG_STOP_MD_REQUEST:
			logp(ANDROID_LOG_INFO, "stop modem at boot ready state");
			set_status(ST_WAIT_STOP);
			boot_mode_read();
			stop_up_layers();
			break;
		case CCCI_MD_MSG_START_MD_REQUEST:
			logp(ANDROID_LOG_INFO, "start modem at stop state");
			set_status(ST_RESET);
			start_service("ccci_fsd", 2000);
			logp(ANDROID_LOG_INFO, "Begin to start md");
			mdlog_boot_data();
			if (ccci_ioctl(CCCI_IOC_DO_START_MD, NULL) != 0) {
				sleep(1);
				ccci_ioctl(CCCI_IOC_DO_START_MD, NULL);
			}
			break;
		case CCCI_MD_MSG_BOOT_TIMEOUT:
			logp(ANDROID_LOG_ERROR, "Ignore time out message");
			break;
		default:
			/*
			 * Includes CCCI_MD_MSG_ENTER_FLIGHT_MODE and
			 * ..._LEAVE_FLIGHT_MODE: measured, the blob ignores both
			 * in the ready and in the reset state ("Ignore
			 * msg:faf5000a at reset_state_handler"), and this daemon
			 * has no measured way to enter the flightmode state, so
			 * claiming a flight handler here would be invention.
			 */
			logp(ANDROID_LOG_INFO, "Ignore msg:%08x", hdr.data[1]);
			break;
		}
	}
}

int main(int argc, char **argv)
{
	unsigned int md_state = 0;
	unsigned int img_exist;
	char value[96];

	g_md = 0;
	if (argc == 2) {
		if (argv[1][0] >= '0' && argv[1][0] <= '2' && argv[1][1] == 0)
			g_md = argv[1][0] - '0';
		else
			logp(ANDROID_LOG_ERROR, "[Error]Invalid md sys id(%d)!",
			     atoi(argv[1]));
	} else {
		logp(ANDROID_LOG_INFO,
		     "[Warning]wrong parameter, so use original version!");
	}
	if (g_md >= MD_DEV_MAX)
		g_md = 0;
	snprintf(g_tag, sizeof(g_tag), "ccci_mdinit(%d)", g_md + 1);
	logp(ANDROID_LOG_INFO, "md_init ver:1.20");

	set_status(ST_INIT);

	/* feature flags the stock blob reads but does not act on for MD1 */
	(void)kcfg_value("EVDO_DT_SUPPORT", 0);
	(void)kcfg_value("MTK_LTE_DC_SUPPORT", 0);

	logp(ANDROID_LOG_INFO, "ccci port version:%d", port_version());

	wait_for_property("ro.crypto.state", NULL, 5000);
	prop_get("ro.crypto.state", value, "");
	logp(ANDROID_LOG_INFO, "ro.crypto.state=%s", value);
	if (!strcmp(value, "encrypted")) {
		logp(ANDROID_LOG_INFO,
		     "waiting vold.decrypt=trigger_restart_framework");
		wait_for_property("vold.decrypt", "trigger_restart_framework",
				  10000);
	} else {
		logp(ANDROID_LOG_INFO, "unencrypted!!");
	}
	if (!wait_for_property("service.nvram_init", "Ready", 30000))
		logp(ANDROID_LOG_ERROR,
		     "Get nvram restore ready fail! Warning for nvram!");

	set_status(ST_INIT_DONE);

	g_mon_fd = open_monitor();
	if (g_mon_fd < 0) {
		logp(ANDROID_LOG_ERROR, "open %s fail: %d", md_monitor_dev[g_md],
		     errno);
		perror(md_monitor_dev[g_md]);
		/* the stock blob returns -1 from this path, with no ioctl */
		return 255;
	}

	img_exist = probe_md_images();
	logp(ANDROID_LOG_INFO, "md_img_exist %d %d %d %d", img_exist & 1,
	     (img_exist >> 1) & 1, (img_exist >> 2) & 1, img_exist >> 3);
	ccci_ioctl(CCCI_IOC_SET_MD_IMG_EXIST, &img_exist);

	/* measured order: the time-sync port, then the mdlog boot data */
	start_time_sync();
	mdlog_boot_data();

	boot_modem();

	if (ccci_ioctl(CCCI_IOC_GET_MD_INFO, &md_state) < 0) {
		md_state = MD_STATE_BOOTING;
	}
	logp(ANDROID_LOG_INFO, "md%d type in kernel(%d)", g_md + 1, md_state);

	monitor_loop();
	return 0;
}
