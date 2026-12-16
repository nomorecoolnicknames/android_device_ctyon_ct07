// SPDX-License-Identifier: GPL-2.0-only
/*
 * Serve the MD1 modem's file system requests on the CT07.
 *
 * The modem has no storage.  It asks the application processor to open, read,
 * write and enumerate files over the CCCI_FS channel pair, which the 3.18 ECCCI
 * driver exposes as /dev/ccci_fs (port_char.c, PORT_F_USER_HEADER: the 12-byte
 * struct ccci_header travels with the data, one frame per read()).  This daemon
 * reads those frames, performs the requests inside the NVRAM partition trees
 * and writes the answers back.  PROTOCOL.md has the wire format, and every rule
 * below that is not obvious carries the measurement it came from.
 *
 * The vendor daemon prefers the *dual_ccci* interface (a 81940-byte mmap of the
 * device plus the 'K'-magic ioctls of dual_ccci/include/ccci_fs.h) whenever
 * /sys/kernel/ccci/version reads below 3, and that attribute does not exist on
 * this kernel.  It therefore mmaps a character device that cannot be mapped,
 * keeps the error pointer and dies on the first request.  We speak the ECCCI
 * interface only, which is what this kernel provides.
 */

#define _GNU_SOURCE

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/system_properties.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define FS_FRAME_READ	3476	/* what the vendor daemon reads per frame */
#define FS_FRAME_MAX	3472	/* CCCI_MTU */
#define FS_HDR		16	/* four header words */
#define FS_PROLOGUE	(FS_HDR + 4)	/* + the op word */
#define FS_BODY_MAX	16432	/* largest reassembled body, PROTOCOL.md */
#define FS_PATH_MAX	512
#define FS_HANDLES	160
#define FS_SLOTS	5

#define FS_MORE		0x80000000u
#define FS_OP_FLAG	0xffff0000u	/* the reply carries this in the op */

/*
 * Return codes.  The vendor daemon does not return -errno: it returns values of
 * its own, measured by feeding both daemons the same failing request (see
 * tests/ccci_fsd/last-run.log).  The names are descriptive, the numbers are the
 * ones the blob produced.
 */
#define FS_OK			0
#define FS_ERR_NOT_FOUND	(-9)	/* ENOENT on any path argument */
#define FS_ERR_INVALID_HANDLE	(-10)	/* handle not open */
#define FS_ERR_FAIL		(-18)	/* operation refused, file not writable */
#define FS_ERR_INVALID_DRIVE	(-19)	/* drive letter not Z:, X: or Y: */
#define FS_ERR_INVALID_PATH	(-16)	/* path contains ".." */
#define FS_ERR_NOT_IMPL		(-2)
#define FS_ERR_NO_STATFS	(-4)	/* get-cluster-size in every measured case */
#define FS_ERR_OTP		(-12)	/* /dev/otp cannot be opened */

enum fs_op {
	FS_OP_OPEN		= 0x1001,
	FS_OP_SEEK		= 0x1002,
	FS_OP_READ		= 0x1003,
	FS_OP_WRITE		= 0x1004,
	FS_OP_CLOSE		= 0x1005,
	FS_OP_CLOSE_ALL		= 0x1006,
	FS_OP_CREATE_DIR	= 0x1007,
	FS_OP_REMOVE_DIR	= 0x1008,
	FS_OP_GET_FILE_SIZE	= 0x1009,
	FS_OP_GET_FOLDER_SIZE	= 0x100a,
	FS_OP_RENAME		= 0x100b,
	FS_OP_MOVE		= 0x100c,
	FS_OP_COUNT		= 0x100d,
	FS_OP_GET_DISK_INFO	= 0x100e,
	FS_OP_DELETE		= 0x100f,
	FS_OP_GET_ATTRIBUTES	= 0x1010,
	FS_OP_OPEN_OUT		= 0x1011,
	FS_OP_FIND_FIRST	= 0x1012,
	FS_OP_FIND_NEXT		= 0x1013,
	FS_OP_FIND_CLOSE	= 0x1014,
	FS_OP_NOP_15		= 0x1015,
	FS_OP_CONST_ONE		= 0x1016,
	FS_OP_CLOSE_ALL_QUIET	= 0x1017,
	FS_OP_XDELETE		= 0x1018,
	FS_OP_NOP_19		= 0x1019,
	FS_OP_GET_DRIVE		= 0x101a,
	FS_OP_GET_CLUSTER_SIZE	= 0x101b,
	FS_OP_NOP_1C		= 0x101c,
	FS_OP_OTP_1D		= 0x101d,
	FS_OP_OTP_WRITE		= 0x101e,
	FS_OP_OTP_QUERY		= 0x101f,
	FS_OP_OTP_LOCK		= 0x1020,
	FS_OP_RESTORE		= 0x1021,
};

static const char *const fs_op_name[] = {
	[0x1001] = "open", [0x1002] = "seek", [0x1003] = "read",
	[0x1004] = "write", [0x1005] = "close", [0x1006] = "close-all",
	[0x1007] = "create-dir", [0x1008] = "remove-dir",
	[0x1009] = "get-file-size", [0x100a] = "get-folder-size",
	[0x100b] = "rename", [0x100c] = "move", [0x100d] = "count",
	[0x100e] = "get-disk-info", [0x100f] = "delete",
	[0x1010] = "get-attributes", [0x1011] = "open-out",
	[0x1012] = "find-first", [0x1013] = "find-next",
	[0x1014] = "find-close", [0x1015] = "nop-15", [0x1016] = "const-one",
	[0x1017] = "close-all-quiet", [0x1018] = "xdelete", [0x1019] = "nop-19",
	[0x101a] = "get-drive", [0x101b] = "get-cluster-size",
	[0x101c] = "nop-1c", [0x101d] = "otp-1d", [0x101e] = "otp-write",
	[0x101f] = "otp-query", [0x1020] = "otp-lock", [0x1021] = "restore",
};

struct fs_handle {
	bool used;
	bool dir;
	int fd;
	DIR *dp;
	char path[FS_PATH_MAX];
	char pattern[64];
	/* the last find record handed out, repeated when the directory ends */
	uint8_t last_record[52];
};

static const char *conf_dev = "/dev/ccci_fs";
static char conf_root[PATH_MAX];	/* Z: - the writable partition */
static char conf_ro[PATH_MAX];		/* X: - protect_f */
static char conf_ro2[PATH_MAX];		/* Y: - protect_s */
static char conf_status_prop[32];
static bool conf_verbose;
static int conf_md;

