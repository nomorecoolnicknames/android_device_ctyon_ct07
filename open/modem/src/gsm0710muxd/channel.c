/*
 * gsm0710muxd - channel table, pty creation and teardown.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

#include "muxd.h"

#define PTY_MASTER "/dev/ptmx"

/*
 * The stock table is .data.rel.ro.local:0x11c48, 13 entries of
 * {int dlci; int frame_size; const char *name;}. The creation order is the
 * table order, which is why pttycmd4 is DLC 1 and atci1 is DLC 26.
 */
static const struct {
	int dlci;
	const char *name;
} channel_table[] = {
	{ 0, NULL },
	{ 1, "/dev/radio/pttycmd4" },
	{ 2, "/dev/radio/pttynoti" },
	{ 3, "/dev/radio/pttycmd1" },
	{ 4, "/dev/radio/pttycmd2" },
	{ 5, "/dev/radio/pttycmd3" },
	{ 26, "/dev/radio/atci1" },
	{ 6, "/dev/radio/ptty2cmd4" },
	{ 7, "/dev/radio/ptty2noti" },
	{ 8, "/dev/radio/ptty2cmd1" },
	{ 9, "/dev/radio/ptty2cmd2" },
	{ 10, "/dev/radio/ptty2cmd3" },
	{ 27, "/dev/radio/atci2" },
};

#define CHANNEL_TABLE_ENTRIES \
	((int)(sizeof(channel_table) / sizeof(channel_table[0])))

/* creation order: the table order, control channel excluded, then the end */
const int muxd_channel_order[] = { 1, 2, 3, 4, 5, 26, 6, 7, 8, 9, 10, 27, -1 };

struct muxd_channel muxd_channels[GSM0710_MAX_CHANNELS];

void channel_table_init(void)
{
	int i;
	int j;

	for (i = 0; i < GSM0710_MAX_CHANNELS; i++) {
		struct muxd_channel *ch = &muxd_channels[i];

		logical_channel_close(ch);
		ch->number = i;
		ch->fd = -1;
		ch->ptsname = NULL;
		ch->devicename = (i != 0) ? PTY_MASTER : NULL;
		ch->name = NULL;
		ch->frame_size = MUXD_DEFAULT_FRAME_SIZE;
		ch->open = 0;
		ch->peer_fc_off = 0;
		ch->pending_len = 0;
		for (j = 0; j < CHANNEL_TABLE_ENTRIES; j++) {
			if (channel_table[j].dlci == i) {
				ch->name = channel_table[j].name;
				break;
			}
		}
	}
}

int setup_pty_interface(struct muxd_channel *ch)
{
	struct termios tio;
	char *pts;

	if (!ch->devicename)
		return -1;
	if (ch->fd >= 0)
		return 0;

	ch->fd = open(ch->devicename, O_RDWR | O_NOCTTY);
	if (ch->fd < 0) {
		MUX_LOG(2, "setup_pty_interface", "system-error: '%s' (code: %d)",
			strerror(errno), errno);
		return -1;
	}

	pts = ptsname(ch->fd);
	if (!pts) {
		MUX_LOG(2, "setup_pty_interface", "system-error: '%s' (code: %d)",
			strerror(errno), errno);
		close(ch->fd);
		ch->fd = -1;
		return -1;
	}
	free(ch->ptsname);
	ch->ptsname = strdup(pts);

	memset(&tio, 0, sizeof(tio));
	tio.c_iflag = IGNBRK;
	tio.c_cflag = CS8 | CREAD | CLOCAL | B460800;
	tio.c_cc[VMIN] = 1;
	if (tcsetattr(ch->fd, TCSANOW, &tio) < 0)
		MUX_LOG(2, "setup_pty_interface", "system-error: '%s' (code: %d)",
			strerror(errno), errno);
	tcflush(ch->fd, TCIFLUSH);

	if (strcmp(ch->devicename, PTY_MASTER) == 0) {
		if (grantpt(ch->fd) < 0)
			MUX_LOG(2, "setup_pty_interface",
				"system-error: '%s' (code: %d)", strerror(errno),
				errno);
		if (unlockpt(ch->fd) < 0)
			MUX_LOG(2, "setup_pty_interface",
				"system-error: '%s' (code: %d)", strerror(errno),
				errno);
	}

	/* The blob ignores the chown failure (rild runs as radio anyway). */
	if (chown(ch->ptsname, 1001, 1001) < 0)
		MUX_LOG(4, "setup_pty_interface", "chown %s failed: %s",
			ch->ptsname, strerror(errno));
	if (ch->name) {
		unlink(ch->name);
		chmod(ch->ptsname, 0660);
		if (symlink(ch->ptsname, ch->name) < 0) {
			MUX_LOG(2, "setup_pty_interface",
				"system-error: '%s' (code: %d)", strerror(errno),
				errno);
			return -1;
		}
		MUX_LOG(3, "setup_pty_interface", "symlink done,fd %d: %s->%s",
			ch->fd, ch->ptsname, ch->name);
	}
	MUX_LOG(3, "setup_pty_interface",
		"New channel properties: number: %d fd: %d device: %s", ch->number,
		ch->fd, ch->devicename);
	ch->pending_len = 0;
	fcntl(ch->fd, F_SETFL, fcntl(ch->fd, F_GETFL) | O_NONBLOCK);
	return 0;
}

