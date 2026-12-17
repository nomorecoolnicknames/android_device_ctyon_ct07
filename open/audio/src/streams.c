/*
 * Output and input streams for the CT07 audio HAL.
 *
 * The PCM parameters are the ones the stock HAL opens with, read out of its own
 * log with the recorder shim (see tests/, and SPEC.md for the transcript):
 *
 *   speaker, 44100 Hz, stereo, S16 client format
 *     -> pcm_open(card 0, device 8 = I2S0DL1), out, ch=2, rate=44100,
 *        period 1024 x 2, format S32_LE
 *     -> AUD_CLK_BUF_Switch=On, headphone_output + ext_speaker_output on,
 *        Lineout/Headset PGA = -2Db, Audio IRQ1 CNT = 1024
 *
 * The blob always hands 32-bit samples to the kernel and converts S16 input
 * itself (initBitConverter() in its log: "audio_format: 0x1 => 0x4"), which is
 * why a 1764-byte S16 write reaches the driver as 3528 bytes.
 */
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "hal.h"

#define PERIOD_FRAMES_DEFAULT 1024
#define PERIOD_COUNT 2

static unsigned bytes_per_frame(const struct pcm_config *cfg)
{
    unsigned sample = cfg->format == PCM_FORMAT_S32_LE ? 4 : 2;
    return sample * cfg->channels;
}

/*
 * S16 client samples -> the 32-bit slot the kernel wants.
 *
 * Measured, not derived: feeding the blob a known stereo pattern (0x1234 /
 * 0x5678 / 0x9abc / 0xdef0, repeating) and reading back the exact bytes of
 * every pcm_write shows
 *
 *   headset  frame (0x1234, 0x5678) -> (0x00123400, 0x00567800)
 *   speaker  frame (0x1234, 0x5678) -> (0x00345600, 0x00345600)
 *
 * i.e. a 16-bit sample is placed in bits 8..23 of the 32-bit word (a 24-bit
 * sample, sign-extended), and the speaker device additionally gets the mono
 * average of the two channels in both slots.  Writing <<16 instead would be 48
 * dB louder for the same client data; see NOTES.md.
 */
static void s16_to_dev(const int16_t *src, int32_t *dst, size_t frames, unsigned channels,
                       bool mono)
{
    size_t f;

    for (f = 0; f < frames; f++) {
        if (mono) {
            int32_t v;
            if (channels == 1)
                v = src[f];
            else
                /* Halved one channel at a time, then added: the blob's downmix
                 * truncates each side, so an odd sample pair comes out one
                 * lower than the average would (measured: (0x0101, 0x0101) →
                 * 0x0100, where /2 of the sum gives 0x0101). */
                v = ((int32_t)src[f * channels] >> 1) + ((int32_t)src[f * channels + 1] >> 1);
            dst[f * channels] = v << 8;
            if (channels > 1)
                dst[f * channels + 1] = v << 8;
            for (unsigned c = 2; c < channels; c++)
                dst[f * channels + c] = v << 8;
        } else {
            for (unsigned c = 0; c < channels; c++)
                dst[f * channels + c] = (int32_t)src[f * channels + c] << 8;
        }
    }
}

/* ------------------------------------------------------------- playback */

static uint32_t out_get_sample_rate(const struct audio_stream *s)
{
    return ((const ct07_stream_out *)s)->cfg.rate;
}

static int out_set_sample_rate(struct audio_stream *s, uint32_t rate)
{
    /* Measured: the blob accepts the call (0) but keeps its original rate
     * (get_sample_rate still reports 44100 after set_sample_rate(48000)). */
    (void)s;
    (void)rate;
    return 0;
}

static size_t out_get_buffer_size(const struct audio_stream *s)
{
    /* The blob reports 8192 bytes for a 1024-frame period at 44100 Hz stereo,
     * i.e. one period of 32-bit frames, not the whole ring. */
    const ct07_stream_out *o = (const ct07_stream_out *)s;
    return o->period_frames * bytes_per_frame(&o->cfg);
}

static audio_channel_mask_t out_get_channels(const struct audio_stream *s)
{
    const ct07_stream_out *o = (const ct07_stream_out *)s;
    return o->cfg.channels == 1 ? AUDIO_CHANNEL_OUT_MONO : AUDIO_CHANNEL_OUT_STEREO;
}

static audio_format_t out_get_format(const struct audio_stream *s)
{
    (void)s;
    /* The client always writes 16-bit; the conversion to 32-bit happens here. */
    return AUDIO_FORMAT_PCM_16_BIT;
}

static int out_set_format(struct audio_stream *s, audio_format_t format)
{
    /* Measured: 0 for 16-, 8- and 24-bit, and get_format() still says 16-bit. */
    (void)s;
    (void)format;
    return 0;
}

static int out_standby(struct audio_stream *s);
static int out_open_pcm(ct07_stream_out *o, struct pcm_config *cfg);
static void set_hd_audio(ct07_hal *h, bool on);

static int out_dump(const struct audio_stream *s, int fd)
{
    (void)s;
    (void)fd;
    return 0;
}

/*
 * The route of an open stream is changed the way AudioFlinger changes it:
 * set_parameters("routing=<device>").  audio_stream::set_device and
 * ::get_device are left NULL, as they are in the stock HAL - the wrapper it is
 * built from (hardware/libhardware_legacy/audio/audio_hw_hal.cpp:516-525 in the
 * tree) never fills them, and AudioFlinger never calls them
 * (Threads.cpp:4266 routes with the key below, through
 * StreamHalLocal::setParameters).  Calling a NULL member is what made round 2's
 * harness crash the blob on a headset plug.
 */
#define PARAM_ROUTING "routing="