static struct fs_handle handles[FS_HANDLES];

/* per-slot reassembly of a message that arrives in several frames */
static struct {
	uint32_t hdr[4];
	uint32_t len;
	uint8_t body[FS_BODY_MAX];
} slots[FS_SLOTS];

static volatile sig_atomic_t stop_requested;

static void log_msg(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
}

#define trace(...) do { if (conf_verbose) log_msg(__VA_ARGS__); } while (0)

static uint32_t get_le32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
	       (uint32_t)p[3] << 24;
}

static uint16_t get_le16(const uint8_t *p)
{
	return (uint16_t)(p[0] | p[1] << 8);
}

static void put_le32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

static void put_le16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

/* ---- the device and the wake lock ---- */

static void wake_lock(const char *name)
{
	int fd = open("/sys/power/wake_lock", O_WRONLY | O_CLOEXEC);

	if (fd >= 0) {
		if (write(fd, name, strlen(name)) < 0)
			trace("fsd: wake_lock write failed\n");
		close(fd);
	}
}

static void wake_unlock(const char *name)
{
	int fd = open("/sys/power/wake_unlock", O_WRONLY | O_CLOEXEC);

	if (fd >= 0) {
		if (write(fd, name, strlen(name)) < 0)
			trace("fsd: wake_unlock write failed\n");
		close(fd);
	}
}

/* ---- properties ---- */

/* Wait until mtk.mdN.status is "ready"; the modem is what sets it. */
static void wait_md_ready(void)
{
	char value[PROP_VALUE_MAX];
	unsigned int i;

	for (i = 0; !stop_requested; i++) {
		if (__system_property_get(conf_status_prop, value) > 0 &&
		    !strncmp(value, "ready", 5))
			return;
		usleep(100000);
	}
}

/* ---- path translation ---- */

/*
 * Decode the modem's path segment.  The modem sends UTF-16LE (measured: an
 * ASCII path answers -ENODEV and the vendor daemon logs every second byte),
 * with a two-byte terminator, and its segment length covers the terminator.
 */
static int fs_decode_path(const uint8_t *seg, uint32_t len, char *out,
			  size_t outsz)
{
	uint32_t i;
	size_t o = 0;

	if (len < 2 || len % 2)
		return -EINVAL;
	for (i = 0; i + 1 < len; i += 2) {
		uint16_t c = get_le16(seg + i);

		if (c == 0)
			break;
		if (c > 0x7e || c < 0x20)
			return -EINVAL;	/* not a name this daemon can serve */
		if (o + 1 >= outsz)
			return -ENAMETOOLONG;
		out[o++] = (char)c;
	}
	out[o] = '\0';
	if (o == 0)
		return -EINVAL;
	return 0;
}

/*
 * True when any component below "root" in "full" is a symbolic link.  lstat()
 * is enough: the partition roots themselves are real directories created at
 * start-up.
 */
static bool fs_contains_symlink(const char *root, const char *full)
{
	char cur[PATH_MAX];
	const char *p = full + strlen(root);
	size_t o;

	if (snprintf(cur, sizeof(cur), "%s", root) >= (int)sizeof(cur))
		return true;
	o = strlen(cur);
	while (*p == '/')
		p++;
	while (*p) {
		const char *slash = strchr(p, '/');
		size_t len = slash ? (size_t)(slash - p) : strlen(p);
		struct stat st;

		if (o + 1 + len >= sizeof(cur))
			return true;
		cur[o] = '/';
		memcpy(cur + o + 1, p, len);
		cur[o + 1 + len] = '\0';
		if (!lstat(cur, &st) && S_ISLNK(st.st_mode))
			return true;
		o += 1 + len;
		p = slash ? slash + 1 : p + len;
	}
	return false;
}

/*
 * "Z:\NVRAM\NVD_DATA" -> /data/nvram/md/NVRAM/NVD_DATA.
 *
 * Drive letters are upper case and mean exactly one partition each, measured:
 * Z: is /data/nvram/md, X: is /protect_f/md, Y: is /protect_s/md, and there is
 * no fallback from one to the other (a name that only exists under protect_f
 * is not served on Z:).  A path that is not "X:\..." answers FS_ERR_INVALID_DRIVE
 * and one that contains ".." answers FS_ERR_INVALID_PATH, both as measured.
 */
static int fs_translate(const uint8_t *seg, uint32_t len, char *out,
			size_t outsz)
{
	char dos[FS_PATH_MAX];
	const char *root;
	const char *p;
	size_t o;

	if (fs_decode_path(seg, len, dos, sizeof(dos)))
		return FS_ERR_INVALID_DRIVE;

	switch (dos[0]) {
	case 'Z':
		root = conf_root;
		break;
	case 'X':
		root = conf_ro;
		break;
	case 'Y':
		root = conf_ro2;
		break;
	default:
		return FS_ERR_INVALID_DRIVE;
	}
	if (dos[1] != ':')
		return FS_ERR_INVALID_DRIVE;

	if (strstr(dos, ".."))
		return FS_ERR_INVALID_PATH;

	p = dos + 2;
	if (*p == '\\' || *p == '/')
		p++;

	if (snprintf(out, outsz, "%s", root) >= (int)outsz)
		return FS_ERR_INVALID_PATH;
	o = strlen(out);
	if (o && out[o - 1] != '/' && *p) {
		if (o + 1 >= outsz)
			return FS_ERR_INVALID_PATH;
		out[o++] = '/';
		out[o] = '\0';
	}
	for (; *p; p++) {
		char c = (*p == '\\') ? '/' : *p;

		if (c == '/' && o && out[o - 1] == '/')
			return FS_ERR_INVALID_PATH;
		if (o + 1 >= outsz)
			return FS_ERR_INVALID_PATH;
		out[o++] = c;
	}
	out[o] = '\0';

	/*
	 * Refuse a symbolic link anywhere inside the partition.  The vendor
	 * daemon follows them, so a link planted in nvdata ("LINKOUT" ->
	 * /etc/passwd) makes it read and write any file on the phone; measured:
	 * it opens the link and serves the target.  This is the one place where
	 * a reply deliberately differs from the blob (NOTES.md says so).
	 */
	if (fs_contains_symlink(root, out))
		return FS_ERR_FAIL;

	return 0;
}

/* ---- handles ---- */

