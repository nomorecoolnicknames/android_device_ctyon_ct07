/*
 * gsm0710muxd - mux bring-up and the event loop.
 *
 * The stock binary uses one thread per role (poll, serial read, frame
 * assembly, per-pty reader, retry writer). This implementation keeps the same
 * externally visible behaviour with a single select() loop.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "muxd.h"

#define SETUP_TIMEOUT 5		/* seconds to wait for the opening UAs */
#define READ_CHUNK 512

static int setup_complete;
static void pseudo_device_read(struct muxd_channel *ch);
static int channel_setup_done;

static void switch_rild(void)
{
	prop_set("ctl.stop", "ril-daemon");
	MUX_LOG(2, "watchdog", "ril-daemon stopped!");
	prop_set("ctl.start", "ril-daemon-mtk");
	MUX_LOG(2, "watchdog", "ril-daemon-mtk started!");
	MUX_LOG(2, "watchdog", "muxd switch to user radio");
}

static void rx_drop(int count)
{
	if (count <= 0)
		return;
	if (count > mux.rx_len)
		count = mux.rx_len;
	memmove(mux.rx, mux.rx + count, mux.rx_len - count);
	mux.rx_len -= count;
}

static void handle_command(const unsigned char *data, int len)
{
	unsigned char cmd;
	int i;
	int idx;
	unsigned int addr = 0;
	int dlci;
	int status;
	struct muxd_channel *ch;

	MUX_LOG(7, "handle_command", "Enter");
	if (len < 1)
		return;
	cmd = data[0];

	if ((cmd & 0x02) == 0) {
		switch (cmd & ~0x02) {
		case MUX_CMD_MSC:
			MUX_LOG(4, "handle_command",
				"The mobile station receives acknowledgment of MSC msg");
			break;
		case MUX_CMD_TEST:
			MUX_LOG(4, "handle_command",
				"The mobile station didn't support the command sent");
			break;
		default:
			MUX_LOG(4, "handle_command",
				"Command Acknowledged by the mobile station");
			break;
		}
		return;
	}

	/* skip over the first EA-extended address field */
	i = 0;
	while (i < len && !(data[i] & 0x01))
		i++;
	idx = i + 1;
	while (idx < len && !(data[idx] & 0x01)) {
		addr = ((data[idx] >> 1) | (addr << 7)) & 0x7f;
		idx++;
	}
	if (idx < len)
		addr = ((data[idx] >> 1) | (addr << 7)) & 0x7f;

	switch (cmd & ~0x02) {
	case MUX_CMD_MSC:
		if (idx + 2 >= len) {
			MUX_LOG(3, "handle_command",
				"Modem status command, but no info. i: %d, len: %d, data-len: %d",
				idx + 1, len, addr);
			send_command(cmd & ~0x02, data + 1, len - 1);
			return;
		}
		dlci = data[idx + 1] >> 2;
		status = data[idx + 2];
		MUX_LOG(6, "handle_command",
			"Modem status command on channel %d", dlci);
		if (dlci <= 0 || dlci >= GSM0710_MAX_CHANNELS) {
			send_command(cmd & ~0x02, data + 1, len - 1);
			return;
		}
		ch = &muxd_channels[dlci];
		if (!ch->open) {
			send_command(cmd & ~0x02, data + 1, len - 1);
			return;
		}
		if (status & 0x02) {
			MUX_LOG(5, "handle_command",
				"No frames allowed, channel id=%d,tx_fc_off=%d",
				dlci, ch->peer_fc_off);
			if (!ch->peer_fc_off) {
				ch->peer_fc_off = 1;
				MUX_LOG(6, "_fc_chokePty", "Chock Pty of Channel:%d",
					dlci);
			}
		} else {
			MUX_LOG(5, "handle_command",
				"Frames allowed, channel id=%d,tx_fc_off=%d",
				dlci, ch->peer_fc_off);
			if (ch->peer_fc_off) {
				ch->peer_fc_off = 0;
				MUX_LOG(6, "_fc_releasePty",
					"Release Pty of Channel:%d", dlci);
				MUX_LOG(6, "handle_command",
					"Tell blocked thread: Recv FC On!");
				pseudo_device_read(ch);
			}
		}
		send_command(cmd & ~0x02, data + 1, len - 1);
		return;
	case MUX_CMD_CLD:
		MUX_LOG(3, "handle_command",
			"The mobile station requested mux-mode termination");
		mux.state = MUX_STATE_CLOSING;
		send_command(cmd & ~0x02, data + 1, len - 1);
		return;
	case MUX_CMD_PSC:
	case MUX_CMD_FCON:
	case 0x81:
		/*
		 * No flow-control action (this daemon has none, and neither has the
		 * blob), but they are answered: the blob's dispatch sends all three
		 * of these to its echo epilogue (0x8250, 0x825e, 0x826a -> 0x9010),
		 * which clears bit 1 and writes the information field back on DLC 0
		 * with control 0xef.
		 */
		MUX_LOG(4, "handle_command", "Command %d echoed back", cmd);
		send_command(cmd & ~0x02, data + 1, len - 1);
		return;
	default:
		MUX_LOG(3, "handle_command",
			"Unknown command (%d) from the control channel", cmd);
		return;
	}
}