static int routing_from_params(const char *kv, audio_devices_t *device)
{
    const char *p;

    if (!kv)
        return -1;
    p = strstr(kv, PARAM_ROUTING);
    if (!p)
        return -1;
    *device = (audio_devices_t)strtoul(p + sizeof(PARAM_ROUTING) - 1, NULL, 10);
    return 0;
}

static void out_path_off_locked(ct07_stream_out *o);
static int out_path_on_locked(ct07_stream_out *o, bool hp_probe);

static int out_set_parameters(struct audio_stream *s, const char *kv)
{
    ct07_stream_out *o = (ct07_stream_out *)s;
    ct07_hal *h = o->hal;
    audio_devices_t device;

    if (routing_from_params(kv, &device))
        return 0;
    if (device == o->device)
        return 0;
    if (!device)
        return 0;               /* AudioFlinger releasing the patch */

    pthread_mutex_lock(&o->lock);
    pthread_mutex_lock(&h->lock);
    /*
     * The blob's AudioALSAStreamManager::routingOutputDevice(), measured on a
     * speaker->headset change: the new device's gains first, then the old path
     * down and its PCM closed, then - for a headset - the impedance probe, the
     * new PCM, the new path up, the gains again and the period write.  It
     * reports the same 0 as it does for a running stream, and the stream keeps
     * its identity: this is a reroute, not a close and a new stream.
     */
    volume_apply_master(h, device, h->master_volume);
    out_path_off_locked(o);
    o->device = device;
    if (out_path_on_locked(o, true)) {
        pthread_mutex_unlock(&h->lock);
        pthread_mutex_unlock(&o->lock);
        return -ENODEV;
    }
    h->out_device = device;
    pthread_mutex_unlock(&h->lock);
    pthread_mutex_unlock(&o->lock);
    ALOGI("setParameters routing=%#x", device);
    return 0;
}

static char *parameters_reply(const char *keys)
{
    size_t n;
    char *r;
    if (!keys)
        return strdup("");
    if (strchr(keys, '='))
        return strdup(keys);
    n = strlen(keys);
    r = malloc(n + 2);
    if (!r)
        return NULL;
    memcpy(r, keys, n);
    r[n] = '=';
    r[n + 1] = 0;
    return r;
}

static char *out_get_parameters(const struct audio_stream *s, const char *keys)
{
    (void)s;
    return parameters_reply(keys);
}

static int out_add_audio_effect(const struct audio_stream *s, effect_handle_t e)
{
    (void)s;
    (void)e;
    return 0;
}

static int out_remove_audio_effect(const struct audio_stream *s, effect_handle_t e)
{
    (void)s;
    (void)e;
    return 0;
}

static uint32_t out_get_latency(const struct audio_stream_out *s)
{
    const ct07_stream_out *o = (const ct07_stream_out *)s;
    return o->latency_ms;
}

static int out_set_volume(struct audio_stream_out *s, float left, float right)
{
    ct07_stream_out *o = (ct07_stream_out *)s;
    o->volume_l = left;
    o->volume_r = right;
    return 0;
}

static ssize_t out_write(struct audio_stream_out *s, const void *buffer, size_t bytes)
{
    ct07_stream_out *o = (ct07_stream_out *)s;
    struct pcm *pcm;
    int32_t stackbuf[1024];
    int32_t *conv = stackbuf;
    unsigned fb;
    size_t frames;

    pthread_mutex_lock(&o->lock);
    /*
     * During a call the modem owns the voice PCM: a stream that keeps playing
     * writes into nothing.  The blob returns the full length without a single
     * pcm_write to Voice_MD1 (**[measured]**: no PCM write line at all in the
     * call and voice_* scenarios, while the same stream outside a call writes
     * every buffer).  Accept the data and drop it, so the framework does not
     * retry into a stream that will never consume it.
     */
    if (o->hal->mode == AUDIO_MODE_IN_CALL) {
        pthread_mutex_unlock(&o->lock);
        return (ssize_t)bytes;
    }
    pcm = o->pcm;
    if (!pcm) {
        /* A previous write found the stream dead, or the client writes before
         * opening: reopen instead of failing the rest of the track.
         *
         * Reopening means the whole path, not just the PCM: a standby turns the
         * amplifier and the clock buffer off, so a write that only opened the
         * PCM again would deliver samples into a muted path. The blob does the
         * same on the first write after a standby (**[blob log]**, scenario
         * standby_write: AUD_CLK_BUF on, the amplifiers on, the gains again). */
        pthread_mutex_lock(&o->hal->lock);
        if (out_path_on_locked(o, false))
            pcm = NULL;
        else
            pcm = o->pcm;
        pthread_mutex_unlock(&o->hal->lock);
        if (!pcm) {
            pthread_mutex_unlock(&o->lock);
            return -ENODEV;
        }
        o->running = true;
    }
    frames = bytes / (2 * o->cfg.channels);
    if (frames * 4 * o->cfg.channels > sizeof(stackbuf)) {
        conv = malloc(frames * 4 * o->cfg.channels);
        if (!conv) {
            pthread_mutex_unlock(&o->lock);
            return -ENOMEM;
        }
    }
    s16_to_dev(buffer, conv, frames, o->cfg.channels,
               o->device == AUDIO_DEVICE_OUT_SPEAKER);
    fb = frames * 4 * o->cfg.channels;
    {
        int rc = pcm_write(pcm, conv, fb);
        if (rc) {
            ALOGE("pcm_write failed: %s (%d)", pcm_get_error(pcm), rc);
            if (conv != stackbuf)
                free(conv);
            /*
             * An underrun (EPIPE) leaves the stream stopped inside the kernel:
             * it has to be prepared again before the next write, which is what
             * tinyalsa's own pcm_write does for a blocking stream, and what the
             * framework expects to be able to retry into.  A dead descriptor
             * (EBADFD) or a closed device is the end of this PCM: drop it so
             * the next write reopens the path instead of writing into a dead
             * stream for the rest of the call.
             */
            if (rc == -EPIPE) {
                pcm_prepare(pcm);
            } else if (rc == -EBADFD || rc == -ENODEV) {
                /* Tear the path down with the dead PCM so the reference
                 * count matches what the next write will bring back up. */
                pthread_mutex_lock(&o->hal->lock);
                out_path_off_locked(o);
                pthread_mutex_unlock(&o->hal->lock);
            }
            pthread_mutex_unlock(&o->lock);
            return rc == -ENODEV ? -ENODEV : -EIO;
        }
    }
    if (conv != stackbuf)
        free(conv);
    pthread_mutex_unlock(&o->lock);
    return (ssize_t)bytes;
}

