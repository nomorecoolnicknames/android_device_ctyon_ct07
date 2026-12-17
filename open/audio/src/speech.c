/*
 * Modem side of a voice call.
 *
 * The stock HAL talks to the modem through a CCCI character port with 3456-byte
 * frames: a 16-byte `struct ccci_header` (ref318
 * drivers/misc/mediatek/eccci/mt_ccci_common.h:75) and an optional payload.
 * Every packet below was measured from the blob (tests/, "call_ccci"), not
 * translated from its disassembly:
 *
 *   enter a call   id 0x2F20 param 0                    (SpeechOn)
 *                  id 0x2F71, 1450-byte payload        (NB speech parameters)
 *                  id 0x2F24 param 0xFFBF              (enhancement mask)
 *                  id 0x2F22 param 0/1/2/3             (speech mode: earpiece,
 *                                                       headset, speaker, BT)
 *   leave a call   id 0x2F21 param 0                    (SpeechOff)
 *   voice volume   id 0x2F00 (downlink gain), 0x2F05 (enhancement downlink),
 *                  0x2F01 (uplink gain), 0x2F04 (sidetone)
 *   mic mute       id 0x2F02 param 1/0                  (uplink mute)
 *
 * Two header forms, both 16 bytes:
 *   A (no payload): data[0] = 0xffffffff, data[1] = (id << 16) | param,
 *                    data[2] = 5 (CCCI_PCM_TX), data[3] = 0
 *   B (payload):    data[0] = payload offset, data[1] = payload length,
 *                    data[2] = 5, data[3] = (id << 16) | param
 *
 * Ids 0x2F20 and above are acknowledged by the modem; the blob serialises on
 * that ack.  This HAL writes in order and does not block on acks: a missing ack
 * then costs one message, not the whole call.  The acknowledgement side is in
 * tests/halrec.c, which answers like a modem so the two packet streams can be
 * compared.
 *
 * The node is the one the blob uses: it reads /sys/kernel/ccci/version and
 * takes /dev/ccci_aud for a version of 3 or 5 (SpeechMessengerECCCI::Initial(),
 * blob 0xc8060).  That attribute exists on this phone - ccci_util is built in
 * (ccci_util_lib_sys.c:149-161 and :618, ccci_util_lib_main.c:34,
 * arch/arm64/configs/ct07_go_defconfig:202) and prints 3 - so this is the same
 * node the stock HAL opens, and the tests serve it.
 */
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

/* libcutils: the stock HAL reads its enhancement mask from a property
 * (measured: `PROP get persist.af.modem.sph_enh_mask -> default "0xffbf
 * 0xffffff9e"`), and this arguments the default the same way. */
int property_get(const char *key, char *value, const char *default_value);

#include "hal.h"

#define CCCI_MTU 3456
#define CCCI_AUD_DEV "/dev/ccci_aud"
#define CCCI_AUD_DEV_2 "/dev/ccci2_aud"

/* drivers/misc/mediatek/eccci/mt_ccci_common.h: _IOR('C', 1, unsigned int) */
#define CCCI_IOC_GET_MD_STATE 0x80044301
#define MD_STATE_READY 2

/* CCCI_PCM_TX, the channel the speech port runs on (mt_ccci_common.h:492) */
#define CCCI_CHANNEL_PCM_TX 5

/* The rate the modem's PCM interface is told: the blob sends 0x3e80 = 16000 in
 * message 0x2f10 when a call starts, which is the rate of the Voice_MD1 PCM. */
#define SPEECH_MODEM_RATE 16000

/*
 * The modem's uplink gain for the default microphone table: measured as 0x38
 * in message 0x2f01 when a capture stream opens in a call, which the blob's own
 * log explains as "ApplyMdUlGain degradeDb = 14" - 14 dB in 0.25 dB units.  The
 * 14 comes from its NVRAM microphone table (SwAgcGain = 14 for MicType 7),
 * which this HAL does not read; a phone whose table differs would need a
 * different value here.  Listed as unknown in NOTES.md.
 */
#define SPEECH_MD_UL_GAIN 0x38

