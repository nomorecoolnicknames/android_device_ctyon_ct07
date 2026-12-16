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
/* libnvram.so. The first argument is where the descriptor goes and the LID is
 * an integer - the prototype round 1 got wrong (spec section 7). */
int NVM_GetFileDesc(int *fd, int lid, int *size, int *rec_size, char is_read);
int NVM_CloseFileDesc(int fd);
int NVM_GetLIDByName(char *name);
int aee_system_exception(const char *mod, const char *file, int line,
			 const char *fmt, ...);
int release_wake_lock(const char *id);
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
#define CCCI_IOC_GET_MD_TYPE _IOR(CCCI_IOC_MAGIC, 31, unsigned int)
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

/*
 * The boot-time set-up requests, mt_ccci_common.h:349-372, under the kernel's
 * own names. Two of the numbers the stock blob uses are easy to mislabel and
 * were mislabelled in round 2's spec:
 *   0x40044326 is _IOW('C',38) = CCCI_IOC_UPDATE_SIM_SLOT_CFG, not GET_SIM_TYPE;
 *   0x4004431d is _IOW('C',29) = CCCI_IOC_SET_MD_IMG_EXIST, and it takes a
 *   pointer to an array of image types, not a bitmap.
 */
#define CCCI_IOC_SIM_SWITCH _IOW(CCCI_IOC_MAGIC, 20, unsigned int)
#define CCCI_IOC_SIM_SWITCH_TYPE _IOR(CCCI_IOC_MAGIC, 22, unsigned int)
#define CCCI_IOC_STORE_SIM_MODE _IOW(CCCI_IOC_MAGIC, 23, unsigned int)
#define CCCI_IOC_RELOAD_MD_TYPE _IO(CCCI_IOC_MAGIC, 25)
#define CCCI_IOC_UPDATE_SIM_SLOT_CFG _IOW(CCCI_IOC_MAGIC, 38, unsigned int)
#define CCCI_IOC_GET_CFG_SETTING _IOW(CCCI_IOC_MAGIC, 39, unsigned int)

/*
 * The IPC port's own requests, mt_ccci_common.h:385-391. All _IO, and the time
 * ones carry their argument as a value, not as a pointer.
 */
#define CCCI_IPC_UPDATE_TIME _IO('P', 4)
#define CCCI_IPC_WAIT_TIME_UPDATE _IO('P', 5)
#define CCCI_IPC_UPDATE_TIMEZONE _IO('P', 6)

#define CCCI_CFG_DIR "/data/ccci_cfg"
#define CCCI_SETTING_FILE "/data/ccci_cfg/settings"
#define CCCI_TIMEZONE_FILE "/data/ccci_cfg/timezone"
#define MTK_SSW_MODE_NODE "/sys/mtk_ssw/mode"
#define BOOT_MODE_NODE "/sys/class/BOOT/BOOT/boot/boot_mode"
#define IPC_TIME_DEV "/dev/ccci_ipc_5"

/* ccci_support.h:7 - what CCCI_IOC_GET_CFG_SETTING copies out. */
struct ccci_setting {
	int sim_mode;
	int slot1_mode;
	int slot2_mode;
};

/* mt_ccci_common.h:38-54: the loader's image numbers, and how many there are. */
#define MAX_IMG_NUM 13
enum {
	MD_IMG_2G = 1,
	MD_IMG_3G,
	MD_IMG_WG,
	MD_IMG_TG,
	MD_IMG_LWG,
	MD_IMG_LTG,
	MD_IMG_SGLTE,
};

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
static int g_evdo_dt_support;
static time_t g_bootup_time;
static char g_tag[24];
static int g_mon_fd = -1;
/* Global flag set by the ready-state EE routine (FUN_000078b0+0x4): the next
 * full BOOT_READY reports ril.mux.report.case=2 and clears it. */
static int g_ee_reported;
/* Set once the early-exception path has started emdlogger1; a later full
 * BOOT_READY does not start it a second time. */
static int g_mdlogger_started;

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
		if (i + 1 < loops)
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
 * The modem images the daemon probes, in the order of the stock blob's table
 * (0x13340; 36 bytes per entry, a 32-byte name and the loader number at +0x20)
 * and of the kernel's own MD_LOAD_TYPE. FUN_0000577c walks that table, builds
 * the firmware path, and collects the *loader number* of every image it finds
 * into a zero-filled array; that array is what it hands to
 * CCCI_IOC_SET_MD_IMG_EXIST (`memset` of 80 bytes at 0x5782, `str.w r6, [r4,
 * sb, lsl #2]` at 0x5968, the ioctl at 0x59f8).
 *
 * Round 2 called this value "img_exist", treated it as a bitmap and invented
 * bits for the images the firmware drop does not carry. There are no bits: the
 * entry is the loader number, which is why the lwg image shows 5 and the ltg
 * image 6 - the same numbers as modem_lwg and modem_ltg in
 * mt_ccci_common.h:42-43.
 */
struct md_img {
	const char *name;
	unsigned int type;
};

static const struct md_img md_imgs[] = {
	{ "modem_1_2g_n.img", MD_IMG_2G },
	{ "modem_1_3g_n.img", MD_IMG_3G },
	{ "modem_1_wg_n.img", MD_IMG_WG },
	{ "modem_1_tg_n.img", MD_IMG_TG },
	{ "modem_1_lwg_n.img", MD_IMG_LWG },
	{ "modem_1_ltg_n.img", MD_IMG_LTG },
	{ "modem_1_sglte_n.img", MD_IMG_SGLTE },
};