static int out_get_render_position(const struct audio_stream_out *s, uint32_t *frames)
{
    (void)s;
    /* Measured on the blob: -ENOSYS, and frames is cleared. */
    if (frames)
        *frames = 0;
    return -ENOSYS;
}

static int out_get_next_write_timestamp(const struct audio_stream_out *s, int64_t *ts)
{
    (void)s;
    (void)ts;           /* measured: the blob leaves the caller's value alone */
    return -ENOSYS;
}

static int out_get_presentation_position(const struct audio_stream_out *s, uint64_t *frames,
                                         struct timespec *ts)
{
    (void)s;
    (void)ts;
    /* Measured on the blob: -ENOSYS, frames cleared, timestamp untouched. */
    if (frames)
        *frames = 0;
    return -ENOSYS;
}

static int out_pause(struct audio_stream_out *s)
{
    (void)s;
    return -ENOSYS;     /* measured on the blob */
}

static int out_resume(struct audio_stream_out *s)
{
    (void)s;
    return -ENOSYS;     /* measured on the blob */
}

static int out_drain(struct audio_stream_out *s, audio_drain_type_t type)
{
    (void)s;
    (void)type;
    return 0;           /* measured on the blob */
}

static int out_flush(struct audio_stream_out *s)
{
    (void)s;
    return -ENOSYS;     /* measured on the blob */
}

static int out_start(const struct audio_stream_out *s)
{
    const ct07_stream_out *o = (const ct07_stream_out *)s;
    if (o->pcm)
        pcm_start(o->pcm);
    return 0;
}

static int out_stop(const struct audio_stream_out *s)
{
    const ct07_stream_out *o = (const ct07_stream_out *)s;
    if (o->pcm)
        pcm_stop(o->pcm);
    return 0;
}

static int out_set_callback(struct audio_stream_out *s, stream_callback_t cb, void *cookie)
{
    (void)s;
    (void)cb;
    (void)cookie;
    return -ENOSYS;
}

/*
 * Which PCM device a use case needs.  The speaker/headset/earpiece path is
 * measured (the blob's own log says device 8); in a call the blob opens the
 * voice link instead - card 0 device 2 (Voice_MD1) in both directions, 16 kHz,
 * 2 channels, S16 (measured in the call scenario: "pcm open card=0 device=2
 * dir=in/out rate=16000 ch=2 fmt=0 period=1024 count=2").  The BT and FM
 * entries come from the kernel's link table and the blob's handler classes
 * (Voice_MD1_BT = 10, FM = 21) and are NOT verified at runtime here.
 */
static int out_pcm_device(ct07_hal *h, audio_devices_t device)
{
    if (h->mode == AUDIO_MODE_IN_CALL)
        return PCM_VOICE_MD1;
    switch (device) {
    case AUDIO_DEVICE_OUT_BLUETOOTH_SCO:
    case AUDIO_DEVICE_OUT_BLUETOOTH_SCO_HEADSET:
    case AUDIO_DEVICE_OUT_BLUETOOTH_SCO_CARKIT:
        return PCM_VOICE_MD1_BT;
    case AUDIO_DEVICE_OUT_FM:
        return PCM_FM_I2S;
    default:
        return PCM_I2S0_DL1;
    }
}

static int in_pcm_device(audio_devices_t device)
{
    switch (device) {
    case AUDIO_DEVICE_IN_BLUETOOTH_SCO_HEADSET:
        return PCM_VOIP_BT_IN;
    case AUDIO_DEVICE_IN_FM_TUNER:
        return PCM_FM_I2S;
    case AUDIO_DEVICE_IN_VOICE_CALL:
        return PCM_VOICE_MD1;
    default:
        return PCM_UL1;
    }
}

/*
 * Ask the kernel what the link supports before opening it, the way the blob
 * does (its trace shows two pcm_params_get() calls on the PCM device it is
 * about to open, one for the rate range and one for the channel count).  A
 * configuration outside the range is refused with -EINVAL instead of failing
 * later in pcm_open with whatever errno the kernel picks.
 */
static int pcm_check_rate(unsigned card, unsigned device, unsigned flags, unsigned rate)
{
    struct pcm_params *p = pcm_params_get(card, device, flags);
    unsigned min, max;

    if (!p)
        return 0;               /* nothing to compare against: try the open */
    min = pcm_params_get_min(p, PCM_PARAM_RATE);
    max = pcm_params_get_max(p, PCM_PARAM_RATE);
    pcm_params_free(p);
    if (rate && (rate < min || rate > max)) {
        ALOGE("rate %u outside %u..%u on card %u device %u", rate, min, max, card, device);
        return -EINVAL;
    }
    return 0;
}