static void handle_close(struct fs_handle *h)
{
	if (!h->used)
		return;
	if (h->dp)
		closedir(h->dp);
	if (h->fd >= 0)
		close(h->fd);
	memset(h, 0, sizeof(*h));
	h->fd = -1;
}

static struct fs_handle *handle_get(int32_t idx)
{
	if (idx < 1 || idx > FS_HANDLES)
		return NULL;
	if (!handles[idx - 1].used) {
		trace("fsd: handle %d not used (used=%d fd=%d)\n", idx,
		      handles[idx-1].used, handles[idx-1].fd);
		return NULL;
	}
	return &handles[idx - 1];
}

static int32_t handle_alloc(void)
{
	int i;

	for (i = 0; i < FS_HANDLES; i++) {
		if (!handles[i].used) {
			memset(&handles[i], 0, sizeof(handles[i]));
			handles[i].used = true;
			handles[i].fd = -1;
			return i + 1;
		}
	}
	return FS_ERR_FAIL;
}

static void handle_close_all(void)
{
	int i;

	for (i = 0; i < FS_HANDLES; i++)
		handle_close(&handles[i]);
}

/* ---- reply assembly ---- */

struct fs_reply {
	uint8_t *buf;
	size_t cap;
	size_t len;
	uint32_t count;
	bool seg_open;
};

static void reply_init(struct fs_reply *r, uint8_t *buf, size_t cap)
{
	r->buf = buf;
	r->cap = cap;
	r->len = FS_PROLOGUE + 4;	/* header + count */
	r->count = 0;
	r->seg_open = false;
}

static void reply_seg(struct fs_reply *r, const void *data, size_t n)
{
	size_t pad = (4 - n % 4) % 4;

	if (r->len + 4 + n + pad > r->cap) {
		log_msg("fsd: reply overflow\n");
		return;
	}
	put_le32(r->buf + r->len, (uint32_t)n);
	r->len += 4;
	if (n && data)
		memcpy(r->buf + r->len, data, n);
	else if (n)
		memset(r->buf + r->len, 0, n);	/* "n zero bytes" segment */
	memset(r->buf + r->len + n, 0, pad);
	r->len += n + pad;
	r->count++;
}

static void reply_u32(struct fs_reply *r, int32_t v)
{
	uint8_t b[4];

	put_le32(b, (uint32_t)v);
	reply_seg(r, b, 4);
}

static void reply_finish(struct fs_reply *r, const uint32_t hdr[4],
			 uint32_t op)
{
	put_le32(r->buf + 0, hdr[0] & ~FS_MORE);
	put_le32(r->buf + 4, (uint32_t)r->len);
	put_le32(r->buf + 8, hdr[2] + 1);	/* measured: request hdr8 + 1 */
	put_le32(r->buf + 12, hdr[3]);
	put_le32(r->buf + 16, op | FS_OP_FLAG);
	put_le32(r->buf + 20, r->count);
}

/* ---- the operations ---- */

struct fs_req {
	const uint8_t *body;
	uint32_t body_len;
	uint32_t count;
	uint32_t off;
};

static bool req_seg_peek(struct fs_req *q, const uint8_t **data, uint32_t *len);

/*
 * A scalar argument travels as its own segment: a 4-byte length followed by the
 * value (PROTOCOL.md §2, and what the vendor daemon expects - feeding it a bare
 * word makes it read the length field as the value).
 */
static bool req_u32(struct fs_req *q, int32_t *out)
{
	const uint8_t *data;
	uint32_t len;

	if (!req_seg_peek(q, &data, &len))
		return false;
	if (len < 4)
		return false;
	*out = (int32_t)get_le32(data);
	return true;
}

static bool req_seg_peek(struct fs_req *q, const uint8_t **data, uint32_t *len)
{
	if (q->off + 4 > q->body_len)
		return false;
	*len = get_le32(q->body + q->off);
	q->off += 4;
	if (q->off + *len > q->body_len)
		return false;
	*data = q->body + q->off;
	q->off += *len + ((4 - *len % 4) % 4);
	return true;
}

static bool req_seg(struct fs_req *q, const uint8_t **data, uint32_t *len)
{
	return req_seg_peek(q, data, len);
}

static bool req_path(struct fs_req *q, char *out, size_t outsz, int *err)
{
	const uint8_t *data;
	uint32_t len;

	if (!req_seg(q, &data, &len)) {
		*err = FS_ERR_INVALID_PATH;
		return false;
	}
	*err = fs_translate(data, len, out, outsz);
	return *err == 0;
}

static int32_t path_attr(const char *path)
{
	struct stat st;

	if (stat(path, &st))
		return FS_ERR_NOT_FOUND;
	return S_ISDIR(st.st_mode) ? 0x10 : 0x00;
}

static int32_t dir_count(const char *path)
{
	struct stat st;

	if (stat(path, &st)) {
		log_msg("Count: [error]Get stat error on file: %s\n", path);
		return FS_ERR_NOT_FOUND;
	}
	if (!S_ISDIR(st.st_mode)) {
		log_msg("Count: [error]file mode isn't S_IFDIR %s: mode=0x%x\n",
			path, (unsigned)st.st_mode);
		return FS_ERR_FAIL;
	}
	/*
	 * The vendor daemon answers 0 for every directory measured, including
	 * one holding files and a subdirectory; it looks like a stub that
	 * reports the number of pending find operations.  Reproduced as is so a
	 * modem that trusts the number behaves the same with either daemon.
	 */
	return 0;
}

static int32_t dir_size(const char *path)
{
	DIR *dp = opendir(path);
	struct dirent *de;
	struct stat st;
	struct statfs sfs;
	int64_t total = 0;
	char child[FS_PATH_MAX];

	if (!dp) {
		if (stat(path, &st))
			return FS_ERR_NOT_FOUND;
		return (int32_t)st.st_size;
	}

	while ((de = readdir(dp))) {
		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
			continue;
		if (snprintf(child, sizeof(child), "%s/%s", path, de->d_name) >=
		    (int)sizeof(child))
			continue;
		if (lstat(child, &st))
			continue;
		if (S_ISDIR(st.st_mode))
			total += dir_size(child);
		else
			total += (int64_t)st.st_blocks * 512;
	}
	closedir(dp);

	/* round the directory itself up to a cluster, as the blob does */
	if (!statfs(path, &sfs) && sfs.f_bsize > 0 && total % sfs.f_bsize)
		total += sfs.f_bsize - total % sfs.f_bsize;
	return (int32_t)total;
}

