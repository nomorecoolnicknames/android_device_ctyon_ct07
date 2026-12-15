/*
 * gsm0710muxd - GSM 07.10 multiplexer between a modem channel and rild's ptys.
 *
 * Shared declarations. The externally visible behaviour (command line, pty
 * names, properties, 27.010 byte stream) matches the stock binary; see
 * spec/gsm0710muxd.SPEC.md.
 */
#ifndef MUXD_H
#define MUXD_H

#include <stddef.h>
#include <stdint.h>
#include <termios.h>

#define GSM0710_MAX_CHANNELS 32
#define MUXD_DEFAULT_FRAME_SIZE 512
#define MUXD_MAX_FRAME_SIZE 4096
#define MUXD_RX_BUFFER_SIZE 8192
#define MUXD_PTY_PENDING_SIZE 4096

/* 27.010 control octets, without the P/F bit. */
#define MUX_SABM 0x2f
#define MUX_UA   0x63
#define MUX_DM   0x0f
#define MUX_DISC 0x43
#define MUX_UIH  0xef
#define MUX_UI   0x03
#define MUX_PF   0x10

/* Control channel command octets, with the C/R bit masked off. */
#define MUX_CMD_TEST 0x11
#define MUX_CMD_PSC  0x21
#define MUX_CMD_FCON 0x41
#define MUX_CMD_CLD  0xc1
#define MUX_CMD_MSC  0xe1

#define MUX_STATE_CLOSED   0
#define MUX_STATE_OPENING  1
#define MUX_STATE_MUXING   3
#define MUX_STATE_CLOSING  6

struct muxd_channel {
	int number;			/* 27.010 DLCI, also the index */
	int fd;				/* pty master, -1 when not created */
	const char *devicename;		/* "/dev/ptmx" */
	char *ptsname;			/* "/dev/pts/N" */
	const char *name;		/* "/dev/radio/pttycmd1" ... */
	int frame_size;			/* max information field per frame */
	int open;			/* DLC established (UA seen) */
	int peer_fc_off;		/* MSC said "no frames allowed" */
	int pending_len;		/* bytes cached after a pty EAGAIN */
	int flow_stopped;		/* the modem was told to stop this channel */
	unsigned char pending[MUXD_PTY_PENDING_SIZE];
};

struct muxd_mux {
	int fd;				/* modem channel */
	int state;
	const char *devicename;
	long last_activity;
	unsigned char rx[MUXD_RX_BUFFER_SIZE];
	int rx_len;
	int frames_in;
	int frames_dropped;
	int rx_blocked;			/* a frame is held for a pty that is behind */
};

extern struct muxd_channel muxd_channels[GSM0710_MAX_CHANNELS];
extern struct muxd_mux mux;

/* DLCI order in which the ptys are created (= the stock table order) */
extern const int muxd_channel_order[];

extern int muxd_log_level;
extern int muxd_exit_signal;
extern int muxd_advanced;
extern int muxd_frame_size;
extern int muxd_ports;
extern int muxd_ping_count;
extern int muxd_reset_timeout;
extern int muxd_pin_code;
extern int muxd_baud_index;
extern int muxd_daemonize;
extern int muxd_log_to_file;
extern int muxd_stop_muxd;

/* main.c */
void muxd_usage(const char *progname);
int prop_get(const char *key, char *value, const char *default_value);
int prop_set(const char *key, const char *value);
void muxd_log(int level, const char *func, int line, const char *fmt, ...)
	__attribute__((format(printf, 4, 5)));

#define MUX_LOG(level, func, ...) \
	do { \
		if ((level) <= muxd_log_level) \
			muxd_log((level), (func), __LINE__, __VA_ARGS__); \
	} while (0)

/* channel.c */
void channel_table_init(void);
int setup_pty_interface(struct muxd_channel *ch);
void logical_channel_close(struct muxd_channel *ch);
void logical_channel_establish(struct muxd_channel *ch);
int pty_can_accept(struct muxd_channel *ch, int len);
int pty_write(struct muxd_channel *ch, const unsigned char *data, int len);
int pty_flush_pending(struct muxd_channel *ch);

/* frame.c */
unsigned char mux_fcs(const unsigned char *data, int len);
int write_frame(int channel, const unsigned char *data, int len, unsigned char control);
int send_command(uint8_t cmd, const unsigned char *info, int len);

/* modem.c */
int open_serial_device(void);
void close_serial_device(void);
int start_muxer(void);
int poll_modem_ready(void);
int chat(const char *cmd, const char *expect);
int chat_cmux(void);
int serial_write(const unsigned char *data, int len);

/* loop.c */
int muxd_run(void);
void extract_frames(int budget);

#endif