static int pcm_check_channels(unsigned card, unsigned device, unsigned flags, unsigned ch)
{
    struct pcm_params *p = pcm_params_get(card, device, flags);
    unsigned min, max;

    if (!p)
        return 0;
    min = pcm_params_get_min(p, PCM_PARAM_CHANNELS);
    max = pcm_params_get_max(p, PCM_PARAM_CHANNELS);
    pcm_params_free(p);
    if (ch && (ch < min || ch > max)) {
        ALOGE("channels %u outside %u..%u on card %u device %u", ch, min, max, card, device);
        return -EINVAL;
    }
    return 0;
}

static int pcm_check(unsigned card, unsigned device, unsigned flags, unsigned rate, unsigned ch)
{
    if (pcm_check_rate(card, device, flags, rate))
        return -EINVAL;
    return pcm_check_channels(card, device, flags, ch);
}

/* Open the PCM device for the given output device and start it. */
static int out_open_pcm(ct07_stream_out *o, struct pcm_config *cfg)
{
    unsigned flags = PCM_OUT;
    int dev = out_pcm_device(o->hal, o->device);
    struct pcm *pcm;

    /* Ask for the period the blob asks for every time: pcm_open() writes the
     * value the kernel clamps it to back into cfg, and the next open would
     * otherwise ask for that instead of what the blob asks. */
    cfg->period_size = o->period_req;
    if (pcm_check(PCM_CARD, dev, flags, cfg->rate, cfg->channels))
        return -EINVAL;
    pcm = pcm_open(PCM_CARD, dev, flags, cfg);
    if (!pcm || !pcm_is_ready(pcm)) {
        ALOGE("pcm_open(card %d, device %d) failed: %s", PCM_CARD, dev,
              pcm ? pcm_get_error(pcm) : "no memory");
        if (pcm)
            pcm_close(pcm);
        return -ENODEV;
    }
    o->pcm = pcm;
    pcm_start(pcm);
    return 0;
}

/*
 * Low-jitter ("HD audio") mode.  The blob calls SetLowJitterMode(1) before it
 * opens the PCM and SetLowJitterMode(0) after it closes it; inside, it logs
 * "bypass low jitter mode = 1" at 44100 Hz and writes nothing, and at 48000 Hz
 * it writes Audio_I2S0dl1_hd_Switch = On/Off around the PCM (**[blob log]**,
 * scenario play_headset; play_speaker at 44100 Hz has neither write).
 */
static void set_hd_audio(ct07_hal *h, bool on)
{
    set_enum_named(h->mixer, "Audio_I2S0dl1_hd_Switch", on ? "On" : "Off");
}

static bool hd_audio_wanted(const struct pcm_config *cfg)
{
    return cfg->rate == 48000;
}

int ct07_open_output_stream(ct07_hal *h, audio_io_handle_t handle, audio_devices_t devices,
                            audio_output_flags_t flags, struct audio_config *config,
                            struct audio_stream_out **out)
{
    ct07_stream_out *o;
    unsigned channels = audio_channel_count_from_out_mask(config->channel_mask);

    if (!channels)
        channels = 2;
    if (config->format == AUDIO_FORMAT_PCM_8_BIT ||
        config->format == AUDIO_FORMAT_PCM_24_BIT_PACKED)
        return -EINVAL;

    o = calloc(1, sizeof(*o));
    if (!o)
        return -ENOMEM;
    pthread_mutex_init(&o->lock, NULL);
    o->hal = h;
    o->handle = handle;
    o->device = devices;
    o->cfg.channels = channels;
    o->cfg.rate = config->sample_rate ? config->sample_rate : 44100;
    /* The blob hands tinyalsa 0x0FFFFFFF as the period size, which the kernel
     * clamps to what the link supports; tinyalsa writes the result back into
     * the config (external/tinyalsa/pcm.c:921 and :954) and the blob programs
     * that into "Audio IRQ1 CNT".  Measured: "period_size = 268435455" in
     * every playback open in its log, and 8192 bytes / 1024 frames as the
     * answer.  Same value here, so the traces compare. */
    o->cfg.period_size = 0x0FFFFFFF;
    o->period_req = o->cfg.period_size;
    o->cfg.period_count = PERIOD_COUNT;
    o->cfg.format = PCM_FORMAT_S32_LE;
    if (h->mode == AUDIO_MODE_IN_CALL) {
        /* The voice link takes the samples the way the modem does: 16-bit,
         * 16 kHz, two channels, and the codec path is selected by
         * Speech_MD_USAGE (mt_soc_pcm_voice_md1.c:143). */
        o->cfg.rate = 16000;
        o->cfg.channels = 2;
        o->cfg.format = PCM_FORMAT_S16_LE;
        /* The voice link is asked for 1024 frames outright (measured:
         * "period=1024 count=2" on both directions in a call). */
        o->cfg.period_size = 1024;
        o->period_req = 1024;
    }

    o->stream.common.get_sample_rate = out_get_sample_rate;
    o->stream.common.set_sample_rate = out_set_sample_rate;
    o->stream.common.get_buffer_size = out_get_buffer_size;
    o->stream.common.get_channels = out_get_channels;
    o->stream.common.get_format = out_get_format;
    o->stream.common.set_format = out_set_format;
    o->stream.common.standby = out_standby;
    o->stream.common.dump = out_dump;
    o->stream.common.set_parameters = out_set_parameters;
    o->stream.common.get_parameters = out_get_parameters;
    o->stream.common.add_audio_effect = out_add_audio_effect;
    o->stream.common.remove_audio_effect = out_remove_audio_effect;
    o->stream.get_latency = out_get_latency;
    o->stream.set_volume = out_set_volume;
    o->stream.write = out_write;
    o->stream.get_render_position = out_get_render_position;
    o->stream.get_next_write_timestamp = out_get_next_write_timestamp;
    o->stream.set_callback = out_set_callback;
    o->stream.pause = out_pause;
    o->stream.resume = out_resume;
    o->stream.drain = out_drain;
    o->stream.flush = out_flush;
    o->stream.get_presentation_position = out_get_presentation_position;
    o->stream.start = out_start;
    o->stream.stop = out_stop;