/* Message ids the AP sends (speech.c header comment, all measured). */
enum ccci_msg {
    MSG_SET_DL_GAIN = 0x2f00,
    MSG_SET_UL_GAIN = 0x2f01,
    MSG_SET_UL_MUTE = 0x2f02,
    MSG_SET_DL_MUTE = 0x2f03,
    MSG_SET_SIDETONE_GAIN = 0x2f04,
    MSG_SET_MODEM_SAMPLING_RATE = 0x2f10,
    MSG_SET_ENH1_DL_GAIN = 0x2f05,
    MSG_SPEECH_ON = 0x2f20,
    MSG_SPEECH_OFF = 0x2f21,
    MSG_SET_SPEECH_MODE = 0x2f22,
    MSG_SET_SPEECH_ENHANCEMENT_MASK = 0x2f24,
    MSG_SET_RECORD_TYPE = 0x2f3c,
    MSG_BGSOUND_ON = 0x2f43,
    MSG_BGSOUND_CONFIG = 0x2f45,
    MSG_SET_NB_PARAM = 0x2f71,
    MSG_SET_WB_PARAM = 0x2f73,
    MSG_MESSENGER_INIT = 0x2f76,
    MSG_SET_HAC_PARAM = 0x2f77,
};

/*
 * The speech parameter blocks, and where they come from.
 *
 * The three messages carry the NVRAM records, behind a six-byte header, as the
 * blob builds them in SpeechDriverLAD::SendMessage() (blob 0xbdde4): the words
 * 0xa2a2, then a type (7 for the NB and WB blocks, 17 for HAC), then 16 bits of
 * length, then the record itself.  The lengths are the blob's own: it sends
 * 1444 bytes of `media/Audio_Sph`, 2416 of `media/Audio_Wb_Sph` - both are the
 * whole record - and 604 bytes of `media/Audio_HAC_Param`, whose record is 650
 * (libcustom_nvram.so's table, LID 70; measured: "SetHACSpeechParameters(),
 * data_length=604").
 *
 * The records are read through libnvram, as the blob does through
 * libaudiocustparam: NVM_GetFileDesc(LID, &size, &count, read) hands back a
 * descriptor with the record and its size, and a record that does not exist
 * yet is created from the library's compiled-in default.  If libnvram cannot
 * be loaded or read, the blocks are not sent at all - the modem then keeps
 * whatever it had, which is what the stock HAL does when it cannot read them
 * either - and that is logged.
 */
enum nvram_lid {
    LID_AUDIO_SPH = 49,         /* /data/nvram/media/Audio_Sph        1444 bytes */
    LID_AUDIO_WB_SPH = 58,      /* /data/nvram/media/Audio_Wb_Sph    2416 bytes */
    LID_AUDIO_HAC_PARAM = 70,   /* /data/nvram/media/Audio_HAC_Param  650 bytes */
};

#define NB_BLOCK_LEN 1444
#define WB_BLOCK_LEN 2416
#define HAC_BLOCK_LEN 604

typedef struct {
    int fd;
    int lid;
    bool is_read;
} nvram_fid;

typedef nvram_fid (*nvram_get_file_desc_fn)(int lid, int *rec_size, int *rec_num, bool is_read);
typedef bool (*nvram_close_file_desc_fn)(nvram_fid fid);

/* Speech mode numbers, measured per output device
 * (SpeechDriverLAD::GetSpeechModeByOutputDevice). */
enum speech_mode {
    SPEECH_MODE_EARPIECE = 0,
    SPEECH_MODE_HEADSET = 1,
    SPEECH_MODE_SPEAKER = 2,
    SPEECH_MODE_BT = 3,
};

struct speech_driver {
    int fd;
    int modem;
    audio_mode_t mode;
    audio_devices_t device;
    float last_volume;
    bool mic_mute_set;
    bool mic_mute;
    bool modem_away;    /* the port failed under us and has to be reopened */
    int acks_lost;      /* messages the modem never acknowledged */
    bool blocks_sent;   /* the parameter blocks went out for this call */
    bool sidetone_armed; /* the modem still has to be told the sidetone gain */
};

