/*
 * gsm0710muxd - modem channel: open, AT handshake, mux mode request.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/select.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "muxd.h"

#define QEMUD_SOCKET "/dev/socket/qemud"
#define HANDSHAKE_TIMEOUT 10	/* seconds, the blob's select() timeval */
#define EIND_128 "+EIND: 128"

struct muxd_mux mux;

static int serial_read_into(int timeout_sec)
{
	fd_set rfds;
	struct timeval tv;
	int ret;
	int n;

	FD_ZERO(&rfds);
	FD_SET(mux.fd, &rfds);
	tv.tv_sec = timeout_sec;
	tv.tv_usec = 0;
	ret = select(mux.fd + 1, &rfds, NULL, NULL, &tv);
	if (ret <= 0 || !FD_ISSET(mux.fd, &rfds))
		return ret;
	if (mux.rx_len >= (int)sizeof(mux.rx))
		mux.rx_len = 0;
	n = read(mux.fd, mux.rx + mux.rx_len, sizeof(mux.rx) - mux.rx_len);
	if (n <= 0)
		return -1;
	mux.rx_len += n;
	mux.last_activity = (long)time(NULL);
	MUX_LOG(6, "thread_serial_device_read", "Read %d bytes from serial device", n);
	return n;
}

int open_serial_device(void)
{
	int flags;

	MUX_LOG(6, "open_serial_device", "Enter");
	channel_table_init();

	/*
	 * The stock binary can divert to the qemud socket when the device name
	 * is /dev/socket/qemud. That name can never be produced by
	 * ccci_get_node_name(), so only the device path is implemented.
	 */
	mux.fd = open(mux.devicename, O_RDWR | O_NOCTTY | O_NONBLOCK);
	if (mux.fd < 0) {
		MUX_LOG(2, "open_serial_device", "system-error: '%s' (code: %d)",
			strerror(errno), errno);
		return -1;
	}
	MUX_LOG(5, "open_serial_device", "Opened serial port,serial->fd=%d",
		mux.fd);

	flags = fcntl(mux.fd, F_GETFL);
	if (flags < 0) {
		MUX_LOG(2, "open_serial_device", "system-error: '%s' (code: %d)",
			strerror(errno), errno);
		return -1;
	}
	if (fcntl(mux.fd, F_SETFL, flags & ~O_NONBLOCK) < 0) {
		MUX_LOG(2, "open_serial_device", "system-error: '%s' (code: %d)",
			strerror(errno), errno);
		return -1;
	}
	MUX_LOG(5, "open_serial_device", "Configured serial device");

	mux.rx_len = 0;
	mux.last_activity = (long)time(NULL);
	mux.state = MUX_STATE_OPENING;
	MUX_LOG(6, "open_serial_device", "Switched Mux state to %d", mux.state);
	return 0;
}

void close_serial_device(void)
{
	if (mux.fd >= 0) {
		MUX_LOG(3, "close_devices", "close_devices SYSCHECK(close(serial.fd));;");
		close(mux.fd);
		mux.fd = -1;
	}
	MUX_LOG(5, "shutdown_devices", "GSM0710_MAX_CHANNELS=%d,serial.fd=%d",
		GSM0710_MAX_CHANNELS, mux.fd);
}

/*
 * Wait for "+EIND: 128", the modem's "I am up" unsolicited result. The blob
 * selects in 10 s slices and loops forever.
 */
int poll_modem_ready(void)
{
	for (;;) {
		MUX_LOG(6, "poll_modem_ready", "gsm0710muxd: wait for modem boot up");
		if (mux.rx_len > 0 && mux.rx[mux.rx_len - 1] == '\0')
			mux.rx_len--;
		mux.rx[mux.rx_len] = '\0';
		if (strstr((char *)mux.rx, EIND_128)) {
			MUX_LOG(5, "poll_modem_ready", "serial device buff: %s",
				(char *)mux.rx);
			MUX_LOG(5, "poll_modem_ready", "Received +EIND: 128");
			mux.rx_len = 0;
			return 0;
		}
		if (serial_read_into(HANDSHAKE_TIMEOUT) < 0 && mux.fd < 0)
			return -1;
		if (muxd_exit_signal)
			return -1;
	}
}

/*
 * Send one AT command and wait for the expected answer.
 */