    pthread_mutex_lock(&h->lock);
    if (out_path_on_locked(o, false)) {
        pthread_mutex_unlock(&h->lock);
        pthread_mutex_destroy(&o->lock);
        free(o);
        return -ENODEV;
    }
    /* pcm_open() has written the negotiated period back into o->cfg; the blob
     * uses that value for get_buffer_size() and for "Audio IRQ1 CNT". */
    /* The blob divides the *byte* count get_buffer_size() returns by the frame
     * rate, so it reports 185 for 8192 bytes at 44100 Hz where one period is
     * 23 ms. AudioFlinger sizes its tracks from this, so the same arithmetic is
     * used here: matching the blob matters more than the label on the number. */
    o->latency_ms = (uint32_t)((out_get_buffer_size(&o->stream.common) * 1000) / o->cfg.rate);
    h->out_device = devices;
    o->next = h->outs;
    h->outs = o;
    pthread_mutex_unlock(&h->lock);

    *out = &o->stream;
    ALOGI("openOutputStream devices=%#x rate=%u ch=%u", devices, o->cfg.rate, channels);
    return 0;
}

/*
 * The headphone impedance probe.  On a route change *to* a headset the blob
 * opens the impedance PCM, runs it and closes it before it opens the playback
 * PCM (measured: "OpenHpImpeDancePcm(), mHpImpedanceConfig: channels = 2, rate
 * = 44100, period_size = 536870911, period_count = 2, format = 0", one
 * pcm_params_get, then open/start/stop/close of card 0 device 20 = the kernel's
 * HP_IMPEDANCE link, AudDrv_Def.h).  A stream that simply opens on the headset
 * does not do it, so it belongs to the route change, not to the path.
 */
static void hp_impedance_probe(ct07_hal *h)
{
    struct pcm_config cfg;
    struct pcm *pcm;
    struct pcm_params *params;

    memset(&cfg, 0, sizeof cfg);
    cfg.channels = 2;
    cfg.rate = 44100;
    cfg.period_size = 0x1FFFFFFF;
    cfg.period_count = 2;
    cfg.format = PCM_FORMAT_S16_LE;
    params = pcm_params_get(PCM_CARD, PCM_HP_IMPEDANCE, PCM_OUT);
    if (params)
        pcm_params_free(params);
    pcm = pcm_open(PCM_CARD, PCM_HP_IMPEDANCE, PCM_OUT, &cfg);
    if (!pcm || !pcm_is_ready(pcm)) {
        ALOGW("headset impedance pcm did not open: %s", pcm ? pcm_get_error(pcm) : "no memory");
        if (pcm)
            pcm_close(pcm);
        return;
    }
    pcm_start(pcm);
    (void)h;
    pcm_stop(pcm);
    pcm_close(pcm);
}

/* The path down, in the order the blob does it: the device's turnoff sequence,
 * then the PCM, then the clock buffer (measured on standby and on a route
 * change: "stopOutputDevice()", "closePcmDriver()", "SetLowJitterMode(0)"). */
static void out_path_off_locked(ct07_stream_out *o)
{
    ct07_hal *h = o->hal;

    if (o->pcm_borrowed) {
        /* The voice link belongs to the call, not to this stream. */
        o->pcm = NULL;
        o->pcm_borrowed = false;
        o->running = false;
        return;
    }
    routes_output_off(h, o->device);
    if (o->pcm) {
        pcm_stop(o->pcm);
        pcm_close(o->pcm);
        o->pcm = NULL;
    }
    if (h->mode == AUDIO_MODE_IN_CALL)
        set_enum_named(h->mixer, "Speech_MD_USAGE", "Off");
    if (o->hd_audio) {
        set_hd_audio(h, false);
        o->hd_audio = false;
    }
    routes_aud_clk_buf(h->mixer, false);
    o->running = false;
}

/* The path up: clock buffer, [impedance], PCM, the device's turnon sequence,
 * the gains, the period.  Returns non-zero if the PCM did not open. */
static int out_path_on_locked(ct07_stream_out *o, bool hp_probe)
{
    ct07_hal *h = o->hal;
    bool headset = o->device == AUDIO_DEVICE_OUT_WIRED_HEADSET ||
                   o->device == AUDIO_DEVICE_OUT_WIRED_HEADPHONE;

    if (h->mode == AUDIO_MODE_IN_CALL) {
        /*
         * In a call the stream is a client of the voice link: it opens no PCM
         * of its own and writes no path control.  Measured: the blob's call
         * trace has no PCM open and no mixer write when a stream opens inside
         * the call, and its AudioALSAStreamOut hands the samples to the
         * controller's pcmC0D2p.
         */
        if (!h->call_out)
            return -ENODEV;
        o->pcm = h->call_out;
        o->pcm_borrowed = true;
        o->period_frames = 1024;
        o->buffer_frames = 2048;
        o->running = true;
        if (h->speech && !o->call_signalled) {
            speech_call_output_opened(h->speech);
            o->call_signalled = true;
        }
        return 0;
    }
    o->pcm_borrowed = false;
    routes_aud_clk_buf(h->mixer, true);
    o->hd_audio = hd_audio_wanted(&o->cfg);
    if (o->hd_audio)
        set_hd_audio(h, true);
    if (hp_probe && headset)
        hp_impedance_probe(h);
    if (out_open_pcm(o, &o->cfg)) {
        o->hd_audio = false;
        routes_aud_clk_buf(h->mixer, false);
        return -ENODEV;
    }
    o->period_frames = o->cfg.period_size;
    o->buffer_frames = o->cfg.period_size * o->cfg.period_count;
    routes_output_on(h, o->device);
    if (h->mode == AUDIO_MODE_IN_CALL)
        set_enum_named(h->mixer, "Speech_MD_USAGE", "On");
    if (h->speech)
        speech_set_route(h->speech, o->device);
    volume_apply_master(h, o->device, h->master_volume);
    routes_irq_period(h->mixer, o->period_frames);
    o->running = true;
    return 0;
}