/* libnvram, resolved once: two symbols, and the library is only opened when a
 * call actually needs a record. */
static void *g_nvram;
static bool g_nvram_tried;
static nvram_get_file_desc_fn g_nvram_getfd;
static nvram_close_file_desc_fn g_nvram_closefd;

static bool nvram_open(void)
{
    if (g_nvram_tried)
        return g_nvram != NULL;
    g_nvram_tried = true;
    g_nvram = dlopen("libnvram.so", RTLD_NOW);
    if (!g_nvram) {
        ALOGE("ccci: libnvram is not available (%s); no speech parameters", dlerror());
        return false;
    }
    g_nvram_getfd = (nvram_get_file_desc_fn)dlsym(g_nvram, "NVM_GetFileDesc");
    g_nvram_closefd = (nvram_close_file_desc_fn)dlsym(g_nvram, "NVM_CloseFileDesc");
    if (!g_nvram_getfd || !g_nvram_closefd) {
        ALOGE("ccci: libnvram has no NVM_GetFileDesc/NVM_CloseFileDesc");
        dlclose(g_nvram);
        g_nvram = NULL;
        return false;
    }
    return true;
}

/* Read one record into buf, at most len bytes of it.  Returns the number of
 * bytes read, or a negative errno. */
static int nvram_read_record(int lid, unsigned char *buf, int len)
{
    nvram_fid fid;
    int rec_size = 0, rec_num = 0;
    ssize_t got;
    int rc;

    if (!nvram_open())
        return -ENODEV;
    fid = g_nvram_getfd(lid, &rec_size, &rec_num, true);
    if (fid.fd < 0) {
        ALOGE("ccci: NVM_GetFileDesc(%d) failed: fd %d", lid, fid.fd);
        return -EIO;
    }
    if (len > rec_size)
        len = rec_size;
    got = read(fid.fd, buf, (size_t)len);
    rc = got > 0 ? (int)got : -EIO;
    if (got <= 0)
        ALOGE("ccci: reading NVRAM record %d failed: %s", lid, strerror(errno));
    g_nvram_closefd(fid);
    ALOGD("ccci: NVRAM record %d read %d of %d bytes", lid, rc, rec_size);
    return rc;
}

static unsigned long long mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long long)ts.tv_sec * 1000ull + (unsigned long long)ts.tv_nsec / 1000000ull;
}

/*
 * Whether the modem acknowledges this message, taken from the stock HAL's own
 * log: for these ids it prints "need ack message" and for the others "no need
 * ack message" (0x2f00..0x2f05, 0x2f10 and the 0x2f24 mask are unacknowledged).
 * It then waits for the ack before sending the next one, which is why it
 * writes exactly one packet against a modem that never answers.
 */
static bool ccci_needs_ack(uint16_t msg)
{
    switch (msg) {
    case 0x2f20:    /* speech on */
    case 0x2f21:    /* speech off */
    case 0x2f22:    /* speech mode */
    case 0x2f3c:    /* record type */
    case 0x2f71:    /* NB speech parameters */
    case 0x2f73:    /* WB speech parameters */
    case 0x2f76:    /* messenger init */
    case 0x2f77:    /* HAC parameters */
        return true;
    }
    return false;
}

/*
 * How long to wait for one acknowledgement.  The stock HAL has no bound: with a
 * modem that never answers it stops after the first acknowledged message and
 * never leaves that wait (measured - that is what HALREC_ACK=none reproduces).
 * A HAL that hangs on a phone is worse than one that loses a message, so this
 * is a bound of our own; 100 ms is far above what the modem takes here (it
 * answers within one read) and still short enough that eight unanswered
 * messages do not visibly delay a call.
 */
#define CCCI_ACK_TIMEOUT_MS 100

/*
 * Wait for the modem's answer to one message.  The answer is the same 16-byte
 * header with the id and param in its last word (the stock HAL logs it as
 * "ReadMessage ECCCI, length_read=16, ... reserved=0x2f7105aa").  Anything else
 * that arrives is logged and dropped; the modem is gone if the port starts
 * failing, and then every later message is skipped instead of retried.
 */