void logical_channel_close(struct muxd_channel *ch)
{
	if (ch->fd >= 0) {
		MUX_LOG(3, "logical_channel_close",
			"loical_channel_close close(channel->fd);");
		close(ch->fd);
		ch->fd = -1;
	}
	free(ch->ptsname);
	ch->ptsname = NULL;
	if (ch->name && ch->number != 0)
		unlink(ch->name);
	ch->open = 0;
	ch->peer_fc_off = 0;
	ch->pending_len = 0;
}

void logical_channel_establish(struct muxd_channel *ch)
{
	write_frame(ch->number, NULL, 0, MUX_SABM | MUX_PF);
	MUX_LOG(3, "logical_channel_establish",
		"Connecting %s to virtual channel %d on %s",
		ch->ptsname ? ch->ptsname : "(none)", ch->number, mux.devicename);
}

/*
 * Can this channel take a frame of `len` bytes right now?
 *
 * The pty is opened O_NONBLOCK, but the stock binary's per-channel writer
 * blocks in write() when the application does not read, and its frame pump
 * stops with it: nothing is dropped, the modem simply is not read until the
 * application catches up. This implementation does the same: a channel that
 * still has bytes cached is not offered another frame, and the caller stops
 * taking frames off the modem until the cache is flushed.
 */
int pty_can_accept(struct muxd_channel *ch, int len)
{
	(void)len;
	if (ch->fd < 0)
		return 0;
	return ch->pending_len == 0;
}

int pty_write(struct muxd_channel *ch, const unsigned char *data, int len)
{
	int written;

	if (ch->fd < 0)
		return -1;
	if (len > (int)sizeof(ch->pending))
		return -1;
	if (ch->pending_len)
		return -1;
	written = write(ch->fd, data, len);
	if (written < 0) {
		if (errno != EAGAIN && errno != EWOULDBLOCK) {
			ch->pending_len = 0;
			return -1;
		}
		written = 0;
	}
	if (written < len) {
		memcpy(ch->pending, data + written, len - written);
		ch->pending_len = len - written;
		MUX_LOG(5, "pseudo_device_read", "%d bytes can't be written to channel %d",
			len - written, ch->number);
	}
	return len;
}

int pty_flush_pending(struct muxd_channel *ch)
{
	int written;

	if (ch->fd < 0 || ch->pending_len == 0)
		return 0;
	written = write(ch->fd, ch->pending, ch->pending_len);
	if (written < 0) {
		if (errno == EAGAIN || errno == EWOULDBLOCK)
			return 0;
		ch->pending_len = 0;
		return -1;
	}
	if (written < ch->pending_len) {
		memmove(ch->pending, ch->pending + written,
			ch->pending_len - written);
		ch->pending_len -= written;
	} else {
		ch->pending_len = 0;
	}
	return written;
}