/*
 * Fill the array the ioctl gets: 13 words is MAX_IMG_NUM, the width the
 * kernel's u32 array view implies; the blob's own buffer is 20 words, zeroed
 * first, with the found entries at the front.
 */
static void probe_md_images(unsigned int *found_list, unsigned int *found)
{
	char path[128];
	size_t i;

	memset(found_list, 0, MAX_IMG_NUM * sizeof(unsigned int));
	*found = 0;
	for (i = 0; i < sizeof(md_imgs) / sizeof(md_imgs[0]); i++) {
		snprintf(path, sizeof(path), "/custom/etc/firmware/%s",
			 md_imgs[i].name);
		if (access(path, F_OK) != 0) {
			snprintf(path, sizeof(path), "/etc/firmware/%s",
				 md_imgs[i].name);
			if (access(path, F_OK) != 0) {
				logp(ANDROID_LOG_DEBUG, "looking for %s...", path);
				continue;
			}
		}
		logp(ANDROID_LOG_INFO, "looking for %s...", path);
		logp(ANDROID_LOG_INFO, "find %s", path);
		found_list[*found] = md_imgs[i].type;
		(*found)++;
	}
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
 * The two project-config names the stock blob asks for, with the values the
 * stock libccci_util.so returns for them on this phone
 * (spec/libccci_util.SPEC.md: BOOTUP_MODE_SLOT1 is "0", BOOTUP_MODE_SLOT2 is
 * "1", both with return 0). The caller uses the default 1 when the query fails.
 *
 * Only reached when /sys/kernel/ccci/kcfg_setting says EVDO_DT_SUPPORT is 1,
 * which the CT07 project config does not: measured, [EVDO_DT_SUPPORT]:0, so this
 * branch is not exercised by any test. Written from the blob (0x6c5e..0x6d14)
 * so that an EVDO_DT port does not silently lose it.
 */
static int prj_cfg_value(const char *name, int def)
{
	const char *v = NULL;

	if (!strcmp(name, "BOOTUP_MODE_SLOT1"))
		v = "0";
	else if (!strcmp(name, "BOOTUP_MODE_SLOT2"))
		v = "1";
	if (v == NULL)
		return def;
	return v[0] - '0';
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


/* ---------------------------------------------------------------- settings */

/*
 * ccci_setting_dump, FUN_00003f3c in the stock blob: one log line for the title
 * and one per field. Measured text (tests/ccci_mdinit case 01):
 *   "ccci_setting_dump:Kernel ccci_cfg" "SIM_mode:0x0" "slot1_mode:0x0" ...
 */
static void setting_dump(const char *title, const struct ccci_setting *st)
{
	logp(ANDROID_LOG_INFO, "ccci_setting_dump:%s", title);
	logp(ANDROID_LOG_INFO, "SIM_mode:0x%x", (unsigned int)st->sim_mode);
	logp(ANDROID_LOG_INFO, "slot1_mode:0x%x", (unsigned int)st->slot1_mode);
	logp(ANDROID_LOG_INFO, "slot2_mode:0x%x", (unsigned int)st->slot2_mode);
}

/*
 * The sim mode the modem should boot with, from /sys/mtk_ssw/mode.
 *
 * The node exists on this kernel: CONFIG_CUSTOM_KERNEL_SSW="ssw_single_v2"
 * (arch/arm64/configs/ct07_go_defconfig:206) and ssw_sysfs_init() in
 * drivers/misc/mediatek/ssw/ssw_single_v2/sim_switch.c:76 adds the kobject with
 * a NULL parent, so it lands at /sys/mtk_ssw (kobject_add_internal leaves the
 * parent empty and sysfs_create_dir_ns falls back to sysfs_root_kn,
 * fs/sysfs/dir.c). Its "mode" attribute (S_IRUGO, sim_switch.c:111) prints
 * "0x%x\n" of sim_mode_curr, which starts at SINGLE_TALK_MDSYS = 0x1.
 *
 * The daemon reads 8 bytes and takes byte 2 minus '0' (0x6dfa..0x6e0e), i.e. it
 * parses exactly one hex digit of "0xN". Anything else - an open failure or a
 * short read - is ssw 0 ("Open mtk_ssw fail!" / "Can't read ssw default!").
 */
static int ssw_default_mode(void)
{
	char buf[8];
	int fd, n, mode = 0;

	fd = open(MTK_SSW_MODE_NODE, O_RDONLY);
	if (fd < 0) {
		logp(ANDROID_LOG_INFO, "Open mtk_ssw fail!");
		return 0;
	}
	logp(ANDROID_LOG_INFO, "%s open OK", MTK_SSW_MODE_NODE);
	memset(buf, 0, sizeof(buf));
	n = (int)read(fd, buf, sizeof(buf));
	close(fd);
	if (n <= 0) {
		logp(ANDROID_LOG_INFO, "Can't read ssw default!");
		return 0;
	}
	mode = (unsigned char)buf[2] - '0';
	logp(ANDROID_LOG_INFO, "ssw default is %d!", mode);
	return mode & 0xff;
}

/*
 * cal_boot_setting, FUN_00006998, the whole boot-time sim set-up.
 *
 * Measured call for call in tests/ccci_mdinit (case 10 and the sim cases). The
 * record in /data/ccci_cfg/settings is 12 bytes: the sim mode and the two slot
 * modes, i.e. exactly struct ccci_setting; 0xff everywhere means "no record"
 * (the blob memsets 0xff after a short read and only treats 0xffffffff as
 * "nothing stored").
 */
static void cal_boot_setting(void)
{
	struct ccci_setting rec;
	struct ccci_setting kern;
	unsigned int slot_cfg[4];
	unsigned int type = 0, ssw, value;
	int fd, n, changed = 0;
	int slot1_default = 1, slot2_default = 1;
	struct stat stbuf;

	if (stat(CCCI_CFG_DIR, &stbuf) < 0) {
		logp(ANDROID_LOG_INFO, "No /data/ccci_cfg dir.");
		if (mkdir(CCCI_CFG_DIR, 0700) < 0)
			logp(ANDROID_LOG_INFO, "mkdir for ccci_cfg failed.");
	}

	memset(&rec, 0xff, sizeof(rec));
	fd = open(CCCI_SETTING_FILE, O_RDWR | O_CREAT, 0600);
	if (fd < 0) {
		logp(ANDROID_LOG_ERROR, "open setting file fail: %d", errno);
		logp(ANDROID_LOG_ERROR,
		     "cal_boot_setting,ccci_setting_init failed,errno=%d.", errno);
	} else {
		n = (int)read(fd, &rec, sizeof(rec));
		if (n != (int)sizeof(rec)) {
			memset(&rec, 0xff, sizeof(rec));
			logp(ANDROID_LOG_INFO, "Using default setting");
		}
		close(fd);
	}

	memset(&kern, 0, sizeof(kern));
	if (ioctl(g_mon_fd, CCCI_IOC_GET_CFG_SETTING, &kern) < 0) {
		logp(ANDROID_LOG_ERROR,
		     "cal_boot_setting,CCCI_IOC_GET_CFG_SETTING failed,errno=%d.",
		     errno);
	} else {
		setting_dump("Kernel ccci_cfg", &kern);
	}

	if (g_evdo_dt_support) {
		/*
		 * Only for an EVDO_DT project (0x6c5e..0x6d14): the project
		 * config supplies the two slot modes, default 1 when the query
		 * fails. They are used further down, where a record that says
		 * 0xffffffff (no slot mode stored) is replaced by them, and they
		 * go to the telephony properties.
		 */
		slot1_default = prj_cfg_value("BOOTUP_MODE_SLOT1", 1);
		slot2_default = prj_cfg_value("BOOTUP_MODE_SLOT2", 1);
	}

	logp(ANDROID_LOG_INFO, "Begin to set sim mode!");
	ssw = (unsigned int)ssw_default_mode();
	type = 0;
	if (ioctl(g_mon_fd, CCCI_IOC_SIM_SWITCH_TYPE, &type) < 0)
		logp(ANDROID_LOG_ERROR, "ioctl SIM_SWITCH_TYPE failed, errno=%d",
		     errno);

	value = ssw | (type << 16);
	if (rec.sim_mode == -1) {
		/* nothing stored yet: keep the switch position */
		logp(ANDROID_LOG_INFO, "Using ssw default(0x%x)!", value);
		rec.sim_mode = (int)value;
		changed = 1;
		if (ioctl(g_mon_fd, CCCI_IOC_STORE_SIM_MODE, &rec.sim_mode) < 0)
			logp(ANDROID_LOG_ERROR, "store sim mode failed, errno=%d",
			     errno);
	} else if ((unsigned int)rec.sim_mode == value) {
		logp(ANDROID_LOG_INFO, "No need store mode(0x%x) to kernel!",
		     value);
	} else {
		unsigned int old = (unsigned int)rec.sim_mode | (type << 16);
		unsigned int mode = old;

		if (ioctl(g_mon_fd, CCCI_IOC_SIM_SWITCH, &mode) < 0)
			logp(ANDROID_LOG_ERROR, "ioctl SIM_SWITCH failed, errno=%d",
			     errno);
		rec.sim_mode = (int)value;
		changed = 1;
		logp(ANDROID_LOG_INFO, "storing mode(0x%x) to kernel!", old);
		if (ioctl(g_mon_fd, CCCI_IOC_STORE_SIM_MODE, &mode) < 0)
			logp(ANDROID_LOG_ERROR, "store sim mode failed, errno=%d",
			     errno);
	}

	/*
	 * The ioctl argument buffer is zeroed at the top of the routine and only
	 * the EVDO path fills the two slot words (memset of 16 bytes at 0x69d2,
	 * the two stores at 0x7212/0x7216 are inside `if (g_evdo)`). Measured on
	 * CT07: 01000000 01000000 00000000 00000000, i.e. the slot words are
	 * zero while the dump below - which prints the *record*, not this buffer
	 * - shows 0xffffffff for them.
	 */
	if (g_evdo_dt_support) {
		char prop[32];

		if (rec.slot1_mode == -1)
			rec.slot1_mode = slot1_default;
		if (rec.slot2_mode == -1)
			rec.slot2_mode = slot2_default;
		snprintf(prop, sizeof(prop), "%d", rec.slot1_mode);
		__system_property_set("mtk_telephony_mode_slot1", prop);
		snprintf(prop, sizeof(prop), "%d", rec.slot2_mode);
		__system_property_set("mtk_telephony_mode_slot2", prop);
	}

	/*
	 * The last request of the sequence: _IOW('C',38), which is
	 * CCCI_IOC_UPDATE_SIM_SLOT_CFG and not GET_SIM_TYPE. Word 0 says
	 * whether the config changed; the driver stores the rest and pushes
	 * CCCI_MD_MSG_CFG_UPDATE back to this same monitor port
	 * (port_char.c:796-816), which is why the daemon sees a configuration
	 * update right after its own boot.
	 */
	slot_cfg[0] = (unsigned int)changed;
	slot_cfg[1] = (unsigned int)rec.sim_mode;
	slot_cfg[2] = g_evdo_dt_support ? (unsigned int)rec.slot1_mode : 0;
	slot_cfg[3] = g_evdo_dt_support ? (unsigned int)rec.slot2_mode : 0;
	if (ioctl(g_mon_fd, CCCI_IOC_UPDATE_SIM_SLOT_CFG, slot_cfg) < 0)
		logp(ANDROID_LOG_ERROR, "ioctl UPDATE_SIM_SLOT_CFG failed, errno=%d",
		     errno);
	setting_dump("Update kernel ccci cfg", &rec);
}

/*
 * ccci_setting_update, FUN_00006568, the handler of CCCI_MD_MSG_CFG_UPDATE: read
 * the kernel's copy back and write it to the settings file. Measured log:
 * "ccci_setting_dump:Kernel ccci_cfg", the three fields, "Setting write".
 */
static void setting_update(void)
{
	struct ccci_setting kern;
	int fd, n;

	memset(&kern, 0, sizeof(kern));
	if (ioctl(g_mon_fd, CCCI_IOC_GET_CFG_SETTING, &kern) < 0) {
		logp(ANDROID_LOG_ERROR,
		     "ccci_setting_update,CCCI_IOC_GET_CFG_SETTING failed,errno=%d.",
		     errno);
		return;
	}
	setting_dump("Kernel ccci_cfg", &kern);
	logp(ANDROID_LOG_INFO, "Setting write");
	fd = open(CCCI_SETTING_FILE, O_RDWR | O_CREAT, 0600);
	if (fd < 0) {
		logp(ANDROID_LOG_ERROR, "Open setting file fail:%d", errno);
		return;
	}
	n = (int)write(fd, &kern, sizeof(kern));
	if (n != (int)sizeof(kern))
		logp(ANDROID_LOG_ERROR, "Setting write fail:%d", errno);
	close(fd);
}

/* ------------------------------------------------------------ modem type */

/*
 * The md type record, lid 19 = /data/nvram/APCFG/APRDCL/MD_Type, four bytes
 * (peer re-nvram's record table). FUN_00004464 reads it and returns -1 when the
 * record is missing; the daemon then pushes the value into the kernel with
 * CCCI_IOC_RELOAD_MD_TYPE. Never invented: on a phone without the record the
 * kernel keeps the type it selected from the firmware it finds.
 */
static int nvram_md_type(void)
{
	int fd = -1, size = 0, rec_size = 0, type = -1;
	int n;

	if (NVM_GetFileDesc(&fd, 19, &size, &rec_size, 0) < 0 || fd < 0) {
		logp(ANDROID_LOG_ERROR,
		     "Fail to get md type nvram file descriptor");
		return -1;
	}
	if (size < (int)sizeof(int)) {
		logp(ANDROID_LOG_ERROR, "Fail to read md type nvram file");
		NVM_CloseFileDesc(fd);
		return -1;
	}
	n = (int)read(fd, &type, sizeof(type));
	NVM_CloseFileDesc(fd);
	if (n != (int)sizeof(type)) {
		logp(ANDROID_LOG_ERROR, "Fail to read md type nvram file");
		return -1;
	}
	logp(ANDROID_LOG_INFO, "get md%d type in nvram(%d)", g_md + 1, type);
	return type;
}

/* ------------------------------------------------------------- time sync */

/*
 * FUN_00009ebc: the last time the modem was told the time, kept in
 * /data/ccci_cfg/timezone (four bytes, despite the name).
 */
static int load_timezone(int *tz)
{
	int fd, n;

	logp(ANDROID_LOG_INFO, "load_timezone++");
	fd = open(CCCI_TIMEZONE_FILE, O_RDONLY);
	if (fd < 0) {
		logp(ANDROID_LOG_ERROR, "Open time zone setting fail(R):%d(%d)",
		     fd, errno);
		return -1;
	}
	n = (int)read(fd, tz, sizeof(*tz));
	if (n != (int)sizeof(*tz)) {
		logp(ANDROID_LOG_ERROR, "Read time zone setting fail(R):%d(%d)",
		     n, errno);
		close(fd);
		return -1;
	}
	close(fd);
	return 0;
}

static void save_timezone(int tz)
{
	int fd, n;

	logp(ANDROID_LOG_INFO, "save_timezone++");
	fd = open(CCCI_TIMEZONE_FILE, O_RDWR | O_CREAT, 0600);
	if (fd < 0) {
		logp(ANDROID_LOG_ERROR, "Open time zone setting fail:%d(%d)",
		     fd, errno);
		return;
	}
	n = (int)write(fd, &tz, sizeof(tz));
	if (n != (int)sizeof(tz))
		logp(ANDROID_LOG_ERROR, "Write time zone setting fail:%d(%d)",
		     n, errno);
	close(fd);
}

static int g_ipc_fd = -1;
static pthread_mutex_t g_time_lock = PTHREAD_MUTEX_INITIALIZER;

/*
 * monitor_time_update_thread, FUN_0000a05c. The port is *not* read: the daemon
 * blocks in CCCI_IPC_WAIT_TIME_UPDATE (_IO('P',5), port_ipc.c:174) and answers
 * with CCCI_IPC_UPDATE_TIME (_IO('P',4)) carrying the time as the argument, not
 * as a pointer; the driver then sends it to the modem itself
 * (FEATURE_MD_GET_CLIB_TIME, eccci/mt6735/ccci_config.h:46). When the time moved
 * since the last answer the daemon also writes it to /data/ccci_cfg/timezone.
 */
static void *time_update_thread(void *arg)
{
	int tz = (int)(long)arg;

	logp(ANDROID_LOG_INFO, "Umonitor_time_update_thread begin to run");
	for (;;) {
		struct timeval tv;
		int ret;

		pthread_mutex_lock(&g_time_lock);
		ret = ioctl(g_ipc_fd, CCCI_IPC_WAIT_TIME_UPDATE, 0);
		if (ret == 0) {
			gettimeofday(&tv, NULL);
			if (tz != (int)tv.tv_sec) {
				tz = (int)tv.tv_sec;
				save_timezone(tz);
			}
			if (ioctl(g_ipc_fd, CCCI_IPC_UPDATE_TIME,
				  (void *)(long)tz) < 0)
				logp(ANDROID_LOG_ERROR,
				     "Update time to md by ipc port fail(%d)",
				     errno);
		} else if (errno != EINTR) {
			logp(ANDROID_LOG_ERROR,
			     "Update time to md by ipc port fail(%d)", errno);
		}
		pthread_mutex_unlock(&g_time_lock);
	}
	return NULL;
}

/*
 * time_srv_init, FUN_00009f50: open the IPC port, hand the driver the time zone
 * once (CCCI_IPC_UPDATE_TIMEZONE, _IO('P',6), argument by value), and start the
 * thread above. Measured: the open is part of the boot sequence, right before
 * the mdlog boot data.
 */
static void time_srv_init(void)
{
	pthread_t th;
	int tz = 0;

	logp(ANDROID_LOG_INFO, "time_srv_init++");
	g_ipc_fd = open(IPC_TIME_DEV, O_RDWR);
	if (g_ipc_fd < 0) {
		logp(ANDROID_LOG_ERROR, "Open ipc port %d fail", 2);
		return;
	}
	if (load_timezone(&tz) < 0) {
		struct timeval tv;

		gettimeofday(&tv, NULL);
		tz = (int)tv.tv_sec;
	}
	if (ioctl(g_ipc_fd, CCCI_IPC_UPDATE_TIMEZONE, (void *)(long)tz) < 0)
		logp(ANDROID_LOG_ERROR, "Set default tz by ipc port fail(%d)",
		     errno);
	if (pthread_create(&th, NULL, time_update_thread, (void *)(long)tz) == 0)
		pthread_detach(th);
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

/*
 * The stop sequence of a READY state (and of the flight-mode leave path):
 * four services. Between gsm0710muxd and emdlogger1 the stock blob polls
 * debug.md.reset for 6 x 50 ms when it is not set (the normal CT07 case).
 * The three-service variant is what the bootup/init/reset states use; it
 * does not touch emdlogger1 and has no debug.md.reset wait.
 */
static void stop_up_layers4(void)
{
	char buf[16];
	int i;

	logp(ANDROID_LOG_INFO, "stop all up layer service");
	stop_service("ril-daemon-mtk", 300);
	stop_service("ccci_fsd", 0);
	stop_service("gsm0710muxd", 0);
	if (prop_get("debug.md.reset", buf, "0") > 0 && !strcmp(buf, "0")) {
		for (i = 0; i < 6; i++) {
			prop_get("debug.md.reset", buf, "0");
			if (strcmp(buf, "0"))
				break;
			usleep(50 * 1000);
		}
	}
	stop_service("emdlogger1", 2000);
	g_mdlogger_started = 0;
	release_wake_lock("ccci_fsd");
}

static void stop_up_layers3(void)
{
	if (g_mdlogger_started) {
		stop_up_layers4();
		return;
	}
	logp(ANDROID_LOG_INFO, "stop all up layer service");
	stop_service("ril-daemon-mtk", 300);
	stop_service("ccci_fsd", 0);
	stop_service("gsm0710muxd", 0);
	release_wake_lock("ccci_fsd");
}

static void stop_fsd_only(void)
{
	stop_service("ccci_fsd", 0);
	if (g_mdlogger_started) {
		stop_service("emdlogger1", 2000);
		g_mdlogger_started = 0;
	}
	release_wake_lock("ccci_fsd");
}

/* measured order at "start all ccci up layer services" */
static void start_up_layers(void)
{
	logp(ANDROID_LOG_INFO, "start all ccci up layer services");
	if (!g_mdlogger_started) {
		logp(ANDROID_LOG_INFO, "start mdlogger");
		start_service("emdlogger1", 0);
	}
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
	record_bootup_time();
	set_status(ST_BOOTUP);
	logp(ANDROID_LOG_INFO, "modem boot up, set runtime data");
	if (ccci_ioctl(CCCI_IOC_SEND_RUN_TIME_DATA, NULL) == 0)
		return;
	logp(ANDROID_LOG_ERROR, "Set runtime data fail, try again after 1s ");
	sleep(1);
	ccci_ioctl(CCCI_IOC_SEND_RUN_TIME_DATA, NULL);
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
	if (g_status == ST_READY) {
		g_ee_reported = 1;
		notify_rild();
	} else if (g_status == ST_BOOTUP || g_status == ST_RESET ||
		   g_status == ST_INIT_DONE) {
		logp(ANDROID_LOG_INFO,
		     "start mdlogger when MD exception early happens at %s",
		     g_status == ST_BOOTUP ? "boot_up_state" :
		     g_status == ST_RESET ? "reset_state" : "init_done_state");
		g_mdlogger_started = 1;
		start_service("emdlogger1", 2000);
	}
}

/*
 * FUN_0000459c: read /sys/class/BOOT/BOOT/boot/boot_mode (3 bytes) and answer
 * whether the phone booted into META mode, which is the first byte '1'. It is
 * called before the md type push, before starting the upper layers and before a
 * stop; each caller skips its work when the answer is "meta". Measured read
 * size 3, measured text "fail to open %s: " and "fail to read %s".
 */
static int boot_mode_meta(void)
{
	char b[3];
	int fd, n;

	fd = open(BOOT_MODE_NODE, O_RDONLY);
	if (fd < 0) {
		logp(ANDROID_LOG_INFO, "fail to open %s: %d", BOOT_MODE_NODE,
		     errno);
		perror(BOOT_MODE_NODE);
		return 0;
	}
	n = (int)read(fd, b, sizeof(b));
	close(fd);
	if (n <= 0) {
		logp(ANDROID_LOG_INFO, "fail to read %s", BOOT_MODE_NODE);
		perror(BOOT_MODE_NODE);
		return 0;
	}
	return b[0] == '1';
}

/*
 * The SBP record, lid 25 = /data/nvram/APCFG/APRDCL/MD_SBP, 24 bytes (peer
 * re-nvram's record table). The stock blob looks the LID up by *path*
 * (NVM_GetLIDByName with the full file name, measured in case 10), reads it
 * with get_nvram_ef_data and pushes a code with CCCI_IOC_SET_MD_SBP_CFG.
 *
 * What is not done here: the record is not interpreted. The blob's own log
 * ("Store md sbp code! ... sbp1, flag1, sbp2, flag2, times") shows four fields
 * and a "needs store" mask whose offsets are not decoded, and on this kernel the
 * code the modem gets comes from CONFIG_MTK_MD_SBP_CUSTOM_VALUE through
 * CCCI_IOC_GET_MD_SBP_CFG (port_char.c:840-874) unless somebody sets it. A wrong
 * guess here would put a wrong signing parameter into the modem, so the lookup
 * and the log are reproduced and the push is left out: unknown, and what would
 * settle it is a decode of the routine that logs "Store md sbp code!".
 */
static void sbp_code(void)
{
	static char path[] = "/data/nvram/APCFG/APRDCL/MD_SBP";
	int meta = boot_mode_meta();
	int lid = NVM_GetLIDByName(path);

	logp(ANDROID_LOG_INFO, "Store sbp file start... metamode:%d,md_sbp_lid:%d",
	     meta, lid);
	if (lid < 0) {
		logp(ANDROID_LOG_ERROR, "Error!! get sbp lid fail!!!%d", lid);
		return;
	}
	logp(ANDROID_LOG_INFO, "Store sbp file End.");
}

static void ready(void)
{
	if (g_status == ST_BOOTUP) {
		logp(ANDROID_LOG_INFO, "modem ready");
		/*
		 * Measured order: mtk.md<md+1>.starttime first, then the status,
		 * then the upper layers. The blob does *not* write
		 * ril.mux.report.case on this path (round 1 assumed it did).
		 */
		publish_starttime();
		set_status(ST_READY);
		if (g_ee_reported) {
			logp(ANDROID_LOG_INFO, "set ril.mux.report.case 2");
			__system_property_set("ril.mux.report.case", "2");
			g_ee_reported = 0;
		}
		if (!boot_mode_meta())
			start_up_layers();
		else
			logp(ANDROID_LOG_INFO, "skip start up layer in meta mode");
	} else {
		/* BOOT_READY in any other state only updates the starttime. */
		publish_starttime();
	}
}

static void start_md_sequence(int report_active, int skip_delay)
{
	char v[16];

	set_status(ST_RESET);
	if (report_active) {
		unsigned int type = 0;

		if (ioctl(g_mon_fd, CCCI_IOC_GET_MD_TYPE, &type) == 0) {
			snprintf(v, sizeof(v), "%u", type);
			__system_property_set("ril.active.md", v);
		} else {
			logp(ANDROID_LOG_ERROR,
			     "[Active MD]get md type fail: %d(%d)", -1, errno);
		}
	}
	start_service("ccci_fsd", 2000);
	if (!skip_delay)
		sleep(1);
	logp(ANDROID_LOG_INFO, "Begin to start md");
	mdlog_boot_data();
	while (ccci_ioctl(CCCI_IOC_DO_START_MD, NULL) != 0) {
		logp(ANDROID_LOG_ERROR,
		     "Triggert modem reset ioctl fail, try again after 1s");
		sleep(1);
	}
}

/* Wait for ril.getccci.response: 5 polls 100 ms apart in the stock blob. */
static void wait_rild_response(void)
{
	char buf[16];
	int i;

	for (i = 0; i < 5; i++) {
		if (prop_get("ril.getccci.response", buf, NULL) > 0)
			return;
		if (i + 1 < 5)
			usleep(100 * 1000);
	}
}


/*
 * FUN_00004f04: "mediatek.debug.md.reset.wait". "none" (the default) waits
 * nothing; a value 1..9 sleeps that many seconds with "Wait modem %ds to reset
 * md"; anything else is "Wait modem time invalid:%s". Measured: with the property
 * unset the function logs nothing at all, which is the CT07 case.
 */
static void reset_wait_property(void)
{
	char buf[16];
	int seconds;

	if (prop_get("mediatek.debug.md.reset.wait", buf, "none") <= 0)
		return;
	if (!strcmp(buf, "none"))
		return;
	seconds = atoi(buf);
	logp(ANDROID_LOG_INFO, "Wait modem %ds to reset md", seconds);
	if (seconds >= 1 && seconds <= 9)
		sleep((unsigned int)seconds);
	else
		logp(ANDROID_LOG_INFO, "Wait modem time invalid:%s", buf);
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
			setting_update();
			break;
		case CCCI_MD_MSG_BOOT_UP:
			if (g_status == ST_INIT_DONE || g_status == ST_RESET) {
				boot_up();
			} else {
				record_bootup_time();
				logp(ANDROID_LOG_INFO, "Ignore msg:%08x", hdr.data[1]);
			}
			break;
		case CCCI_MD_MSG_BOOT_READY:
			ready();
			break;
		case CCCI_MD_MSG_EXCEPTION:
			exception();
			break;
		case CCCI_MD_MSG_RESET:
			switch (g_status) {
			case ST_READY:
				logp(ANDROID_LOG_INFO,
				     "reset modem at boot ready state");
				set_status(ST_WAIT_RESET);
				if (!boot_mode_meta()) {
					reset_wait_property();
					if (ioctl(g_mon_fd, CCCI_IOC_DO_STOP_MD, 0) < 0)
						logp(ANDROID_LOG_ERROR, "Stop md fail");
					stop_up_layers4();
				}
				break;
			case ST_BOOTUP:
				logp(ANDROID_LOG_INFO,
				     "reset modem at boot up state");
				set_status(ST_WAIT_RESET);
				if (!boot_mode_meta()) {
					reset_wait_property();
					if (ioctl(g_mon_fd, CCCI_IOC_DO_STOP_MD, 0) < 0)
						logp(ANDROID_LOG_ERROR, "Stop md fail");
					stop_fsd_only();
				}
				break;
			case ST_STOP:
				start_md_sequence(0, 0);
				break;
			default:
				logp(ANDROID_LOG_INFO, "Ignore msg:%08x", hdr.data[1]);
				break;
			}
			break;
		case CCCI_MD_MSG_RESET_RETRY:
			if (g_status == ST_RESET || g_status == ST_INIT_DONE) {
				set_status(ST_WAIT_RESET);
				if (!boot_mode_meta())
					stop_up_layers3();
			} else {
				logp(ANDROID_LOG_INFO, "Ignore msg:%08x", hdr.data[1]);
			}
			break;
		case CCCI_MD_MSG_READY_TO_RESET:
			if (g_status == ST_WAIT_RESET) {
				logp(ANDROID_LOG_INFO,
				     "All up layer ready, begin to reset");
				start_md_sequence(1, 1);
			} else if (g_status == ST_WAIT_STOP) {
				logp(ANDROID_LOG_INFO,
				     "All up layer ready, the stop is complete");
				set_status(ST_STOP);
			} else {
				logp(ANDROID_LOG_INFO, "Ignore msg:%08x", hdr.data[1]);
			}
			break;
		case CCCI_MD_MSG_STOP_MD_REQUEST:
			switch (g_status) {
			case ST_READY:
				logp(ANDROID_LOG_INFO,
				     "stop modem at boot ready state");
				set_status(ST_WAIT_STOP);
				if (!boot_mode_meta())
					stop_up_layers4();
				break;
			case ST_BOOTUP:
				logp(ANDROID_LOG_INFO,
				     "stop modem at boot up state");
				set_status(ST_WAIT_STOP);
				if (!boot_mode_meta())
					stop_up_layers3();
				break;
			case ST_RESET:
				set_status(ST_WAIT_STOP);
				if (!boot_mode_meta())
					stop_up_layers3();
				break;
			case ST_INIT_DONE:
				set_status(ST_WAIT_STOP);
				if (!boot_mode_meta())
					stop_up_layers3();
				break;
			case ST_WAIT_RESET:
				set_status(ST_STOP);
				break;
			default:
				logp(ANDROID_LOG_INFO, "Ignore msg:%08x", hdr.data[1]);
				break;
			}
			break;
		case CCCI_MD_MSG_START_MD_REQUEST:
			if (g_status == ST_STOP) {
				logp(ANDROID_LOG_INFO, "start modem at stop state");
				start_md_sequence(0, 0);
			} else {
				logp(ANDROID_LOG_INFO, "Ignore msg:%08x", hdr.data[1]);
			}
			break;
		case CCCI_MD_MSG_BOOT_TIMEOUT:
			if (g_status == ST_BOOTUP) {
				set_status(ST_WAIT_RESET);
				if (!boot_mode_meta())
					stop_up_layers3();
			} else {
				logp(ANDROID_LOG_INFO, "Ignore time out message");
			}
			break;
		case CCCI_MD_MSG_ENTER_FLIGHT_MODE:
			if (g_status == ST_READY) {
				set_status(ST_FLIGHT);
				stop_fsd_only();
			} else {
				logp(ANDROID_LOG_INFO, "Ignore msg:%08x", hdr.data[1]);
			}
			break;
		case CCCI_MD_MSG_LEAVE_FLIGHT_MODE:
			if (g_status == ST_FLIGHT) {
				set_status(ST_WAIT_RESET);
				wait_rild_response();
				stop_up_layers4();
			} else {
				logp(ANDROID_LOG_INFO, "Ignore msg:%08x", hdr.data[1]);
			}
			break;
		default:
			logp(ANDROID_LOG_INFO, "Ignore msg:%08x", hdr.data[1]);
			break;
		}
	}
}

int main(int argc, char **argv)
{
	unsigned int md_state = 0;
	unsigned int img_list[MAX_IMG_NUM];
	unsigned int img_found = 0;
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

	/*
	 * The feature flags. EVDO_DT_SUPPORT selects the sim-slot set-up in
	 * cal_boot_setting; MTK_ECCI_C2K and MTK_LTE_DC_SUPPORT are read and
	 * logged by the stock blob and change nothing on a single-modem phone.
	 */
	g_evdo_dt_support = kcfg_value("EVDO_DT_SUPPORT", 0);
	logp(ANDROID_LOG_INFO, "[ft_evdo_dt_support]:%d", g_evdo_dt_support);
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
	if (!wait_for_property("service.nvram_init", "Ready", 30000)) {
		logp(ANDROID_LOG_ERROR,
		     "Get nvram restore ready fail! Warning for nvram!");
		aee_system_exception(g_tag, "external.ccci_mdinit", 1,
				     "Nvram restore is not completed and blocked md to boot!");
	}

	set_status(ST_INIT_DONE);

	g_mon_fd = open_monitor();
	if (g_mon_fd < 0) {
		logp(ANDROID_LOG_ERROR, "open %s fail: %d", md_monitor_dev[g_md],
		     errno);
		perror(md_monitor_dev[g_md]);
		/* the stock blob returns -1 from this path, with no ioctl */
		return 255;
	}

	probe_md_images(img_list, &img_found);
	logp(ANDROID_LOG_INFO, "md_img_exist %u %u %u %u", img_list[0],
	     img_list[1], img_list[2], img_list[3]);
	if (ioctl(g_mon_fd, CCCI_IOC_SET_MD_IMG_EXIST, img_list) < 0)
		logp(ANDROID_LOG_ERROR, "ioctl SET_MD_IMG_EXIST failed, errno=%d",
		     errno);

	/*
	 * Measured order after the image probe (case 10, and the same in every
	 * case): "Begin to set md type!", the boot-mode gate, the NVRAM md type
	 * (lid 19) and its push into the kernel, then the modem/rild name lines
	 * and the SBP record, then the settings file and the sim mode, then the
	 * time-sync port, then the mdlog boot data, then the boot node.
	 */
	logp(ANDROID_LOG_INFO, "Begin to set md type!");
	if (!boot_mode_meta()) {
		int md_type = nvram_md_type();

		if (md_type != -1) {
			logp(ANDROID_LOG_INFO, "storing md%d type(%d) to kernel!",
			     g_md, md_type);
			if (ioctl(g_mon_fd, CCCI_IOC_RELOAD_MD_TYPE,
				  &md_type) < 0)
				logp(ANDROID_LOG_ERROR,
				     "reload md type failed, errno=%d", errno);
		} else {
			logp(ANDROID_LOG_ERROR,
			     "Error: Fail to get modem type from nvram!");
		}
	}
	logp(ANDROID_LOG_INFO, "Current muxd: %s, rild:%s", "gsm0710muxd",
	     "ril-daemon-mtk");
	sbp_code();

	cal_boot_setting();

	/* measured order: the time-sync port, then the mdlog boot data */
	time_srv_init();
	mdlog_boot_data();

	boot_modem();

	if (ccci_ioctl(CCCI_IOC_GET_MD_INFO, &md_state) < 0)
		md_state = 0;
	if (md_state == 0)
		logp(ANDROID_LOG_INFO, "MD version is not ready now");
	else
		logp(ANDROID_LOG_INFO, "md%d version in kernel(0x%x)",
		     g_md + 1, md_state);

	monitor_loop();
	return 0;
}