/*
 * Tell the modem to stop (or resume) sending on a channel whose pty has no
 * room. The stock binary does this from its pty write path: an information
 * field of {0xe3, 0x05, address, status}, where the status is 0x8f when the
 * pty is choked and 0x8d when it is free again (bit 1 of 0x8f is the same
 * flow-control bit the modem uses in its own MSC). Measured on the stock blob
 * with a channel whose reader does not read: "e3 05 13 8f" when the pty
 * refused a write and "e3 05 13 8d" after it was drained.
 */
static void send_msc_flow(int dlci, int no_frames)
{
	unsigned char info[3];

	info[0] = 0x05;
	info[1] = (unsigned char)(0x03 | (dlci << 2));
	info[2] = no_frames ? 0x8f : 0x8d;
	MUX_LOG(5, "extract_frames", "Channel %d %s, telling the modem", dlci,
		no_frames ? "has not been read" : "is read again");
	send_command(MUX_CMD_MSC | 0x02, info, sizeof(info));
}

/*
 * Hand one received frame to its channel. Returns -1 when the channel cannot
 * take it right now, in which case the frame stays in the reassembly buffer
 * and the modem is not read until the channel drains.
 */
static int frame_received(int dlci, unsigned char ctrl,
			  const unsigned char *data, int len)
{
	unsigned char type = ctrl & ~MUX_PF;
	struct muxd_channel *ch;

	if (dlci < 0 || dlci >= GSM0710_MAX_CHANNELS)
		return 0;
	ch = &muxd_channels[dlci];

	MUX_LOG(7, "extract_frames", "Get a complete frame. ch:%d, ctrl:%d, len:%d",
		dlci, ctrl, len);

	switch (type) {
	case MUX_UIH:
	case MUX_UI:
		if (dlci == 0) {
			MUX_LOG(6, "extract_frames",
				"Frame channel == 0, control channel command");
			handle_command(data, len);
			break;
		}
		MUX_LOG(6, "extract_frames", "Frame is UI or UIH");
		if (ch->fd < 0 || ch->ptsname == NULL) {
			MUX_LOG(4, "extract_frames",
				"channel%d needs to be reopened", dlci);
			break;
		}
		if (!pty_can_accept(ch, len)) {
			if (!ch->flow_stopped) {
				ch->flow_stopped = 1;
				send_msc_flow(dlci, 1);
			}
			MUX_LOG(5, "extract_frames",
				"Channel %d has not been read, holding its next frame",
				dlci);
			return -1;
		}
		MUX_LOG(5, "extract_frames",
			"Writing %d byte frame received on channel %d to %s", len,
			dlci, ch->ptsname);
		pty_write(ch, data, len);
		if (ch->pending_len > 0 && !ch->flow_stopped) {
			/* the pty has no room: stop the modem on this channel */
			ch->flow_stopped = 1;
			send_msc_flow(dlci, 1);
		}
		break;
	case MUX_SABM:
		if (!ch->open) {
			MUX_LOG(4, "extract_frames",
				"Received SABM even though channel %d was already closed",
				dlci);
		}
		if (dlci == 0) {
			MUX_LOG(5, "extract_frames", "Control channel opened");
		} else {
			MUX_LOG(5, "extract_frames", "Logical channel %d opened",
				dlci);
		}
		ch->open = 1;
		write_frame(dlci, NULL, 0, MUX_UA | MUX_PF);
		break;
	case MUX_UA:
		MUX_LOG(6, "extract_frames", "Frame is UA");
		if (dlci == 0) {
			MUX_LOG(5, "extract_frames", "Control channel opened");
			ch->open = 1;
			break;
		}
		if (!ch->open) {
			MUX_LOG(5, "extract_frames", "Logical channel %d opened",
				dlci);
			ch->open = 1;
		} else {
			MUX_LOG(5, "extract_frames",
				"Channel Opened:ignore this UA frame for channel=%d",
				dlci);
		}
		break;
	case MUX_DM:
		MUX_LOG(5, "extract_frames",
			"DM received, so the channel %d was already closed", dlci);
		ch->open = 0;
		break;
	case MUX_DISC:
		if (ch->open) {
			MUX_LOG(5, "extract_frames", "Logical channel %d closed",
				dlci);
			write_frame(dlci, NULL, 0, MUX_UA | MUX_PF);
			if (dlci == 0) {
				MUX_LOG(5, "extract_frames",
					"Control channel closed");
				logical_channel_close(ch);
			} else {
				logical_channel_close(ch);
				setup_pty_interface(ch);
				MUX_LOG(3, "watchdog",
					"Restarted thread listening on %s",
					ch->ptsname ? ch->ptsname : "(none)");
			}
		} else {
			MUX_LOG(5, "extract_frames",
				"Received DISC even though channel %d was already closed",
				dlci);
		}
		break;
	default:
		MUX_LOG(4, "extract_frames", "Not an information frame");
		break;
	}
	return 0;
}