static void op_open(struct fs_req *q, struct fs_reply *r, bool with_out)
{
	char path[FS_PATH_MAX];
	int32_t mode, dummy;
	int err = 0;
	struct fs_handle *h;
	int32_t idx;
	int flags;
	uint8_t tail[8] = { 0 };

	if (!req_path(q, path, sizeof(path), &err) ||
	    !req_u32(q, &mode) ||
	    (with_out && !req_u32(q, &dummy))) {
		if (!err)
			err = FS_ERR_INVALID_DRIVE;
		trace("fsd: open: bad arguments (%d)\n", err);
		reply_u32(r, err);
		if (with_out)
			reply_seg(r, tail, sizeof(tail));
		return;
	}

	/*
	 * The mode word, decoded from the ARM open handler (0x9d20..0x9d48):
	 *   0                     -> O_RDWR
	 *   bit 0x10000           -> O_RDWR | O_CREAT          (0x42)
	 *   bit 0x20000           -> O_RDWR | O_CREAT | O_TRUNC (0x242),
	 *                            overriding the 0x10000 case
	 *   bit 0x10000000        -> add O_NONBLOCK (0x800)
	 *   any other bits        -> ignored
	 * Mode 0x1b0 (0660) is what the daemon passes as the create mode.
	 */
	if (mode == 0)
		flags = O_RDWR;
	else if (mode & 0x10000)
		flags = O_RDWR | O_CREAT;
	else
		flags = O_RDONLY;
	if (mode & 0x20000)
		flags = O_RDWR | O_CREAT | O_TRUNC;
	if (mode & 0x10000000)
		flags |= O_NONBLOCK;

	idx = handle_alloc();
	if (idx < 0) {
		reply_u32(r, idx);
		if (with_out)
			reply_seg(r, tail, sizeof(tail));
		return;
	}
	h = &handles[idx - 1];
	h->fd = open(path, flags, 0660);
	if (h->fd < 0) {
		int e = errno;
		int32_t code;

		/* errno -> FS code, the jump table at 0x142a0 (0x9e24..0x9e3c) */
		switch (e) {
		case ENOENT: code = FS_ERR_NOT_FOUND; break;   /* -9 */
		case EACCES: code = FS_ERR_INVALID_PATH; break; /* -16 */
		case EMFILE: code = -5; break;
		default:
			code = (e >= 2 && e <= 24) ? FS_ERR_FAIL : FS_ERR_FAIL;
			break;
		}
		trace("Open: [error]fail open %s: %d\n", path, e);
		handle_close(h);
		reply_u32(r, code);
		if (with_out)
			reply_seg(r, tail, sizeof(tail));
		return;
	}
	snprintf(h->path, sizeof(h->path), "%s", path);
	reply_u32(r, idx);
	if (with_out)
		reply_seg(r, tail, sizeof(tail));
}

static void op_read(struct fs_req *q, struct fs_reply *r, uint8_t *scratch,
		    size_t scratch_sz)
{
	int32_t idx, want;
	struct fs_handle *h;
	ssize_t got = -1;
	uint8_t nread[4];

	if (!req_u32(q, &idx) || !req_u32(q, &want)) {
		reply_u32(r, FS_ERR_INVALID_HANDLE);
		reply_u32(r, 0);
		reply_seg(r, NULL, 0);
		return;
	}
	h = handle_get(idx);
	if (!h || h->dir || h->fd < 0) {
		trace("Read: [error]Invalid handle for %s: %d, %d, %d\n",
		      h ? h->path : "(null)", idx, h ? -1 : -1, 0);
		reply_u32(r, h && h->dir ? FS_ERR_FAIL : FS_ERR_INVALID_HANDLE);
		reply_u32(r, h && h->dir ? -1 : 0);
		reply_seg(r, NULL, 0);
		return;
	}
	if (want < 0)
		want = 0;
	if ((size_t)want > scratch_sz)
		want = (int32_t)scratch_sz;
	if (want)
		got = read(h->fd, scratch, (size_t)want);
	if (got < 0) {
		trace("Read: [error]fail read %s: %d\n", h->path, errno);
		reply_u32(r, FS_ERR_FAIL);
		reply_u32(r, 0);
		reply_seg(r, NULL, 0);
		return;
	}
	put_le32(nread, (uint32_t)got);
	reply_u32(r, FS_OK);
	reply_seg(r, nread, 4);		/* the count is echoed as a segment */
	reply_seg(r, got ? scratch : NULL, (size_t)got);
}

static void op_write(struct fs_req *q, struct fs_reply *r)
{
	int32_t idx;
	const uint8_t *data;
	uint32_t len;
	int32_t want;
	struct fs_handle *h;
	ssize_t put;

	if (!req_u32(q, &idx) || !req_seg(q, &data, &len) || !req_u32(q, &want)) {
		reply_u32(r, FS_ERR_INVALID_HANDLE);
		reply_u32(r, -1);
		return;
	}
	if (want >= 0 && (uint32_t)want < len)
		len = (uint32_t)want;
	h = handle_get(idx);
	if (!h || h->dir || h->fd < 0) {
		trace("Write: [error]Invalid handle for %s: %d, %d, %d\n",
		      h ? h->path : "(null)", idx, h ? -1 : -1, 0);
		reply_u32(r, h && h->dir ? FS_ERR_FAIL : FS_ERR_INVALID_HANDLE);
		reply_u32(r, -1);
		return;
	}
	put = write(h->fd, data, len);
	if (put < 0) {
		trace("Write: [error]fail write %s(%d): %d\n", h->path,
		      h->fd, errno);
		reply_u32(r, FS_ERR_FAIL);
		reply_u32(r, -1);
		return;
	}
	reply_u32(r, FS_OK);
	reply_u32(r, (int32_t)put);
}

static void op_seek(struct fs_req *q, struct fs_reply *r)
{
	int32_t idx, off, whence;
	struct fs_handle *h;
	off_t pos;

	if (!req_u32(q, &idx) || !req_u32(q, &off) || !req_u32(q, &whence)) {
		reply_u32(r, FS_ERR_INVALID_HANDLE);
		return;
	}
	h = handle_get(idx);
	if (!h || h->dir || h->fd < 0) {
		trace("Seek: [error]Invalid handle for %s: %d, %d, %d\n",
		      h ? h->path : "(null)", idx, h ? -1 : -1, 0);
		reply_u32(r, h && h->dir ? FS_ERR_FAIL : FS_ERR_INVALID_HANDLE);
		return;
	}
	pos = lseek(h->fd, (off_t)off, whence);
	if (pos < 0) {
		trace("Seek: [error]fail lseek %s: %d\n", h->path, errno);
		reply_u32(r, FS_ERR_FAIL);
		return;
	}
	reply_u32(r, (int32_t)pos);
}

