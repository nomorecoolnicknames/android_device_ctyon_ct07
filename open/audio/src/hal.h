/*
 * CT07 audio HAL -- shared definitions.
 *
 * This is a small replacement for MediaTek's audio.primary.mt6737t.so, written
 * from the observed behaviour of that blob (see SPEC.md for the evidence behind
 * every number here) and from the kernel driver it talks to
 * (ref318 sound/soc/mediatek/mt_soc_audio_v3).
 */
#ifndef CT07_HAL_H
#define CT07_HAL_H

#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>

#include <hardware/audio.h>
#include <system/audio.h>
#include <tinyalsa/asoundlib.h>

#define LOG_TAG "ct07_audio"

/* ------------------------------------------------------------- logging */
int __android_log_print(int prio, const char *tag, const char *fmt, ...);
void hal_log(int prio, const char *fmt, ...);

#define ALOGE(...) hal_log(6, __VA_ARGS__)
#define ALOGW(...) hal_log(5, __VA_ARGS__)
#define ALOGI(...) hal_log(4, __VA_ARGS__)
#define ALOGD(...) hal_log(3, __VA_ARGS__)

/* ------------------------------------------------------------- mixer */
struct mixer;
struct mixer_ctl;

struct ct07_hal {
    struct audio_hw_device device;
    pthread_mutex_t lock;

    struct mixer *mixer;

    /* audio_device.xml sequence database, loaded at open() */
    struct devcfg *cfg;

    audio_mode_t mode;
    bool mic_mute;
    float master_volume;
    float voice_volume;

    /* Per-device client counts: the blob counts clients, so two streams that
     * want the speaker must not switch it off when the first one closes. */
    struct dev_ref {
        audio_devices_t device;
        int count;
    } out_devs[8], in_devs[8];

    uint32_t out_device;   /* current output device set, as given by the client */
    uint32_t in_device;

    /* Speech: the CCCI control channel to the modem, opened on first call. */
    struct speech_driver *speech;

    /* The voice link: card 0 device 2 (Voice_MD1) in both directions, opened
     * when the mode goes to IN_CALL and closed when it leaves.  In a call the
     * streams hand their samples to these two handles instead of opening their
     * own PCM (measured: the blob opens both at set_mode and no further PCM
     * appears when a stream opens in the call). */
    struct pcm *call_out;
    struct pcm *call_in;

    /* Open streams, for the device-level audio patch API (A11 routes with
     * create_audio_patch, not with stream set_parameters). */
    struct ct07_stream_out *outs;
    struct ct07_stream_in *ins;

    struct ct07_patch {
        audio_patch_handle_t id;
        int is_out;
        audio_io_handle_t stream_handle;
        audio_devices_t device;
        audio_source_t source;
    } patches[16];
    int npatches;
    audio_patch_handle_t next_patch;
};
typedef struct ct07_hal ct07_hal;

/* ------------------------------------------------------------- routes */

/*
 * PCM device numbers on card 0.  They are the indices of the front-end links in
 * the kernel's mt_soc_dai_common[] (mt_soc_machine.c:848-1102); the kernel makes
 * one PCM device per link, in order (soc-pcm.c:2508).
 */
enum ct07_pcm_id {
    PCM_DL1 = 0,        /* MultiMedia1_PLayback   */
    PCM_UL1 = 1,        /* MultiMedia1_Capture    */
    PCM_VOICE_MD1 = 2,  /* Voice_MD1_PLayback     */
    PCM_HDMI = 3,
    PCM_ULDLLOOPBACK = 4,
    PCM_I2S0 = 5,
    PCM_MRGRX = 6,
    PCM_MRGRX_CAPTURE = 7,
    PCM_I2S0_DL1 = 8,   /* I2S0DL1_PLayback       */
    PCM_DL1_AWB = 9,
    PCM_VOICE_MD1_BT = 10,
    PCM_VOIP_BT_OUT = 11,
    PCM_VOIP_BT_IN = 12,
    PCM_TDM_DEBUG = 13,
    PCM_FM_MRGTX = 14,  /* FM_MRGTX_Playback, 44100 only */
    PCM_UL2 = 15,
    PCM_I2S0_AWB = 16,
    PCM_VOICE_MD2 = 17,
    PCM_ROUTING = 18,
    PCM_VOICE_MD2_BT = 19,
    PCM_HP_IMPEDANCE = 20,
    PCM_FM_I2S = 21,    /* FM_I2S_Playback        */
    PCM_FM_I2S_CAPTURE = 22,
    PCM_OFFLOAD = 23,   /* compress node, not PCM */
    PCM_DL2 = 24,       /* MultiMedia2_PLayback   */
    PCM_CARD = 0,
};

/* Audio device on/off, driven by the sequences in audio_device.xml. */
struct devcfg;
struct devcfg *devcfg_load(const char *path);
void devcfg_free(struct devcfg *d);
/* Run the sequence named "name" with value "turnon"/"turnoff"/"setting". */
int devcfg_apply(struct devcfg *d, struct mixer *m, const char *name, const char *value);
int devcfg_apply_init(struct devcfg *d, struct mixer *m);