void extract_frames(int budget)
{
	int consumed;
	int done = 0;

	(void)budget;
	consumed = 0;
	if (mux.rx_blocked)
		return;

	while (mux.rx_len >= 4) {
		unsigned char *buf = mux.rx;
		int pos;
		int hdr;
		int len;
		unsigned char fcs;
		int total;

		/* find the start flag */
		pos = 0;
		while (pos < mux.rx_len && buf[pos] != 0xf9)
			pos++;
		if (pos > 0) {
			MUX_LOG(7, "gsm0710_base_buffer_get_frame",
				"Leave. No start frame 0xf9 found in bytes stored in GSM0710 buffer");
			rx_drop(pos);
			consumed += pos;
			continue;
		}
		if (mux.rx_len < 4)
			break;
		if (buf[1] == 0xf9) {
			/* consecutive start flags */
			rx_drop(1);
			consumed += 1;
			continue;
		}

		len = buf[3];
		if (len & 1) {
			len >>= 1;
			hdr = 4;
		} else {
			if (mux.rx_len < 5)
				break;
			len = (len >> 1) | (buf[4] << 7);
			hdr = 5;
		}
		if (len > MUXD_MAX_FRAME_SIZE) {
			MUX_LOG(2, "gsm0710_base_buffer_get_frame",
				"Dropping frame: Chnl_Num=%d,Corrupt! Length field indicated=%d. Max=%d allowed",
				buf[1] >> 2, len, MUXD_MAX_FRAME_SIZE);
			mux.frames_dropped++;
			/* skip this start flag and resynchronise */
			rx_drop(1);
			consumed += 1;
			continue;
		}
		total = hdr + len + 2;
		if (mux.rx_len < total)
			break;

		fcs = mux_fcs(buf + 1, hdr - 1);
		if (fcs != buf[hdr + len]) {
			MUX_LOG(2, "gsm0710_base_buffer_get_frame",
				"Dropping frame: FCS doesn't match");
			rx_drop(1);
			consumed += 1;
			mux.frames_dropped++;
			continue;
		}
		if (buf[hdr + len + 1] != 0xf9) {
			MUX_LOG(2, "gsm0710_base_buffer_get_frame",
				"Dropping frame: End flag not present. Instead: %d",
				buf[hdr + len + 1]);
			rx_drop(1);
			consumed += 1;
			mux.frames_dropped++;
			continue;
		}

		mux.frames_in++;
		if (frame_received(buf[1] >> 2, buf[2], buf + hdr, len) < 0) {
			/* leave the frame where it is; retry when the pty drains */
			mux.rx_blocked = 1;
			break;
		}
		rx_drop(total);
		consumed += total;
		done = 1;

		if (mux.state == MUX_STATE_CLOSING)
			break;
	}
	if (!done && consumed == 0 && mux.rx_len == (int)sizeof(mux.rx)) {
		MUX_LOG(2, "thread_serial_device_read",
			"Internal re-assembly buffer is full, waiting for flush to appl!");
		mux.rx_len = 0;
	}
}