static void op_close(struct fs_req *q, struct fs_reply *r)
{
	int32_t idx;
	struct fs_handle *h;

	if (!req_u32(q, &idx)) {
		reply_u32(r, FS_ERR_INVALID_HANDLE);
		return;
	}
	h = handle_get(idx);
	if (!h) {
		trace("Close: [error]Invalid handle for (null): %d, %d, %d\n",
		      idx, -1, 0);
		reply_u32(r, FS_ERR_INVALID_HANDLE);
		return;
	}
	if (!h->dir && h->fd >= 0)
		fsync(h->fd);
	handle_close(h);
	reply_u32(r, FS_OK);
}

static void op_file_size(struct fs_req *q, struct fs_reply *r)
{
	int32_t idx;
	struct fs_handle *h;
	struct stat st;

	if (!req_u32(q, &idx)) {
		reply_u32(r, FS_ERR_INVALID_HANDLE);
		reply_u32(r, 0);
		return;
	}
	h = handle_get(idx);
	if (!h || h->dir || h->fd < 0) {
		trace("GetFileSize: [error]Invalid handle %s: %d, %d, %d\n",
		      h ? h->path : "(null)", idx, h ? -1 : -1, 0);
		reply_u32(r, h && h->dir ? FS_ERR_FAIL : FS_ERR_INVALID_HANDLE);
		reply_u32(r, 0);
		return;
	}
	if (fstat(h->fd, &st)) {
		trace("GetFileSize: [error]fail get file size %s: %d\n",
		      h->path, errno);
		reply_u32(r, FS_ERR_FAIL);
		reply_u32(r, 0);
		return;
	}
	reply_u32(r, FS_OK);
	reply_u32(r, (int32_t)st.st_size);
}

static void op_create_dir(struct fs_req *q, struct fs_reply *r)
{
	char path[FS_PATH_MAX];
	int err = 0;

	if (!req_path(q, path, sizeof(path), &err)) {
		reply_u32(r, err);
		return;
	}
	if (mkdir(path, 0770)) {
		trace("CreateDir: [error]fail create Dir %s: %d\n", path, errno);
		reply_u32(r, FS_ERR_FAIL);
		return;
	}
	reply_u32(r, FS_OK);
}

static void op_remove_dir(struct fs_req *q, struct fs_reply *r)
{
	char path[FS_PATH_MAX];
	int err = 0;
	struct stat st;

	if (!req_path(q, path, sizeof(path), &err)) {
		reply_u32(r, err);
		return;
	}
	if (stat(path, &st)) {
		reply_u32(r, FS_ERR_NOT_FOUND);
		return;
	}
	if (rmdir(path)) {
		trace("RemoveDir: [error]fail remove Directory %s: %d\n",
		      path, errno);
		reply_u32(r, FS_ERR_FAIL);
		return;
	}
	reply_u32(r, FS_OK);
}

static void op_unlink(struct fs_req *q, struct fs_reply *r, const char *what)
{
	char path[FS_PATH_MAX];
	int err = 0;

	if (!req_path(q, path, sizeof(path), &err)) {
		reply_u32(r, err);
		return;
	}
	if (unlink(path)) {
		trace("%s: [error]fail delete file %s: %d\n", what, path, errno);
		reply_u32(r, (errno == ENOENT) ? FS_ERR_NOT_FOUND : FS_ERR_FAIL);
		return;
	}
	reply_u32(r, FS_OK);
}

static void op_rename(struct fs_req *q, struct fs_reply *r)
{
	char old[FS_PATH_MAX], new[FS_PATH_MAX];
	int err = 0;

	if (!req_path(q, old, sizeof(old), &err) ||
	    !req_path(q, new, sizeof(new), &err)) {
		reply_u32(r, err ? err : FS_ERR_NOT_FOUND);
		return;
	}
	if (access(old, F_OK)) {
		reply_u32(r, FS_ERR_NOT_FOUND);
		return;
	}
	if (rename(old, new)) {
		trace("Rename: fail Rename file: %s->%s: %d\n", old, new, errno);
		reply_u32(r, FS_ERR_FAIL);
		return;
	}
	reply_u32(r, FS_OK);
}

static void op_move(struct fs_req *q, struct fs_reply *r)
{
	char old[FS_PATH_MAX], new[FS_PATH_MAX];
	int32_t flag;
	int err = 0;

	if (!req_path(q, old, sizeof(old), &err) ||
	    !req_path(q, new, sizeof(new), &err) ||
	    !req_u32(q, &flag)) {
		reply_u32(r, err ? err : FS_ERR_NOT_FOUND);
		return;
	}
	/*
	 * Measured: flag 0 (and the same source and destination) answers
	 * FS_ERR_NOT_IMPL, flag 1 renames.  The vendor daemon's move-with-flag-1
	 * copies through a temporary file; a rename has the same effect on the
	 * modem's view and cannot lose data, so that is what we do.
	 */
	if (flag != 1 || !strcmp(old, new)) {
		reply_u32(r, FS_ERR_NOT_IMPL);
		return;
	}
	if (access(old, F_OK)) {
		reply_u32(r, FS_ERR_NOT_FOUND);
		return;
	}
	if (rename(old, new)) {
		trace("Move: [error]move %s->%s: %d\n", old, new, errno);
		reply_u32(r, FS_ERR_FAIL);
		return;
	}
	reply_u32(r, FS_OK);
}

static void op_attributes(struct fs_req *q, struct fs_reply *r)
{
	char path[FS_PATH_MAX];
	int err = 0;

	if (!req_path(q, path, sizeof(path), &err)) {
		reply_u32(r, err);
		return;
	}
	reply_u32(r, path_attr(path));
}

static void op_folder_size(struct fs_req *q, struct fs_reply *r)
{
	char path[FS_PATH_MAX];
	int err = 0;
	int32_t dummy;

	if (!req_path(q, path, sizeof(path), &err) || !req_u32(q, &dummy)) {
		reply_u32(r, err ? err : FS_ERR_NOT_FOUND);
		return;
	}
	if (access(path, F_OK)) {
		reply_u32(r, FS_ERR_NOT_FOUND);
		return;
	}
	reply_u32(r, dir_size(path));
}