static int out_standby(struct audio_stream *s)
{
    ct07_stream_out *o = (ct07_stream_out *)s;

    pthread_mutex_lock(&o->lock);
    if (o->pcm) {
        pthread_mutex_lock(&o->hal->lock);
        out_path_off_locked(o);
        pthread_mutex_unlock(&o->hal->lock);
    }
    o->running = false;
    pthread_mutex_unlock(&o->lock);
    return 0;
}

void ct07_close_output_stream(ct07_hal *h, struct audio_stream_out *s)
{
    ct07_stream_out *o = (ct07_stream_out *)s;
    out_standby(&s->common);
    pthread_mutex_lock(&h->lock);
    for (ct07_stream_out **pp = &h->outs; *pp; pp = &(*pp)->next) {
        if (*pp == o) {
            *pp = o->next;
            break;
        }
    }
    pthread_mutex_unlock(&h->lock);
    pthread_mutex_destroy(&o->lock);
    free(o);
}

/* -------------------------------------------------------------- capture */

static uint32_t in_get_sample_rate(const struct audio_stream *s)
{
    return ((const ct07_stream_in *)s)->cfg.rate;
}

static int in_set_sample_rate(struct audio_stream *s, uint32_t rate)
{
    /* Measured: the blob answers 0 and keeps its rate. */
    (void)s;
    (void)rate;
    return 0;
}

static size_t in_get_buffer_size(const struct audio_stream *s)
{
    /* Reported in the client's 16-bit frames: the blob answers 320 for a
     * 160-frame period at 8000 Hz mono, i.e. 2 bytes per frame, while it
     * reports 32-bit frames on the output side.  Measured, not derived. */
    const ct07_stream_in *i = (const ct07_stream_in *)s;
    return i->cfg.period_size * 2 * i->cfg.channels;
}

static audio_channel_mask_t in_get_channels(const struct audio_stream *s)
{
    const ct07_stream_in *i = (const ct07_stream_in *)s;
    return i->cfg.channels == 1 ? AUDIO_CHANNEL_IN_MONO : AUDIO_CHANNEL_IN_STEREO;
}

static audio_format_t in_get_format(const struct audio_stream *s)
{
    (void)s;
    return AUDIO_FORMAT_PCM_16_BIT;
}

static int in_set_format(struct audio_stream *s, audio_format_t format)
{
    /* Measured: the blob answers 0 and keeps PCM_16_BIT. */
    (void)s;
    (void)format;
    return 0;
}

static int in_standby(struct audio_stream *s);

static int in_dump(const struct audio_stream *s, int fd)
{
    (void)s;
    (void)fd;
    return 0;
}

static void in_path_off_locked(ct07_stream_in *i);
static int in_path_on_locked(ct07_stream_in *i);

/* A capture route change, the way AudioFlinger sends it (see out_set_parameters:
 * set_device is NULL in the stock HAL for input streams too).  Measured
 * structure, as for playback: the path down, its PCM closed, then the new
 * path up and a new PCM. */
static int in_set_parameters(struct audio_stream *s, const char *kv)
{
    ct07_stream_in *i = (ct07_stream_in *)s;
    ct07_hal *h = i->hal;
    audio_devices_t device;

    if (routing_from_params(kv, &device))
        return 0;
    if (device == i->device || !device)
        return 0;
    pthread_mutex_lock(&i->lock);
    pthread_mutex_lock(&h->lock);
    in_path_off_locked(i);
    i->device = device;
    if (in_path_on_locked(i)) {
        pthread_mutex_unlock(&h->lock);
        pthread_mutex_unlock(&i->lock);
        return -ENODEV;
    }
    h->in_device = device;
    pthread_mutex_unlock(&h->lock);
    pthread_mutex_unlock(&i->lock);
    ALOGI("capture setParameters routing=%#x", device);
    return 0;
}

static char *in_get_parameters(const struct audio_stream *s, const char *keys)
{
    (void)s;
    return parameters_reply(keys);
}

static int in_add_audio_effect(const struct audio_stream *s, effect_handle_t e)
{
    (void)s;
    (void)e;
    return 0;
}

static int in_remove_audio_effect(const struct audio_stream *s, effect_handle_t e)
{
    (void)s;
    (void)e;
    return 0;
}

static int in_set_gain(struct audio_stream_in *s, float gain)
{
    (void)s;
    (void)gain;
    /* The blob's AudioALSAStreamIn::set_gain() is a stub that answers -ENOSYS
     * (measured: -38 for every value on every source in scenario mic_gain);
     * the capture gain it does apply comes from its NVRAM record, not from
     * this call. */
    return -ENOSYS;
}