void set_enum_named(struct mixer *m, const char *name, const char *val);

struct mixer *routes_mixer_open(void);
void routes_mixer_close(struct mixer *m);

/* Bring the codec to the state the blob's ResetDevice() leaves it in. */
void routes_reset(ct07_hal *h);
void routes_vow_init(ct07_hal *h);

/* Turn the analog/digital path for one output device on or off.  Returns the
 * new client count for that device. */
int routes_output_on(ct07_hal *h, audio_devices_t device);
int routes_output_off(ct07_hal *h, audio_devices_t device);
int routes_input_on(ct07_hal *h, audio_devices_t device, audio_source_t source);
/* The voice call's own input path (no ADC gains: those come with the first
 * capture stream). */
void routes_call_input_on(ct07_hal *h);
void routes_call_input_off(ct07_hal *h);
int routes_input_off(ct07_hal *h, audio_devices_t device, audio_source_t source);

/* Audio buffer clock and period, as the blob programs them. */
void routes_aud_clk_buf(struct mixer *m, bool on);
void routes_irq_period(struct mixer *m, unsigned frames);

/* Analog gain, in the units the kernel's mixer controls use. */
enum ct07_gain_ctl {
    GAIN_HEADSET_L,
    GAIN_HEADSET_R,
    GAIN_HANDSET,
    GAIN_LINEOUT_L,
    GAIN_LINEOUT_R,
    GAIN_SPEAKER,
    GAIN_MIC1,
    GAIN_MIC2,
    GAIN_MIC3,
    GAIN_MIC4,
};
int volume_set_gain(struct mixer *m, enum ct07_gain_ctl which, int index);
int volume_gain_max(enum ct07_gain_ctl which);
/* Apply the measured gain tables for the current device and volume. */
void volume_apply_master(ct07_hal *h, audio_devices_t device, float v);
void volume_apply_voice(ct07_hal *h, audio_devices_t device, float v);
void volume_apply_capture(ct07_hal *h);

/* ------------------------------------------------------------- speech */

#define SPEECH_MODEM_NONE (-1)
#define SPEECH_MODEM_1 0
#define SPEECH_MODEM_2 1

struct speech_driver;
/* Opens /dev/ccci_aud and waits for the modem to be ready, like the blob. */
struct speech_driver *speech_open(void);
void speech_close(struct speech_driver *s);
int speech_set_mode(struct speech_driver *s, audio_mode_t mode);
void speech_set_mode_state(struct speech_driver *s, audio_mode_t mode);
int speech_set_volume(struct speech_driver *s, float volume);
int speech_on(struct speech_driver *s);
int speech_off(struct speech_driver *s);
int speech_mic_mute(struct speech_driver *s, bool mute);
int speech_set_route(struct speech_driver *s, audio_devices_t device);
/* The messages a stream opening inside a call adds (0x2f43/0x2f45 for
 * playback, 0x2f01/0x2f3c for capture). */
int speech_call_output_opened(struct speech_driver *s);
int speech_record_on(struct speech_driver *s);

/* ------------------------------------------------------------- streams */

struct ct07_stream_out {
    struct audio_stream_out stream;
    ct07_hal *hal;
    audio_io_handle_t handle;
    struct ct07_stream_out *next;
    struct pcm *pcm;
    pthread_mutex_t lock;

    audio_devices_t device;
    struct pcm_config cfg;
    unsigned period_req;    /* period_size asked of the kernel, before clamping */
    unsigned period_frames;
    unsigned buffer_frames;
    unsigned latency_ms;
    float volume_l;
    float volume_r;
    bool running;
    bool hd_audio;      /* Audio_I2S0dl1_hd_Switch is on for this stream */
    bool pcm_borrowed;  /* o->pcm belongs to the call controller */
    bool call_signalled; /* the modem heard about this stream already */
};
typedef struct ct07_stream_out ct07_stream_out;

struct ct07_stream_in {
    struct audio_stream_in stream;
    ct07_hal *hal;
    audio_io_handle_t handle;
    struct ct07_stream_in *next;
    struct pcm *pcm;
    pthread_mutex_t lock;

    audio_devices_t device;
    struct pcm_config cfg;
    audio_source_t source;
    bool running;
    bool pcm_borrowed;  /* i->pcm belongs to the call controller */
    bool call_signalled; /* the modem heard about this stream already */
};
typedef struct ct07_stream_in ct07_stream_in;


/* Route an open stream through the device-level patch API. */
int ct07_patch_route_output(ct07_hal *h, audio_io_handle_t handle, audio_devices_t device);
/* Standby every ordinary output stream before the call opens the voice link.
 * Returns the output device(s) the streams were using, or AUDIO_DEVICE_NONE. */
audio_devices_t ct07_suspend_outputs_for_call(ct07_hal *h);
int ct07_patch_route_input(ct07_hal *h, audio_io_handle_t handle, audio_devices_t device,
                           audio_source_t source);

#endif