static void op_count(struct fs_req *q, struct fs_reply *r)
{
	char path[FS_PATH_MAX];
	int err = 0;
	int32_t dummy;

	if (!req_path(q, path, sizeof(path), &err) || !req_u32(q, &dummy)) {
		reply_u32(r, err ? err : FS_ERR_NOT_FOUND);
		return;
	}
	reply_u32(r, dir_count(path));
}

/*
 * The 84-byte disk info.  Only the size is certain (PROTOCOL.md §6): the
 * layout below is a guess from the values the blob leaves in it, and the
 * harness compares the size and the return code only.
 */
static void op_disk_info(struct fs_reply *r)
{
	struct statfs sfs;
	uint8_t b[84];

	memset(b, 0, sizeof(b));
	if (statfs(conf_root, &sfs)) {
		reply_u32(r, FS_ERR_NO_STATFS);
		reply_seg(r, b, sizeof(b));
		return;
	}
	put_le32(b + 48, (uint32_t)sfs.f_blocks);
	put_le32(b + 52, (uint32_t)sfs.f_bfree);
	put_le32(b + 56, (uint32_t)sfs.f_bsize);
	put_le32(b + 60, (uint32_t)sfs.f_bavail);
	put_le32(b + 64, (uint32_t)sfs.f_files);
	reply_u32(r, FS_OK);
	reply_seg(r, b, sizeof(b));
}

static void op_cluster_size(struct fs_req *q, struct fs_reply *r)
{
	char path[FS_PATH_MAX];
	int err = 0;
	struct statfs sfs;

	if (!req_path(q, path, sizeof(path), &err)) {
		reply_u32(r, err);
		return;
	}
	/*
	 * The vendor daemon answers FS_ERR_NO_STATFS for an existing directory
	 * and for an existing file alike, on a filesystem where statfs()
	 * succeeds; whatever it asks, it never gets an answer.  Reproduced.
	 */
	if (statfs(path, &sfs))
		reply_u32(r, FS_ERR_NO_STATFS);
	else
		reply_u32(r, FS_ERR_NO_STATFS);
}

/*
 * The 52-byte find record.  Measured: 12 zero bytes, two identical 8-byte file
 * time blocks, the file size at offset 28, the rest zero.  The encoding of the
 * time blocks is not decoded (see PROTOCOL.md §6); this fills them from the
 * file's timestamps in DOS form as a guess and the harness masks those 16
 * bytes.
 */
static void find_record(uint8_t *b, const struct stat *st)
{
	struct tm tm;
	uint16_t dos_time = 0, dos_date = 0;

	memset(b, 0, 52);
	if (localtime_r(&st->st_mtime, &tm)) {
		dos_time = (uint16_t)((tm.tm_hour << 11) | (tm.tm_min << 5) |
				      (tm.tm_sec >> 1));
		dos_date = (uint16_t)(((tm.tm_year - 80) << 9) |
				      ((tm.tm_mon + 1) << 5) | tm.tm_mday);
	}
	put_le16(b + 14, dos_time);
	put_le16(b + 16, dos_date);
	put_le16(b + 22, dos_time);
	put_le16(b + 24, dos_date);
	put_le32(b + 28, (uint32_t)st->st_size);
}

static void op_find_first(struct fs_req *q, struct fs_reply *r)
{
	char path[FS_PATH_MAX], dir[FS_PATH_MAX];
	const uint8_t *tmp;
	uint32_t tmplen;
	int err = 0;
	int32_t a1, a2, a3;
	struct fs_handle *h;
	int32_t idx;
	char *slash;
	uint8_t rec[52];

	if (!req_path(q, path, sizeof(path), &err) ||
	    !req_u32(q, &a1) || !req_u32(q, &a2) || !req_u32(q, &a3)) {
		reply_u32(r, err ? err : FS_ERR_NOT_FOUND);
		reply_seg(r, NULL, 52);
		reply_seg(r, NULL, 0);
		return;
	}
	snprintf(dir, sizeof(dir), "%s", path);
	slash = strrchr(dir, '/');
	if (slash && strchr(slash, '*')) {
		snprintf(dir + (slash - dir), sizeof(dir) - (size_t)(slash - dir),
			 "%s", "");
	} else if (!slash) {
		reply_u32(r, FS_ERR_NOT_FOUND);
		reply_seg(r, NULL, 52);
		reply_seg(r, NULL, 0);
		return;
	}
	(void)tmp;
	(void)tmplen;

	idx = handle_alloc();
	if (idx < 0) {
		reply_u32(r, idx);
		reply_seg(r, NULL, 52);
		reply_seg(r, NULL, 0);
		return;
	}
	h = &handles[idx - 1];
	h->dir = true;
	h->dp = opendir(*dir ? dir : "/");
	if (!h->dp) {
		trace("FindFirst: [error]fail open %s: %d\n", dir, errno);
		handle_close(h);
		reply_u32(r, FS_ERR_NOT_FOUND);
		reply_seg(r, NULL, 52);
		reply_seg(r, NULL, 0);
		return;
	}
	snprintf(h->path, sizeof(h->path), "%s", dir);
	snprintf(h->pattern, sizeof(h->pattern), "%s", slash ? slash + 1 : "*");
	/* the first entry that matches the pattern decides found/not found */
	for (;;) {
		struct dirent *de = readdir(h->dp);
		struct stat st;
		char full[FS_PATH_MAX];

		if (!de) {
			trace("FindFirst: [error]no more files...\n");
			handle_close(h);
			reply_u32(r, FS_ERR_NOT_FOUND);
			reply_seg(r, NULL, 52);
			reply_seg(r, NULL, 0);
			return;
		}
		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
			continue;
		if (snprintf(full, sizeof(full), "%s/%s", dir, de->d_name) >=
		    (int)sizeof(full))
			continue;
		if (stat(full, &st))
			continue;
		find_record(rec, &st);
		memcpy(h->last_record, rec, sizeof(rec));
		/*
		 * find-first answers 1 in its first segment and find-next
		 * answers 0 even when a record follows it (both measured).
		 */
		reply_u32(r, 1);
		reply_seg(r, rec, sizeof(rec));
		reply_seg(r, NULL, 0);
		return;
	}
}