static ssize_t in_read(struct audio_stream_in *s, void *buffer, size_t bytes)
{
    ct07_stream_in *i = (ct07_stream_in *)s;
    int32_t stackbuf[1024];
    int32_t *conv = stackbuf;
    size_t frames = bytes / (2 * i->cfg.channels);
    ssize_t ret;

    pthread_mutex_lock(&i->lock);
    if (!i->pcm) {
        /* A previous read found the PCM dead; reopen the path rather than
         * returning -ENODEV for the rest of the recording. */
        pthread_mutex_lock(&i->hal->lock);
        if (in_path_on_locked(i)) {
            pthread_mutex_unlock(&i->hal->lock);
            pthread_mutex_unlock(&i->lock);
            return -ENODEV;
        }
        pthread_mutex_unlock(&i->hal->lock);
    }
    if (i->pcm_borrowed) {
        /* In a call the speech path owns the uplink: the blob's read answers 0
         * bytes for every call (measured: "READ bytes=320 -> 0" twice in
         * scenario call), and the samples reach the modem through the call
         * controller, not through this stream. */
        pthread_mutex_unlock(&i->lock);
        return 0;
    }
    if (frames * 4 * i->cfg.channels > sizeof(stackbuf)) {
        conv = malloc(frames * 4 * i->cfg.channels);
        if (!conv) {
            pthread_mutex_unlock(&i->lock);
            return -ENOMEM;
        }
    }
    ret = pcm_read(i->pcm, conv, frames * 4 * i->cfg.channels);
    if (ret) {
        ALOGE("pcm_read failed: %s (%d)", pcm_get_error(i->pcm), ret);
        if (ret == -EPIPE)
            pcm_prepare(i->pcm);
        else if (ret == -EBADFD || ret == -ENODEV) {
            pthread_mutex_lock(&i->hal->lock);
            in_path_off_locked(i);
            pthread_mutex_unlock(&i->hal->lock);
        }
        if (conv != stackbuf)
            free(conv);
        pthread_mutex_unlock(&i->lock);
        return -EIO;
    }
    for (size_t n = 0; n < frames * i->cfg.channels; n++)
        ((int16_t *)buffer)[n] = (int16_t)(conv[n] >> 16);
    if (conv != stackbuf)
        free(conv);
    pthread_mutex_unlock(&i->lock);
    return (ssize_t)bytes;
}

static uint32_t in_get_input_frames_lost(struct audio_stream_in *s)
{
    (void)s;
    return 0;
}

static int in_get_capture_position(const struct audio_stream_in *s, int64_t *frames,
                                   int64_t *time)
{
    (void)s;
    *frames = 0;
    *time = 0;
    /* The stock HAL leaves this member unset and the device tree sets
     * ro.audio.legacy_hal_no_capture_position=1 to match. */
    return -ENOSYS;
}

static int in_start(const struct audio_stream_in *s)
{
    const ct07_stream_in *i = (const ct07_stream_in *)s;
    if (i->pcm)
        pcm_start(i->pcm);
    return 0;
}

static int in_stop(const struct audio_stream_in *s)
{
    const ct07_stream_in *i = (const ct07_stream_in *)s;
    if (i->pcm)
        pcm_stop(i->pcm);
    return 0;
}

int ct07_open_input_stream(ct07_hal *h, audio_io_handle_t handle, audio_devices_t devices,
                           struct audio_config *config, audio_stream_in_t **in,
                           audio_input_flags_t flags, audio_source_t source)
{
    ct07_stream_in *i;
    struct pcm *pcm;
    unsigned channels = audio_channel_count_from_in_mask(config->channel_mask);

    (void)flags;
    if (!channels)
        channels = 1;

    i = calloc(1, sizeof(*i));
    if (!i)
        return -ENOMEM;
    pthread_mutex_init(&i->lock, NULL);
    i->hal = h;
    i->handle = handle;
    i->device = devices;
    i->source = source;
    i->cfg.channels = channels;
    i->cfg.rate = config->sample_rate ? config->sample_rate : 48000;
    /* The blob captures at a fixed 48 kHz stereo with 960-frame periods and
     * four of them (its log: "pcm open card=0 device=1 dir=in rate=48000 ch=2
     * fmt=1 period=960 count=4"), then resamples to the client rate itself.
     * We ask the kernel for the rate the client wants instead - the link
     * accepts 8000..192000 Hz and 1..2 channels - and keep the same 20 ms
     * period and period count. */
    i->cfg.period_size = i->cfg.rate / 50;
    if (!i->cfg.period_size)
        i->cfg.period_size = 160;
    i->cfg.period_count = 4;
    i->cfg.format = PCM_FORMAT_S32_LE;

    i->stream.common.get_sample_rate = in_get_sample_rate;
    i->stream.common.set_sample_rate = in_set_sample_rate;
    i->stream.common.get_buffer_size = in_get_buffer_size;
    i->stream.common.get_channels = in_get_channels;
    i->stream.common.get_format = in_get_format;
    i->stream.common.set_format = in_set_format;
    i->stream.common.standby = in_standby;
    i->stream.common.dump = in_dump;
    i->stream.common.set_parameters = in_set_parameters;
    i->stream.common.get_parameters = in_get_parameters;
    i->stream.common.add_audio_effect = in_add_audio_effect;
    i->stream.common.remove_audio_effect = in_remove_audio_effect;
    i->stream.set_gain = in_set_gain;
    i->stream.read = in_read;
    i->stream.get_input_frames_lost = in_get_input_frames_lost;
    i->stream.get_capture_position = in_get_capture_position;
    i->stream.start = in_start;
    i->stream.stop = in_stop;

    pthread_mutex_lock(&h->lock);
    if (h->mode != AUDIO_MODE_IN_CALL &&
        pcm_check(PCM_CARD, in_pcm_device(devices), PCM_IN, i->cfg.rate, i->cfg.channels)) {
        pthread_mutex_unlock(&h->lock);
        pthread_mutex_destroy(&i->lock);
        free(i);
        return -EINVAL;
    }
    if (in_path_on_locked(i)) {
        pthread_mutex_unlock(&h->lock);
        pthread_mutex_destroy(&i->lock);
        free(i);
        return -ENODEV;
    }
    h->in_device = devices;
    i->next = h->ins;
    h->ins = i;
    pthread_mutex_unlock(&h->lock);

    *in = &i->stream;
    ALOGI("openInputStream devices=%#x rate=%u ch=%u source=%d", devices, i->cfg.rate, channels,
          source);
    return 0;
}

