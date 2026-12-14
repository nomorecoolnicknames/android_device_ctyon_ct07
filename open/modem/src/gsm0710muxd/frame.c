/*
 * gsm0710muxd - 27.010 framing, as the stock binary implements it:
 *
 *   F9 | address | control | length | [information] | FCS | F9
 *
 * The length octet is always present (also for SABM/UA/DM/DISC) and the FCS
 * covers the header only (address, control, length), never the information.
 * See spec/gsm0710muxd.SPEC.md section 6.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "muxd.h"

#define FCS_INIT 0xff
#define SOF 0xf9

static unsigned char fcs_table[256];
static int fcs_table_ready;

static void fcs_table_init(void)
{
	int i;
	int bit;
	unsigned int crc;

	for (i = 0; i < 256; i++) {
		crc = (unsigned int)i;
		for (bit = 0; bit < 8; bit++)
			crc = (crc & 1) ? ((crc >> 1) ^ 0xe0) : (crc >> 1);
		fcs_table[i] = (unsigned char)crc;
	}
	fcs_table_ready = 1;
}

unsigned char mux_fcs(const unsigned char *data, int len)
{
	unsigned char fcs = FCS_INIT;
	int i;

	if (!fcs_table_ready)
		fcs_table_init();
	for (i = 0; i < len; i++)
		fcs = fcs_table[(fcs ^ data[i]) & 0xff];
	return (unsigned char)(0xff - fcs);
}

int serial_write(const unsigned char *data, int len)
{
	int written = 0;

	while (written < len) {
		int n = write(mux.fd, data + written, len - written);

		if (n < 0) {
			if (errno == EINTR)
				continue;
			return written > 0 ? written : -1;
		}
		written += n;
	}
	return written;
}

int write_frame(int channel, const unsigned char *data, int len,
		unsigned char control)
{
	unsigned char prefix[6];
	unsigned char suffix[2];
	int prefix_len;
	int hdr_len;
	int max_len;
	int written;

	if (mux.fd < 0)
		return -1;
	if (channel < 0 || channel >= GSM0710_MAX_CHANNELS)
		return -1;
	if (data == NULL)
		len = 0;

	if (muxd_stop_muxd) {
		MUX_LOG(4, "write_frame", "stop_muxd write");
		return -1;
	}

	max_len = muxd_channels[channel].frame_size;
	if (len > max_len)
		len = max_len;

	MUX_LOG(6, "write_frame", "Sending frame to channel %d", channel);

	prefix[0] = SOF;
	prefix[1] = (unsigned char)(0x03 | (channel << 2));
	prefix[2] = control;
	if (len > 0x7f) {
		prefix[3] = (unsigned char)((len << 1) & 0xfe);
		prefix[4] = (unsigned char)(len >> 7);
		prefix_len = 5;
	} else {
		prefix[3] = (unsigned char)((len << 1) | 1);
		prefix_len = 4;
	}
	hdr_len = prefix_len - 1;
	suffix[0] = mux_fcs(prefix + 1, hdr_len);
	suffix[1] = SOF;

	MUX_LOG(6, "write_frame", "Write a frame on channel %d with length %d",
		channel, len);

	written = serial_write(prefix, prefix_len);
	if (written != prefix_len) {
		MUX_LOG(2, "write_frame",
			"Couldn't write the whole prefix to the serial port for the virtual port %d. Wrote only %d bytes",
			channel, written);
		if (written < 0 && (errno == ETXTBSY || errno == ENODEV))
			MUX_LOG(2, "write_frame",
				"write to MD get ETXTBSY/ENODEV (%d), drop data (%d)",
				errno, len);
		return -1;
	}

	if (len > 0) {
		written = serial_write(data, len);
		if (written != len) {
			MUX_LOG(2, "write_frame",
				"Couldn't write all data to the serial port from the virtual port %d. Wrote only %d bytes",
				channel, written);
			return -1;
		}
	}

	written = serial_write(suffix, 2);
	if (written != 2) {
		MUX_LOG(2, "write_frame",
			"Couldn't write the whole postfix to the serial port for the virtual port %d. Wrote only %d bytes",
			channel, written);
		return -1;
	}
	return 0;
}

/*
 * Control channel command: a UIH frame on DLC 0 whose information starts with
 * the command octet (the n_gsm convention). MSC answers use control 0xff,
 * everything else 0xef.
 */
int send_command(uint8_t cmd, const unsigned char *info, int len)
{
	unsigned char buf[MUXD_MAX_FRAME_SIZE + 1];
	unsigned char control = (cmd == MUX_CMD_MSC ||
				 cmd == (MUX_CMD_MSC | 0x02)) ? 0xff : 0xef;

	if (len + 1 > (int)sizeof(buf))
		return -1;
	buf[0] = cmd;
	if (info && len > 0)
		memcpy(buf + 1, info, len);
	return write_frame(0, buf, len + 1, control);
}