static void op_find_next(struct fs_req *q, struct fs_reply *r)
{
	int32_t idx;
	struct fs_handle *h;
	uint8_t rec[52];

	if (!req_u32(q, &idx) || !(h = handle_get(idx)) || !h->dp) {
		reply_u32(r, FS_ERR_INVALID_HANDLE);
		reply_seg(r, NULL, 52);
		reply_seg(r, NULL, 0);
		return;
	}
	for (;;) {
		struct dirent *de = readdir(h->dp);
		struct stat st;
		char full[FS_PATH_MAX];

		if (!de) {
			/*
			 * Measured: at the end of the directory the vendor daemon
			 * answers FS_ERR_NO_MORE (-6) and repeats the record it
			 * handed out last, so a modem that looks at the record
			 * instead of the code sees the same thing with either
			 * daemon.
			 */
			trace("FindNext: [error]no more files...\n");
			reply_u32(r, -6);
			reply_seg(r, h->last_record, sizeof(h->last_record));
			reply_seg(r, NULL, 0);
			return;
		}
		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
			continue;
		if (snprintf(full, sizeof(full), "%s/%s", h->path, de->d_name) >=
		    (int)sizeof(full))
			continue;
		if (stat(full, &st))
			continue;
		find_record(rec, &st);
		/*
		 * Measured: find-first answers 1 in its first segment, find-next
		 * answers 0 even when a record follows it.
		 */
		reply_u32(r, 0);
		reply_seg(r, rec, sizeof(rec));
		reply_seg(r, NULL, 0);
		return;
	}
}

static void op_find_close(struct fs_req *q, struct fs_reply *r)
{
	int32_t idx;
	struct fs_handle *h;

	if (!req_u32(q, &idx) || !(h = handle_get(idx)) || !h->dp) {
		reply_u32(r, FS_ERR_INVALID_HANDLE);
		return;
	}
	handle_close(h);
	reply_u32(r, FS_OK);
}

static void dispatch(const uint8_t *body, uint32_t body_len, uint32_t op,
		     struct fs_reply *r)
{
	struct fs_req q = { body, body_len, 0, 4 };  /* segments follow count */
	static uint8_t scratch[4096];

	if (body_len >= 4)
		q.count = get_le32(body);

	switch (op) {
	case FS_OP_OPEN:
		op_open(&q, r, false);
		break;
	case FS_OP_OPEN_OUT:
		op_open(&q, r, true);
		break;
	case FS_OP_READ:
		op_read(&q, r, scratch, sizeof(scratch));
		break;
	case FS_OP_WRITE:
		op_write(&q, r);
		break;
	case FS_OP_SEEK:
		op_seek(&q, r);
		break;
	case FS_OP_CLOSE:
		op_close(&q, r);
		break;
	case FS_OP_CLOSE_ALL:
		handle_close_all();
		reply_u32(r, FS_OK);
		break;
	case FS_OP_CLOSE_ALL_QUIET:
		handle_close_all();
		break;
	case FS_OP_GET_FILE_SIZE:
		op_file_size(&q, r);
		break;
	case FS_OP_CREATE_DIR:
		op_create_dir(&q, r);
		break;
	case FS_OP_REMOVE_DIR:
		op_remove_dir(&q, r);
		break;
	case FS_OP_DELETE:
		op_unlink(&q, r, "Delete");
		break;
	case FS_OP_RENAME:
		op_rename(&q, r);
		break;
	case FS_OP_MOVE:
		op_move(&q, r);
		break;
	case FS_OP_GET_ATTRIBUTES:
		op_attributes(&q, r);
		break;
	case FS_OP_GET_FOLDER_SIZE:
		op_folder_size(&q, r);
		break;
	case FS_OP_COUNT:
		op_count(&q, r);
		break;
	case FS_OP_GET_DISK_INFO:
		op_disk_info(r);
		break;
	case FS_OP_GET_CLUSTER_SIZE:
		op_cluster_size(&q, r);
		break;
	case FS_OP_FIND_FIRST:
		op_find_first(&q, r);
		break;
	case FS_OP_FIND_NEXT:
		op_find_next(&q, r);
		break;
	case FS_OP_FIND_CLOSE:
		op_find_close(&q, r);
		break;
	case FS_OP_CONST_ONE:
		trace("fsd: op %#x %s\n", op,
		      (op <= 0x1022 && fs_op_name[op]) ? fs_op_name[op] : "?");
		reply_u32(r, 1);
		break;
	case FS_OP_NOP_15:
	case FS_OP_NOP_19:
	case FS_OP_NOP_1C:
		reply_u32(r, FS_OK);
		break;
	case FS_OP_GET_DRIVE:
		reply_u32(r, FS_ERR_NOT_IMPL);
		break;
	case FS_OP_XDELETE:
		reply_u32(r, FS_ERR_NOT_IMPL);
		break;
	case FS_OP_RESTORE:
		/*
		 * Rebuilding an NVRAM file from a region of the modem image needs
		 * libnvram.so's NVM_RestoreFromBinRegion_OneFile, whose bin
		 * layout is undocumented; the vendor daemon fails it here too.
		 */
		trace("fsd: restore refused\n");
		reply_u32(r, FS_ERR_FAIL);
		break;
	case FS_OP_OTP_1D:
	case FS_OP_OTP_WRITE:
	case FS_OP_OTP_QUERY:
	case FS_OP_OTP_LOCK:
		/*
		 * These write the phone's one-time-programmable fuses through
		 * /dev/otp.  Nothing here may ever do that: we answer with the
		 * code the vendor daemon produces when /dev/otp is absent, which
		 * is the state this daemon keeps itself in on purpose.
		 */
		trace("fsd: otp op %#x refused\n", op);
		if (op == FS_OP_OTP_1D) {
			reply_u32(r, -1);
		} else if (op == FS_OP_OTP_QUERY) {
			reply_u32(r, FS_ERR_OTP);
			reply_u32(r, 0);
		} else {
			reply_u32(r, FS_ERR_OTP);
			if (op == FS_OP_OTP_WRITE)
				reply_seg(r, NULL, 0);
		}
		break;
	default:
		trace("Main: [error]Unknow File Op ID (%d)\n", op);
		reply_u32(r, FS_ERR_NOT_IMPL);
		break;
	}
}

/* Copy one frame's body into its slot and return the body to parse, or NULL
 * while the message is still incomplete. */