int chat(const char *cmd, const char *expect)
{
	char line[128];
	int len;

	snprintf(line, sizeof(line), "%s\r", cmd);
	len = strlen(line);
	if (serial_write((const unsigned char *)line, len) != len) {
		MUX_LOG(2, "chat", "Wrote fail");
		return -1;
	}

	for (;;) {
		int n;

		if (mux.rx_len > 0) {
			mux.rx[mux.rx_len] = '\0';
			if (strstr((char *)mux.rx, expect)) {
				MUX_LOG(5, "chat", "serial device buff: %s",
					(char *)mux.rx);
				MUX_LOG(5, "chat", "Received %s", expect);
				mux.rx_len = 0;
				return 0;
			}
			if (strstr((char *)mux.rx, "ERROR")) {
				MUX_LOG(5, "chat", "Received ERROR");
				mux.rx_len = 0;
				return -1;
			}
		}
		n = serial_read_into(HANDSHAKE_TIMEOUT);
		if (n == 0) {
			MUX_LOG(4, "chat", "select timeout");
			return -1;
		}
		if (n < 0)
			return -1;
		if (muxd_exit_signal)
			return -1;
	}
}

/*
 * Ask the modem to enter mux mode. "+CMUX: READY" is the fast answer, a plain
 * "OK" the old-modem one (which needs a second before the first SABM).
 */
int chat_cmux(void)
{
	char line[64];
	int len;
	int check_mux_flag = 0;

	MUX_LOG(6, "chatCmux", "Enter");
	snprintf(line, sizeof(line), "AT+CMUX=%d,%d,%d,%d", 0, 0, 5,
		 muxd_frame_size);
	len = strlen(line);
	if (serial_write((const unsigned char *)line, len) != len) {
		MUX_LOG(2, "chatCmux", "Wrote fail");
		return -1;
	}
	line[0] = '\r';
	line[1] = '\0';
	if (serial_write((const unsigned char *)line, 1) != 1) {
		MUX_LOG(2, "chatCmux", "Wrote CR fail");
		return -1;
	}
	MUX_LOG(6, "chatCmux", "Wrote %d bytes", len + 1);

	for (;;) {
		int n;

		if (mux.rx_len > 0) {
			mux.rx[mux.rx_len] = '\0';
			if (strstr((char *)mux.rx, "+CMUX: READY")) {
				MUX_LOG(5, "chatCmux", "serial device buff: %s",
					(char *)mux.rx);
				MUX_LOG(5, "chatCmux",
					"Received CMUX: READY, it is new modem, start to init control channel");
				mux.rx_len = 0;
				mux.state = MUX_STATE_MUXING;
				return 0;
			}
			if (strstr((char *)mux.rx, "OK")) {
				MUX_LOG(5, "chatCmux", "Waiting for mux-mode");
				MUX_LOG(5, "chatCmux", "serial device buff: %s",
					(char *)mux.rx);
				MUX_LOG(5, "chatCmux",
					"Received OK, it is old modem, so sleep(1)");
				mux.rx_len = 0;
				sleep(1);
				mux.state = MUX_STATE_MUXING;
				return 0;
			}
		}
		n = serial_read_into(HANDSHAKE_TIMEOUT);
		if (n == 0) {
			MUX_LOG(4, "chatCmux", "select timeout");
			if (check_mux_flag)
				return -1;
			check_mux_flag = 1;
			continue;
		}
		if (n < 0)
			return -1;
		if (muxd_exit_signal)
			return -1;
	}
}

int start_muxer(void)
{
	char pin[32];

	MUX_LOG(6, "start_muxer", "Configuring modem");
	if (poll_modem_ready() < 0)
		return -1;
	if (chat("AT", "OK") < 0) {
		MUX_LOG(2, "start_muxer",
			"Modem does not respond to AT commands, trying close mux mode");
		return -1;
	}
	chat("ATZ", "OK");
	chat("ATE0", "OK");
	if (muxd_pin_code >= 0) {
		snprintf(pin, sizeof(pin), "AT+CPIN=%04d", muxd_pin_code);
		MUX_LOG(5, "start_muxer", "send pin %04d", muxd_pin_code);
		chat(pin, "OK");
	}
	MUX_LOG(6, "start_muxer", "Starting mux mode");
	return chat_cmux();
}