static int ccci_wait_ack(struct speech_driver *s, uint16_t msg, uint16_t param)
{
    unsigned char buf[CCCI_MTU];
    unsigned long long deadline = mono_ms() + CCCI_ACK_TIMEOUT_MS;

    for (;;) {
        struct pollfd pfd;
        uint32_t d0, d3;
        int rc, left;

        if (s->fd < 0 || s->modem_away)
            return -ENODEV;
        left = (int)(deadline - mono_ms());
        if (left < 0)
            left = 0;
        pfd.fd = s->fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        rc = poll(&pfd, 1, left);
        if (rc < 0) {
            if (errno == EINTR)
                continue;
            ALOGE("ccci: poll failed: %s", strerror(errno));
            s->modem_away = true;
            return -EIO;
        }
        if (rc == 0)
            break;                          /* nothing in time */
        rc = (int)read(s->fd, buf, sizeof buf);
        if (rc < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
            continue;                 /* poll said ready but the read raced: retry */
        if (rc < 16) {
            ALOGE("ccci: read for the ack of %#x returned %d: %s", msg, rc, strerror(errno));
            s->modem_away = true;
            return -EIO;
        }
        memcpy(&d0, buf, 4);
        memcpy(&d3, buf + 12, 4);
        if (d0 == 0xffffffffu || d3 != (((uint32_t)msg << 16) | param)) {
            ALOGD("ccci: dropping a message the ack wait did not ask for");
            continue;
        }
        return 0;
    }
    s->acks_lost++;
    ALOGW("ccci: no ack for %#x param %#x (lost %d)", msg, param, s->acks_lost);
    return -ETIMEDOUT;
}

/*
 * One packet, in the form the message needs.  `extra` fills the fourth header
 * word of the form A packet; the only message that uses it is the enhancement
 * mask, whose second half travels there (measured: "ff ff ff ff bf ff 24 2f 05
 * 00 00 00 9e ff ff ff").
 */
static int ccci_send_extra(struct speech_driver *s, uint16_t msg, uint16_t param,
                           const void *payload, unsigned len, uint32_t extra)
{
    unsigned char buf[CCCI_MTU];
    uint32_t *h = (uint32_t *)buf;

    if (s->fd < 0)
        return -ENODEV;
    memset(buf, 0, sizeof(buf));
    if (payload && len) {
        h[0] = 0;                                   /* form B: offset 0 */
        h[1] = len;                                 /* payload length */
        h[2] = CCCI_CHANNEL_PCM_TX;
        h[3] = ((uint32_t)msg << 16) | param;
        if (len > CCCI_MTU - 16)
            len = CCCI_MTU - 16;
        memcpy(buf + 16, payload, len);
        len += 16;
    } else {
        h[0] = 0xffffffffu;                         /* form A */
        h[1] = ((uint32_t)msg << 16) | param;
        h[2] = CCCI_CHANNEL_PCM_TX;
        h[3] = extra;
        len = 16;
    }
    /* The order in which the HAL decides to send messages, for the test that
     * compares it with the stock HAL's queue (tests/ccci_queue.py). */
    ALOGI("ccci: queue 0x%04x param 0x%04x len %u", msg, param, len);
    if (s->modem_away)
        return -ENODEV;
    if (write(s->fd, buf, len) != (ssize_t)len) {
        ALOGE("ccci: write(msg %#x) failed: %s", msg, strerror(errno));
        if (errno == EIO || errno == ENODEV || errno == EBADF) {
            /* The port is gone: the modem has reset, or the node was closed
             * under us.  Say so once and stop writing; the call keeps its
             * audio path, the modem side is re-opened at the next call. */
            s->modem_away = true;
            ALOGW("ccci: the modem port failed, signalling is off until the next call");
        }
        return -EIO;
    }
    if (ccci_needs_ack(msg))
        return ccci_wait_ack(s, msg, param);
    return 0;
}

static int ccci_send(struct speech_driver *s, uint16_t msg, uint16_t param,
                     const void *payload, unsigned len)
{
    return ccci_send_extra(s, msg, param, payload, len, 0);
}

/* Open the port and wait until the modem is ready, as the blob does before it
 * sends anything.  Used on the first call and again after the port failed. */
static int speech_reopen(struct speech_driver *s)
{
    unsigned state = 0;
    int tries;

    if (s->fd >= 0)
        close(s->fd);
    s->fd = open(CCCI_AUD_DEV, O_RDWR);
    if (s->fd < 0) {
        ALOGE("ccci: cannot open %s: %s", CCCI_AUD_DEV, strerror(errno));
        return -ENODEV;
    }
    s->modem_away = false;
    s->acks_lost = 0;
    /* At most 3 s: this runs inside setMode(), and audioserver aborts itself
     * when a call into it takes 5 s (frameworks/av TimeCheck). */
    for (tries = 0; tries < 30; tries++) {
        state = 0;
        if (ioctl(s->fd, CCCI_IOC_GET_MD_STATE, &state) == 0 && state == MD_STATE_READY)
            break;
        usleep(100 * 1000);
    }
    if (state != MD_STATE_READY)
        ALOGW("ccci: modem state %u, call control will be best effort", state);
    ALOGI("ccci: %s open, modem state %u", CCCI_AUD_DEV, state);
    /* The handshake the blob sends once, when the messenger starts. */
    ccci_send(s, MSG_MESSENGER_INIT, 0, NULL, 0);
    return 0;
}

struct speech_driver *speech_open(void)
{
    struct speech_driver *s = calloc(1, sizeof(*s));

    if (!s)
        return NULL;
    s->fd = -1;
    s->modem = SPEECH_MODEM_1;
    if (speech_reopen(s)) {
        free(s);
        return NULL;
    }
    return s;
}

void speech_close(struct speech_driver *s)
{
    if (!s)
        return;
    if (s->fd >= 0)
        close(s->fd);
    free(s);
}

int speech_on(struct speech_driver *s)
{
    return s ? ccci_send(s, MSG_SPEECH_ON, 0, NULL, 0) : -ENODEV;
}

int speech_off(struct speech_driver *s)
{
    return s ? ccci_send(s, MSG_SPEECH_OFF, 0, NULL, 0) : -ENODEV;
}

/*
 * The speech mode is the only thing the modem learns about the route: MTK
 * numbers it by output device, and never by audio_mode (SPEC.md 7).
 */
static uint16_t speech_mode_for(audio_devices_t device)
{
    switch (device) {
    case AUDIO_DEVICE_OUT_EARPIECE: return SPEECH_MODE_EARPIECE;
    case AUDIO_DEVICE_OUT_WIRED_HEADSET:
    case AUDIO_DEVICE_OUT_WIRED_HEADPHONE: return SPEECH_MODE_HEADSET;
    case AUDIO_DEVICE_OUT_BLUETOOTH_SCO:
    case AUDIO_DEVICE_OUT_BLUETOOTH_SCO_HEADSET:
    case AUDIO_DEVICE_OUT_BLUETOOTH_SCO_CARKIT: return SPEECH_MODE_BT;
    case AUDIO_DEVICE_OUT_SPEAKER: return SPEECH_MODE_SPEAKER;
    /* No stream open yet: the blob sends the earpiece mode (measured on
     * set_mode(IN_CALL) with no output stream). */
    default: return SPEECH_MODE_EARPIECE;
    }
}

/*
 * Entering a call, the blob sends, in this order: the sidetone gain (0 dB), the
 * modem-side sampling rate (16000), the NB/WB/HAC parameter blocks, the
 * enhancement mask, the speech mode and finally "speech on" (**[blob log]**,
 * scenario call).  The parameter blocks come from NVRAM records the replacement
 * does not read, so they are not sent (see NOTES.md, finding 7); the mask is
 * not sent either, because it enables enhancements whose parameters would then
 * be missing.  What is sent here is what the replacement can supply.
 */
/*
 * The three parameter blocks, in the order the stock HAL sends them: the NB
 * block, the HAC block, then the WB block (measured: 0x2f71, 0x2f77, 0x2f73 in
 * its log, "SetNBSpeechParameters", "SetHACSpeechParameters",
 * "SetWBSpeechParameters").  A block whose record cannot be read is skipped and
 * the reason is logged; the modem then keeps its own defaults for it.
 */
static int speech_send_block(struct speech_driver *s, uint16_t msg, uint8_t type, int lid, int len)
{
    unsigned char payload[6 + WB_BLOCK_LEN];
    int got;

    if (len > WB_BLOCK_LEN)
        return -EINVAL;
    got = nvram_read_record(lid, payload + 6, len);
    if (got <= 0) {
        ALOGW("ccci: no NVRAM record %d, %#x not sent", lid, msg);
        return got < 0 ? got : -EIO;
    }
    payload[0] = 0xa2;
    payload[1] = 0xa2;
    payload[2] = type;
    payload[3] = 0;
    payload[4] = (unsigned char)(got & 0xff);
    payload[5] = (unsigned char)((got >> 8) & 0xff);
    return ccci_send(s, msg, (uint16_t)(got + 6), payload, (unsigned)(got + 6));
}

/*
 * The enhancement mask.  The stock HAL reads it from
 * persist.af.modem.sph_enh_mask, whose default in its own code is "0xffbf
 * 0xffffff9e" (measured: `PROP get persist.af.modem.sph_enh_mask -> default
 * "0xffbf 0xffffff9e"` followed by "SetSpeechEnhancementMask(), main_func =
 * 0xffbf, dynamic_func = 0xffffff9e").  The main half goes in the message's
 * parameter, the dynamic half in the fourth header word - the one field the
 * plain "no payload" form uses.
 */
static void speech_send_mask(struct speech_driver *s)
{
    char value[64];
    unsigned main_mask = 0xffbf, dynamic = 0xffffff9e;
    char *end;

    property_get("persist.af.modem.sph_enh_mask", value, "0xffbf 0xffffff9e");
    if (value[0]) {
        main_mask = (unsigned)strtoul(value, &end, 0);
        if (end && *end)
            dynamic = (unsigned)strtoul(end, NULL, 0);
    }
    ccci_send_extra(s, MSG_SET_SPEECH_ENHANCEMENT_MASK, (uint16_t)main_mask, NULL, 0, dynamic);
}

static void speech_send_params(struct speech_driver *s)
{
    int nb, wb, hac;

    if (s->blocks_sent)
        return;
    nb = speech_send_block(s, MSG_SET_NB_PARAM, 7, LID_AUDIO_SPH, NB_BLOCK_LEN);
    hac = speech_send_block(s, MSG_SET_HAC_PARAM, 17, LID_AUDIO_HAC_PARAM, HAC_BLOCK_LEN);
    wb = speech_send_block(s, MSG_SET_WB_PARAM, 7, LID_AUDIO_WB_SPH, WB_BLOCK_LEN);
    speech_send_mask(s);
    s->blocks_sent = true;
    ALOGI("ccci: speech parameters NB=%d HAC=%d WB=%d", nb, hac, wb);
}

void speech_set_mode_state(struct speech_driver *s, audio_mode_t mode)
{
    if (s)
        s->mode = mode;
}

int speech_set_mode(struct speech_driver *s, audio_mode_t mode)
{
    if (!s)
        return -ENODEV;
    s->mode = mode;
    if (mode != AUDIO_MODE_IN_CALL && mode != AUDIO_MODE_IN_COMMUNICATION)
        return 0;
    /* Every call sends its parameter blocks again; the messenger object and
     * its port survive from the previous call. */
    s->blocks_sent = false;
    /* A modem reset during the last call left the port dead; a new call gets a
     * new port rather than a silent one. */
    if (s->fd < 0 || s->modem_away)
        speech_reopen(s);
    ccci_send(s, MSG_SET_SIDETONE_GAIN, 0, NULL, 0);
    ccci_send(s, MSG_SET_MODEM_SAMPLING_RATE, SPEECH_MODEM_RATE, NULL, 0);
    /* The blob sends the sidetone gain again on the first setVoiceVolume() of
     * the call: its cached value is cleared when the call opens, so the write
     * "changes" it (measured: 0x2f04 twice per call, once at open and once at
     * the first volume step, both with gain 0). */
    s->sidetone_armed = true;
    speech_send_params(s);
    ccci_send(s, MSG_SET_SPEECH_MODE, speech_mode_for(s->device), NULL, 0);
    return 0;
}

int speech_set_route(struct speech_driver *s, audio_devices_t device)
{
    if (!s)
        return -ENODEV;
    s->device = device;
    if (s->mode != AUDIO_MODE_IN_CALL)
        return 0;
    return ccci_send(s, MSG_SET_SPEECH_MODE, speech_mode_for(device), NULL, 0);
}

/*
 * Opening a stream inside a call.  The blob's playback handler for the voice
 * link starts its background-sound player, which sends BGSoundOn (0x2f43) and
 * then BGSoundConfig with ul_gain 0 and dl_gain 0xff (measured: "BGSoundOn()",
 * "BGSoundConfig(), ul_gain = 0x0, dl_gain = 0xff", queue entries 0x2f430000
 * and 0x2f4500ff), and its capture data provider sends the modem's uplink gain
 * and then the record type ON (0x2f01, then 0x2f3c - "SetPcmRecordType(),
 * mPcmRecordType(2)").
 */
int speech_call_output_opened(struct speech_driver *s)
{
    if (!s)
        return -ENODEV;
    ccci_send(s, MSG_BGSOUND_ON, 0, NULL, 0);
    return ccci_send(s, MSG_BGSOUND_CONFIG, 0x00ff, NULL, 0);
}

int speech_record_on(struct speech_driver *s)
{
    if (!s)
        return -ENODEV;
    ccci_send(s, MSG_SET_UL_GAIN, SPEECH_MD_UL_GAIN, NULL, 0);
    return ccci_send(s, MSG_SET_RECORD_TYPE, 0, NULL, 0);
}

/*
 * The stock blob sends modem gain messages on every in-call route (0x2f00 per
 * volume step plus 0x2f05/0x2f01/0x2f04 once; measured in voice_earpiece,
 * voice_speaker and call_over_music).  The replacement deliberately keeps the
 * analog path only on the non-BT routes: the 0x2f00 offset is not established
 * (NOTES.md §7), and this branch sends the four messages the blob sent on a
 * Bluetooth route at the same volume, where their values are measured.
 */
int speech_set_volume(struct speech_driver *s, float volume)
{
    int gain;

    if (!s)
        return -ENODEV;
    if (volume < 0.0f)
        volume = 0.0f;
    if (volume > 1.0f)
        volume = 1.0f;
    if (s->sidetone_armed) {
        s->sidetone_armed = false;
        ccci_send(s, MSG_SET_SIDETONE_GAIN, 0, NULL, 0);
    }
    if (!(s->device & 0x30))            /* 0x10 and 0x20: the SCO devices */
        return 0;
    if (s->last_volume == volume)
        return 0;
    s->last_volume = volume;
    /* The uplink gain message carries 4 dB per step of the degraded value. */
    gain = 64 - (int)(64.0f * volume);
    if (gain < 0)
        gain = 0;
    ccci_send(s, MSG_SET_DL_GAIN, 0, NULL, 0);
    ccci_send(s, MSG_SET_ENH1_DL_GAIN, 0, NULL, 0);
    ccci_send(s, MSG_SET_UL_GAIN, (uint16_t)gain, NULL, 0);
    ccci_send(s, MSG_SET_SIDETONE_GAIN, 0, NULL, 0);
    return 0;
}

/* set_mic_mute: the uplink mute, one message per change. */
int speech_mic_mute(struct speech_driver *s, bool mute)
{
    if (!s)
        return -ENODEV;
    if (s->mic_mute_set && s->mic_mute == mute)
        return 0;
    s->mic_mute_set = true;
    s->mic_mute = mute;
    return ccci_send(s, MSG_SET_UL_MUTE, mute ? 1 : 0, NULL, 0);
}