static int in_standby(struct audio_stream *s)
{
    ct07_stream_in *i = (ct07_stream_in *)s;

    pthread_mutex_lock(&i->lock);
    if (i->pcm) {
        pthread_mutex_lock(&i->hal->lock);
        in_path_off_locked(i);
        pthread_mutex_unlock(&i->hal->lock);
    }
    i->running = false;
    pthread_mutex_unlock(&i->lock);
    return 0;
}

static void in_path_off_locked(ct07_stream_in *i)
{
    if (i->pcm_borrowed) {
        i->pcm = NULL;
        i->pcm_borrowed = false;
        i->running = false;
        return;
    }
    routes_input_off(i->hal, i->device, i->source);
    if (i->pcm) {
        pcm_stop(i->pcm);
        pcm_close(i->pcm);
        i->pcm = NULL;
    }
    i->running = false;
}

static int in_path_on_locked(ct07_stream_in *i)
{
    ct07_hal *h = i->hal;
    struct pcm *pcm;

    if (h->mode == AUDIO_MODE_IN_CALL) {
        /*
         * A capture stream inside a call reads the modem's uplink through the
         * voice link, and the only control it writes is the ADC gain the blob's
         * SetCaptureGain() applies ("Audio_PGA1..4_Setting = 18Db").  Its
         * read() returns whatever the speech path has, which is nothing:
         * measured, the blob answers 0 bytes to every read in a call.
         */
        if (!h->call_in)
            return -ENODEV;
        volume_apply_capture(h);
        i->pcm = h->call_in;
        i->pcm_borrowed = true;
        i->running = true;
        if (h->speech && !i->call_signalled) {
            speech_record_on(h->speech);
            i->call_signalled = true;
        }
        return 0;
    }
    i->pcm_borrowed = false;
    routes_input_on(h, i->device, i->source);
    pcm = pcm_open(PCM_CARD, in_pcm_device(i->device), PCM_IN, &i->cfg);
    if (!pcm || !pcm_is_ready(pcm)) {
        ALOGE("pcm_open(capture, device %d) failed: %s", in_pcm_device(i->device),
              pcm ? pcm_get_error(pcm) : "no memory");
        if (pcm)
            pcm_close(pcm);
        routes_input_off(h, i->device, i->source);
        return -ENODEV;
    }
    i->pcm = pcm;
    pcm_start(pcm);
    i->running = true;
    return 0;
}

void ct07_close_input_stream(ct07_hal *h, struct audio_stream_in *s)
{
    ct07_stream_in *i = (ct07_stream_in *)s;
    in_standby(&s->common);
    pthread_mutex_lock(&h->lock);
    for (ct07_stream_in **pp = &h->ins; *pp; pp = &(*pp)->next) {
        if (*pp == i) {
            *pp = i->next;
            break;
        }
    }
    pthread_mutex_unlock(&h->lock);
    pthread_mutex_destroy(&i->lock);
    free(i);
}

audio_devices_t ct07_suspend_outputs_for_call(ct07_hal *h)
{
    audio_devices_t dev = AUDIO_DEVICE_NONE;
    for (ct07_stream_out *o = h->outs; o; o = o->next) {
        if (!o->pcm || o->pcm_borrowed)
            continue;
        dev |= o->device;
        out_path_off_locked(o);
    }
    return dev;
}

/*
 * Device-level patch routing (AudioFlinger API 3.0): apply the same path
 * change the stream's set_parameters("routing=") would do, to the stream
 * whose I/O handle the patch names.
 */
int ct07_patch_route_output(ct07_hal *h, audio_io_handle_t handle, audio_devices_t device)
{
    ct07_stream_out *o = NULL;
    int rc = 0;

    if (!device)
        return 0;
    pthread_mutex_lock(&h->lock);
    for (ct07_stream_out *p = h->outs; p; p = p->next)
        if (p->handle == handle) {
            o = p;
            break;
        }
    pthread_mutex_unlock(&h->lock);
    if (!o)
        return 0;

    pthread_mutex_lock(&o->lock);
    pthread_mutex_lock(&h->lock);
    if (o->device == device) {
        pthread_mutex_unlock(&h->lock);
        pthread_mutex_unlock(&o->lock);
        return 0;
    }
    volume_apply_master(h, device, h->master_volume);
    out_path_off_locked(o);
    o->device = device;
    if (out_path_on_locked(o, true)) {
        rc = -ENODEV;
    } else {
        h->out_device = device;
        ALOGI("createAudioPatch routing=%#x", device);
    }
    pthread_mutex_unlock(&h->lock);
    pthread_mutex_unlock(&o->lock);
    return rc;
}

int ct07_patch_route_input(ct07_hal *h, audio_io_handle_t handle, audio_devices_t device,
                           audio_source_t source)
{
    ct07_stream_in *i = NULL;
    int rc = 0;

    if (!device)
        return 0;
    pthread_mutex_lock(&h->lock);
    for (ct07_stream_in *p = h->ins; p; p = p->next)
        if (p->handle == handle) {
            i = p;
            break;
        }
    pthread_mutex_unlock(&h->lock);
    if (!i)
        return 0;

    pthread_mutex_lock(&i->lock);
    pthread_mutex_lock(&h->lock);
    if (i->device == device && i->source == source) {
        pthread_mutex_unlock(&h->lock);
        pthread_mutex_unlock(&i->lock);
        return 0;
    }
    in_path_off_locked(i);
    i->device = device;
    i->source = source;
    if (in_path_on_locked(i))
        rc = -ENODEV;
    else
        h->in_device = device;
    pthread_mutex_unlock(&h->lock);
    pthread_mutex_unlock(&i->lock);
    return rc;
}