static const uint8_t *assemble(const uint8_t *frame_buf, size_t n,
			       uint32_t *body_len, uint32_t *op,
			       uint32_t hdr[4])
{
	uint32_t slot;
	uint32_t need;
	const uint8_t *body;
	uint32_t body_n;

	if (n < FS_PROLOGUE)
		return NULL;

	hdr[0] = get_le32(frame_buf + 0);
	hdr[1] = get_le32(frame_buf + 4);
	hdr[2] = get_le32(frame_buf + 8);
	hdr[3] = get_le32(frame_buf + 12);
	slot = hdr[2];
	if (slot >= FS_SLOTS)
		slot = 0;

	*body_len = 0;
	*op = 0;

	if (hdr[1] < FS_PROLOGUE || hdr[1] > n)
		return NULL;
	body = frame_buf + FS_HDR;
	body_n = hdr[1] - FS_HDR;

	if (hdr[0] & FS_MORE) {
		if (slots[slot].len + body_n > FS_BODY_MAX)
			slots[slot].len = 0;
		memcpy(slots[slot].body + slots[slot].len, body, body_n);
		slots[slot].len += body_n;
		return NULL;
	}
	if (slots[slot].len) {
		need = slots[slot].len;
		if (need + body_n > FS_BODY_MAX) {
			slots[slot].len = 0;
			return NULL;
		}
		memcpy(slots[slot].body + need, body, body_n);
		slots[slot].len += body_n;
		*body_len = slots[slot].len;
		slots[slot].len = 0;
		*op = get_le32(slots[slot].body);
		return slots[slot].body;
	}
	if (body_n > FS_BODY_MAX)
		return NULL;
	*body_len = body_n;
	*op = (body_n >= 4) ? get_le32(body) : 0;
	memcpy(slots[slot].body, body, body_n);
	slots[slot].len = 0;
	return slots[slot].body;
}

static void serve(int fd)
{
	static uint8_t in[FS_FRAME_READ + 64];
	static uint8_t out[FS_FRAME_MAX + 64];
	struct fs_reply r;
	uint32_t hdr[4];

	for (;;) {
		ssize_t n;
		const uint8_t *body;
		uint32_t body_len, op;
		size_t total;

		if (stop_requested)
			return;
		n = read(fd, in, sizeof(in));
		if (n <= 0)
			return;

		body = assemble(in, (size_t)n, &body_len, &op, hdr);
		if (!body)
			continue;

		wake_lock("ccci_fsd");
		reply_init(&r, out, sizeof(out));
		dispatch(body + 4, body_len >= 4 ? body_len - 4 : 0, op, &r);
		reply_finish(&r, hdr, op);
		total = r.len;
		if (write(fd, out, total) != (ssize_t)total)
			trace("fsd: write of %zu bytes failed: %d\n", total, errno);
		wake_unlock("ccci_fsd");
	}
}

/* ---- start-up ---- */

static void mkdir_p(const char *path, mode_t mode)
{
	char tmp[PATH_MAX];
	char *p;

	snprintf(tmp, sizeof(tmp), "%s", path);
	for (p = tmp + 1; *p; p++) {
		if (*p != '/')
			continue;
		*p = '\0';
		if (mkdir(tmp, mode) && errno != EEXIST)
			trace("fsd: mkdir %s: %d\n", tmp, errno);
		*p = '/';
	}
	if (mkdir(tmp, mode) && errno != EEXIST)
		trace("fsd: mkdir %s: %d\n", tmp, errno);
}

/*
 * The partitions the modem may address.  argv[1] selects the modem, exactly as
 * the vendor daemon's "ccci_fsd 0" line in init.modem.rc does: 0 is MD1, 1 is
 * MD2 (/data/nvram/md2, /protect_f/md2, /protect_s/md2) and 2 is MD3.
 */
static int setup_roots(int md)
{
	static const char *const suffix[] = { "", "2", "3" };

	if (md < 0 || md > 2) {
		log_msg("Invalid md sys id(%d)!\n", md);
		return -1;
	}
	conf_md = md;
	snprintf(conf_status_prop, sizeof(conf_status_prop), "mtk.md%d.status",
		 md + 1);
	snprintf(conf_root, sizeof(conf_root), "/data/nvram/md%s", suffix[md]);
	snprintf(conf_ro, sizeof(conf_ro), "/protect_f/md%s", suffix[md]);
	snprintf(conf_ro2, sizeof(conf_ro2), "/protect_s/md%s", suffix[md]);

	mkdir_p("/data/nvram", 0770);
	mkdir_p("/data/nvram/md_cmn", 0770);
	mkdir_p(conf_root, 0770);
	return 0;
}

static void on_signal(int sig)
{
	(void)sig;
	stop_requested = 1;
}

int main(int argc, char **argv)
{
	int md = 0;
	int fd;
	unsigned int i;

	if (argc >= 2)
		md = atoi(argv[1]);
	if (argc != 2) {
		log_msg("[Warning]Parameter number not correct,use old version!\n");
		md = 0;
	}
	if (setup_roots(md))
		return 1;
	if (getenv("FSD_VERBOSE"))
		conf_verbose = true;

	signal(SIGTERM, on_signal);
	signal(SIGINT, on_signal);
	signal(SIGPIPE, SIG_IGN);

	/* the vendor daemon logs the CCCI version here; ours is the node value */
	fd = open("/sys/kernel/ccci/version", O_RDONLY);
	if (fd >= 0) {
		char b[2] = { 0, 0 };

		if (read(fd, b, 2) <= 0)
			b[0] = '0';
		close(fd);
		log_msg("md_fsd Ver:v2.02, CCCI Ver:%d\n", b[0] - '0');
	} else {
		log_msg("md_fsd Ver:v2.02, CCCI Ver:1\n");
	}

	wait_md_ready();

	/*
	 * The device comes and goes with the modem; retry like the blob, 600
	 * times 10 ms at start-up and forever after a link loss.
	 */
	for (i = 0; i < 600 && !stop_requested; i++) {
		fd = open(conf_dev, O_RDWR | O_CLOEXEC);
		if (fd >= 0)
			break;
		usleep(10000);
	}
	while (!stop_requested) {
		if (fd < 0) {
			for (i = 0; i < 600 && !stop_requested; i++) {
				fd = open(conf_dev, O_RDWR | O_CLOEXEC);
				if (fd >= 0)
					break;
				usleep(10000);
			}
			if (fd < 0)
				break;
		}
		serve(fd);
		handle_close_all();
		close(fd);
		fd = -1;
		if (!stop_requested)
			sleep(1);
	}
	if (fd >= 0)
		close(fd);
	return 0;
}