/*
 * Is a channel's pty behind? Then the frame pump is stopped and the modem is
 * not read: the stock binary blocks in write() there, and its frame pump stops
 * with it. Nothing may be dropped on the way to the application.
 */
static int pty_backpressure(void)
{
	int i;

	for (i = 1; i < GSM0710_MAX_CHANNELS; i++) {
		if (muxd_channels[i].fd >= 0 && muxd_channels[i].pending_len > 0)
			return 1;
	}
	return 0;
}

static int read_modem(void)
{
	int n;

	if (mux.rx_blocked || pty_backpressure())
		return 0;
	if (mux.rx_len >= (int)sizeof(mux.rx))
		return 0;
	n = read(mux.fd, mux.rx + mux.rx_len, sizeof(mux.rx) - mux.rx_len);
	if (n < 0) {
		if (errno == EINTR || errno == EAGAIN)
			return 0;
		MUX_LOG(2, "thread_serial_device_read",
			"Device read function returned error");
		return -1;
	}
	if (n == 0) {
		MUX_LOG(3, "thread_serial_device_read", "Device polling thread terminated");
		return -1;
	}
	mux.rx_len += n;
	mux.last_activity = (long)time(NULL);
	MUX_LOG(6, "thread_serial_device_read", "Read %d bytes from serial device", n);
	extract_frames(0);
	return 0;
}

static void pseudo_device_read(struct muxd_channel *ch)
{
	unsigned char buf[MUXD_DEFAULT_FRAME_SIZE];
	int n;

	MUX_LOG(7, "pseudo_device_read", "Enter, LackofAtciChannel=%d", 0);
	n = read(ch->fd, buf, sizeof(buf));
	if (n < 0) {
		if (errno == EAGAIN || errno == EINTR)
			return;
		if (errno == EIO) {
			MUX_LOG(5, "pseudo_device_read",
				"Appl. dropped connection, device %s shutting down. Set to be reopened",
				ch->ptsname ? ch->ptsname : "(none)");
			logical_channel_close(ch);
			setup_pty_interface(ch);
			ch->open = 0;
			return;
		}
		MUX_LOG(2, "pseudo_device_read", "Unknown interrupt signal caught");
		return;
	}
	if (n == 0)
		return;
	MUX_LOG(6, "pseudo_device_read",
		"Data from channel %d, wanted_read=%d, actual_read=%d bytes with read_action_count=%d",
		ch->number, (int)sizeof(buf), n, 1);
	write_frame(ch->number, buf, n, MUX_UIH);
}

static void flush_pending(struct muxd_channel *ch)
{
	if (ch->pending_len > 0)
		pty_flush_pending(ch);
}

static int all_channels_open(void)
{
	int i;
	int created = 0;

	for (i = 1; i < GSM0710_MAX_CHANNELS; i++) {
		if (muxd_channels[i].name == NULL)
			continue;
		if (muxd_channels[i].fd < 0)
			continue;
		created++;
		if (!muxd_channels[i].open)
			return 0;
	}
	return created > 0;
}

static int wait_for_setup(void)
{
	time_t start = time(NULL);

	for (;;) {
		fd_set rfds;
		struct timeval tv;
		int ret;

		if (all_channels_open()) {
			MUX_LOG(5, "extract_frames",
				"Finish MUX Channel Setup Procedure");
			return 0;
		}
		if (time(NULL) - start >= SETUP_TIMEOUT) {
			MUX_LOG(2, "watchdog",
				"Fail to wait for all UA Rsp for DISC");
			return -1;
		}
		FD_ZERO(&rfds);
		FD_SET(mux.fd, &rfds);
		tv.tv_sec = 1;
		tv.tv_usec = 0;
		ret = select(mux.fd + 1, &rfds, NULL, NULL, &tv);
		if (ret > 0 && FD_ISSET(mux.fd, &rfds)) {
			if (read_modem() < 0)
				return -1;
		} else if (ret < 0 && errno != EINTR) {
			return -1;
		}
		if (muxd_exit_signal)
			return -1;
	}
}

static int bring_up_mux(void)
{
	int i;
	int counter = 0;

	MUX_LOG(2, "watchdog", "Watchdog started");
	if (mux.fd < 0 && open_serial_device() < 0) {
		MUX_LOG(2, "watchdog",
			"Could not open serial device and start muxer");
		return -1;
	}
	if (start_muxer() < 0) {
		MUX_LOG(2, "watchdog",
			"Could not open serial device and start muxer");
		return -1;
	}
	MUX_LOG(2, "watchdog", "Init control channel");
	write_frame(0, NULL, 0, MUX_SABM | MUX_PF);

	for (i = 0; i < GSM0710_MAX_CHANNELS; i++) {
		struct muxd_channel *ch;

		if (muxd_channel_order[i] < 0)
			break;
		ch = &muxd_channels[muxd_channel_order[i]];
		if (counter >= muxd_ports)
			break;
		counter++;
		MUX_LOG(3, "watchdog", "Allocating logical channel %d/%d ", counter,
			muxd_ports);
		if (setup_pty_interface(ch) < 0) {
			MUX_LOG(2, "logical_channel_establish",
				"ASSERT : ERROR_CODE=%d", 17);
			continue;
		}
		logical_channel_establish(ch);
	}

	if (wait_for_setup() < 0)
		return -1;
	MUX_LOG(2, "watchdog",
		"Main Thread is notified Channel Setup Procedure Complete");
	setup_complete = 1;
	channel_setup_done = 1;
	switch_rild();
	return 0;
}

int muxd_run(void)
{
	if (!channel_setup_done) {
		if (bring_up_mux() < 0) {
			MUX_LOG(2, "watchdog",
				"Could not open all devices and start muxer");
			return -1;
		}
	}

	while (!muxd_exit_signal && !muxd_stop_muxd &&
	       mux.state != MUX_STATE_CLOSING) {
		fd_set rfds;
		fd_set wfds;
		int maxfd = mux.fd;
		int i;
		int ret;

		FD_ZERO(&rfds);
		FD_ZERO(&wfds);
		/* while a channel's pty is behind, the modem is not read */
		if (mux.fd >= 0 && !mux.rx_blocked && !pty_backpressure())
			FD_SET(mux.fd, &rfds);
		for (i = 0; i < GSM0710_MAX_CHANNELS; i++) {
			struct muxd_channel *ch = &muxd_channels[i];

			if (ch->fd < 0)
				continue;
			if (ch->fd > maxfd)
				maxfd = ch->fd;
			if (setup_complete && !ch->peer_fc_off)
				FD_SET(ch->fd, &rfds);
			if (ch->pending_len > 0)
				FD_SET(ch->fd, &wfds);
		}

		ret = select(maxfd + 1, &rfds, &wfds, NULL, NULL);
		if (ret < 0) {
			if (errno == EINTR)
				continue;
			MUX_LOG(2, "poll_thread", "select failure!");
			return -1;
		}
		if (mux.fd >= 0 && FD_ISSET(mux.fd, &rfds)) {
			if (read_modem() < 0)
				break;
		}
		for (i = 0; i < GSM0710_MAX_CHANNELS; i++) {
			struct muxd_channel *ch = &muxd_channels[i];

			if (ch->fd < 0)
				continue;
			if (FD_ISSET(ch->fd, &wfds)) {
				flush_pending(ch);
				if (ch->pending_len == 0 && ch->flow_stopped) {
					/* the channel caught up: let the modem send again */
					ch->flow_stopped = 0;
					send_msc_flow(ch->number, 0);
				}
				if (ch->pending_len == 0 && mux.rx_blocked) {
					mux.rx_blocked = 0;
					extract_frames(0);
				}
			}
			if (FD_ISSET(ch->fd, &rfds))
				pseudo_device_read(ch);
		}
	}

	if (mux.state == MUX_STATE_CLOSING)
		MUX_LOG(3, "watchdog", "Switched Mux state from CLOSING to %d",
			mux.state);
	return 0;
}
