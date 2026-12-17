/*
 * CT07 audio HAL: the audio_hw_device.
 *
 * The member set and the values it reports are the ones the stock blob reports,
 * measured by opening it through this header in the differential harness
 * (tests/halcheck.c, scenario "device"):
 *
 *   common.version            0x0300  (AUDIO_DEVICE_API_VERSION_3_0)
 *   get_supported_devices     0xca103cff
 *   init_check                0
 *   dump                      NULL
 *   set_master_mute           NULL      (A11 needs its Device.cpp patched for
 *                                        this; device-ct07 carries that patch)
 *   get_master_mute           implemented
 *   get_capture_position      unset     (ro.audio.legacy_hal_no_capture_position
 *                                        is already set in the device tree)
 */
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>

#include "hal.h"

#define XML_PATH "/system/etc/audio_device.xml"

/* The device mask the blob reports.  Bits as decoded in SPEC.md. */
#define CT07_SUPPORTED_DEVICES 0xca103cffu

int ct07_open_output_stream(ct07_hal *h, audio_io_handle_t handle, audio_devices_t devices,
                            audio_output_flags_t flags, struct audio_config *config,
                            struct audio_stream_out **out);
void ct07_close_output_stream(ct07_hal *h, struct audio_stream_out *s);
int ct07_open_input_stream(ct07_hal *h, audio_io_handle_t handle, audio_devices_t devices,
                           struct audio_config *config, audio_stream_in_t **in,
                           audio_input_flags_t flags, audio_source_t source);
void ct07_close_input_stream(ct07_hal *h, struct audio_stream_in *s);

/* ---------------------------------------------------------- device level */

static uint32_t adev_get_supported_devices(const struct audio_hw_device *dev)
{
    (void)dev;
    return CT07_SUPPORTED_DEVICES;
}

static int adev_init_check(const struct audio_hw_device *dev)
{
    const ct07_hal *h = (const ct07_hal *)dev;
    return h->mixer ? 0 : -ENODEV;
}

static int adev_set_voice_volume(struct audio_hw_device *dev, float volume)
{
    ct07_hal *h = (ct07_hal *)dev;

    if (volume < 0.0f)
        volume = 0.0f;
    if (volume > 1.0f)
        volume = 1.0f;
    pthread_mutex_lock(&h->lock);
    h->voice_volume = volume;
    ALOGD("setVoiceVolume %f", volume);
    volume_apply_voice(h, h->out_device, volume);
    if (h->speech)
        speech_set_volume(h->speech, volume);
    pthread_mutex_unlock(&h->lock);
    return 0;
}

static int adev_set_master_volume(struct audio_hw_device *dev, float volume)
{
    ct07_hal *h = (ct07_hal *)dev;

    if (volume < 0.0f)
        volume = 0.0f;
    if (volume > 1.0f)
        volume = 1.0f;
    pthread_mutex_lock(&h->lock);
    h->master_volume = volume;
    ALOGD("setMasterVolume %f", volume);
    volume_apply_master(h, h->out_device, volume);
    pthread_mutex_unlock(&h->lock);
    return 0;
}

/* The blob leaves this unimplemented and answers -ENOSYS; AudioFlinger then
 * keeps its own value, which is what it does on this device today. */
static int adev_get_master_volume(struct audio_hw_device *dev, float *volume)
{
    (void)dev;
    (void)volume;
    return -ENOSYS;
}

/*
 * The voice link.  Entering a call, the blob opens card 0 device 2 (Voice_MD1)
 * for capture and for playback before anything else, starts both, sets
 * Speech_MD_USAGE and then the call's microphone path (measured:
 * "open(), audio_mode(2), open int md", the two pcm opens, the two starts,
 * "Speech_MD_USAGE set on", then the mic sequence).  The two handles stay open
 * for the whole call and the streams hand their samples to them; leaving the
 * call stops and closes them.
 */
static int call_link_open(ct07_hal *h)
{
    struct pcm_config cfg;

    memset(&cfg, 0, sizeof cfg);
    cfg.channels = 2;
    cfg.rate = 16000;
    cfg.period_size = 1024;
    cfg.period_count = 2;
    cfg.format = PCM_FORMAT_S16_LE;
    h->call_in = pcm_open(PCM_CARD, PCM_VOICE_MD1, PCM_IN, &cfg);
    if (!h->call_in || !pcm_is_ready(h->call_in)) {
        ALOGE("voice link capture did not open: %s",
              h->call_in ? pcm_get_error(h->call_in) : "no memory");
        goto fail;
    }
    h->call_out = pcm_open(PCM_CARD, PCM_VOICE_MD1, PCM_OUT, &cfg);
    if (!h->call_out || !pcm_is_ready(h->call_out)) {
        ALOGE("voice link playback did not open: %s",
              h->call_out ? pcm_get_error(h->call_out) : "no memory");
        goto fail;
    }
    pcm_start(h->call_in);
    pcm_start(h->call_out);
    set_enum_named(h->mixer, "Speech_MD_USAGE", "On");
    routes_call_input_on(h);
    return 0;

fail:
    if (h->call_in) {
        pcm_close(h->call_in);
        h->call_in = NULL;
    }
    if (h->call_out) {
        pcm_close(h->call_out);
        h->call_out = NULL;
    }
    return -ENODEV;
}

static void call_link_close(ct07_hal *h)
{
    if (h->call_in) {
        pcm_stop(h->call_in);
        pcm_close(h->call_in);
        h->call_in = NULL;
    }
    if (h->call_out) {
        pcm_stop(h->call_out);
        pcm_close(h->call_out);
        h->call_out = NULL;
    }
    routes_call_input_off(h);
    set_enum_named(h->mixer, "Speech_MD_USAGE", "Off");
}

static int adev_set_mode(struct audio_hw_device *dev, audio_mode_t mode)
{
    ct07_hal *h = (ct07_hal *)dev;

    pthread_mutex_lock(&h->lock);
    ALOGI("setMode %d (was %d)", mode, h->mode);
    if (mode == h->mode) {
        pthread_mutex_unlock(&h->lock);
        return 0;
    }
    switch (mode) {
    case AUDIO_MODE_IN_CALL: {
        audio_devices_t call_dev;
        if (!h->speech)
            h->speech = speech_open();
        /* A music stream open when the call starts is stopped and its path
         * turned off by the blob (measured in call_over_music: PCM close,
         * amplifiers off, then Speech_MD_USAGE); the stream object stays and
         * its next write after the call reopens the PCM and the path.  The
         * blob then brings the same output device up for the call and applies
         * the current voice volume to it. */
        call_dev = ct07_suspend_outputs_for_call(h);
        call_link_open(h);
        /* The blob sends "speech on" last: sidetone, modem rate, parameters,
         * enhancement mask, speech mode, then 0x2f20 (**[blob log]**, scenario
         * voice_headset: 0x2f76, 0x2f04, 0x2f10, …, 0x2f24, 0x2f22, 0x2f20). */
        speech_set_mode(h->speech, mode);
        speech_on(h->speech);
        if (call_dev != AUDIO_DEVICE_NONE) {
            routes_output_on(h, call_dev);
            volume_apply_voice(h, call_dev, h->voice_volume);
        }
        break;
    }
    default:
        if (h->mode == AUDIO_MODE_IN_CALL) {
            audio_devices_t dev = h->outs ? h->outs->device : AUDIO_DEVICE_NONE;
            if (dev != AUDIO_DEVICE_NONE)
                routes_output_off(h, dev);
            call_link_close(h);
            speech_off(h->speech);
            speech_set_mode_state(h->speech, mode);
            /* The speech messenger is opened once at device open and stays
             * open across calls (measured: one /dev/ccci_aud open and one
             * 0x2f76 handshake for two calls, two_calls).  SpeechOff ends the
             * call; closing the port would make the next setMode() wait for
             * the modem again. */
            /* The blob re-applies the master volume for the stream's device
             * (or the dual-device path when no stream is open):
             * "setMasterVolume v = 1.000000 mode = 0". */
            volume_apply_master(h, dev, h->master_volume);
        }
        break;
    }
    h->mode = mode;
    pthread_mutex_unlock(&h->lock);
    return 0;
}

static int adev_set_mic_mute(struct audio_hw_device *dev, bool state)
{
    ct07_hal *h = (ct07_hal *)dev;

    h->mic_mute = state;
    if (h->speech)
        speech_mic_mute(h->speech, state);
    return 0;
}

static int adev_get_mic_mute(const struct audio_hw_device *dev, bool *state)
{
    const ct07_hal *h = (const ct07_hal *)dev;
    *state = h->mic_mute;
    return 0;
}

/*
 * Device parameters.  AudioFlinger's set of keys to a primary HAL is small and
 * is handled here; the MTK engineering-mode keys of the blob are not, since
 * nothing in this ROM sends them (see SPEC.md).
 */
static int adev_set_parameters(struct audio_hw_device *dev, const char *kv_pairs)
{
    ct07_hal *h = (ct07_hal *)dev;

    ALOGD("set_parameters \"%s\"", kv_pairs ? kv_pairs : "");
    if (!kv_pairs)
        return 0;
    if (!strncmp(kv_pairs, "screen_state=", 13)) {
        /* The blob turns on the audio buffer clock when the screen is off so
         * that playback continues; nothing to do for us. */
        return 0;
    }
    if (!strncmp(kv_pairs, "HACSetting=", 11))
        return 0;
    /* Everything else is a key the blob does not handle either, and it answers
     * -EINVAL for those (measured in the params scenario: screen_state and
     * HACSetting answer 0, `tty_mode=0` and every other key answer -22, so
     * tty_mode is *not* accepted).  AudioFlinger decides from the return value
     * whether it retries. */
    return -EINVAL;
}

static char *adev_get_parameters(const struct audio_hw_device *dev, const char *keys)
{
    (void)dev;
    (void)keys;
    return strdup("");
}

static size_t adev_get_input_buffer_size(const struct audio_hw_device *dev,
                                         const struct audio_config *config)
{
    (void)dev;
    (void)config;
    /* Measured on the blob for 8/16/44.1/48/96/192 kHz, mono and stereo:
     * the wrapper always answers 1024. */
    return 1024;
}

static int adev_open_output_stream(struct audio_hw_device *dev, audio_io_handle_t handle,
                                   audio_devices_t devices, audio_output_flags_t flags,
                                   struct audio_config *config,
                                   struct audio_stream_out **stream_out, const char *address)
{
    (void)address;
    return ct07_open_output_stream((ct07_hal *)dev, handle, devices, flags, config, stream_out);
}

static void adev_close_output_stream(struct audio_hw_device *dev,
                                     struct audio_stream_out *stream_out)
{
    ct07_close_output_stream((ct07_hal *)dev, stream_out);
}

static int adev_open_input_stream(struct audio_hw_device *dev, audio_io_handle_t handle,
                                  audio_devices_t devices, struct audio_config *config,
                                  struct audio_stream_in **stream_in,
                                  audio_input_flags_t flags, const char *address,
                                  audio_source_t source)
{
    (void)address;
    return ct07_open_input_stream((ct07_hal *)dev, handle, devices, config, stream_in, flags, source);
}

static void adev_close_input_stream(struct audio_hw_device *dev, struct audio_stream_in *stream_in)
{
    ct07_close_input_stream((ct07_hal *)dev, stream_in);
}

static int adev_get_microphones(const struct audio_hw_device *dev,
                                struct audio_microphone_characteristic_t *mic_array,
                                size_t *mic_count)
{
    (void)dev;
    if (mic_array == NULL && mic_count != NULL)
        *mic_count = 0;
    return 0;
}

/* The blob's dumpState() returns 0 (measured in the device scenario).  It has
 * no state worth printing beyond the framework's own dump. */
static int adev_dump(const struct audio_hw_device *dev, int fd)
{
    (void)dev;
    (void)fd;
    return 0;
}

/* ------------------------------------------------------------- patches */

static int adev_create_audio_patch(struct audio_hw_device *dev, unsigned int num_sources,
                                   const struct audio_port_config *sources,
                                   unsigned int num_sinks,
                                   const struct audio_port_config *sinks,
                                   audio_patch_handle_t *handle)
{
    ct07_hal *h = (ct07_hal *)dev;
    int is_out = 0, rc = 0;
    audio_io_handle_t sh = 0;
    audio_devices_t device = AUDIO_DEVICE_NONE;
    audio_source_t source = AUDIO_SOURCE_DEFAULT;

    if (!handle || !sources || !sinks || num_sources == 0 || num_sinks == 0)
        return -EINVAL;

    /*
     * Android 11 routes AudioFlinger streams with the device-level patch API
     * (version 3.0).  Output: mix source -> device sink.  Input: device
     * source -> mix sink.  The mix port's handle identifies the stream.
     */
    if (sources[0].type == AUDIO_PORT_TYPE_MIX &&
        sinks[0].type == AUDIO_PORT_TYPE_DEVICE) {
        is_out = 1;
        sh = sources[0].ext.mix.handle;
        for (unsigned i = 0; i < num_sinks; i++)
            device |= sinks[i].ext.device.type;
    } else if (sources[0].type == AUDIO_PORT_TYPE_DEVICE &&
               sinks[0].type == AUDIO_PORT_TYPE_MIX) {
        is_out = 0;
        sh = sinks[0].ext.mix.handle;
        device = sources[0].ext.device.type;
        source = sinks[0].ext.mix.usecase.source;
    } else {
        /* device-to-device patch (telephony etc.): no local stream to route */
        device = AUDIO_DEVICE_NONE;
    }

    pthread_mutex_lock(&h->lock);
    if (*handle == AUDIO_PATCH_HANDLE_NONE)
        *handle = h->next_patch++;
    else if (h->next_patch <= *handle)
        h->next_patch = *handle + 1;
    if (h->npatches < (int)(sizeof(h->patches) / sizeof(h->patches[0]))) {
        struct ct07_patch *p = &h->patches[h->npatches++];
        p->id = *handle;
        p->is_out = is_out;
        p->stream_handle = sh;
        p->device = device;
        p->source = source;
    }
    pthread_mutex_unlock(&h->lock);

    if (device != AUDIO_DEVICE_NONE) {
        if (is_out)
            rc = ct07_patch_route_output(h, sh, device);
        else
            rc = ct07_patch_route_input(h, sh, device, source);
    }
    ALOGI("create_audio_patch %d: %s %#x stream %d -> rc=%d", *handle,
          is_out ? "out" : "in", device, sh, rc);
    return rc;
}

static int adev_release_audio_patch(struct audio_hw_device *dev, audio_patch_handle_t handle)
{
    ct07_hal *h = (ct07_hal *)dev;
    int found = 0;

    pthread_mutex_lock(&h->lock);
    for (int i = 0; i < h->npatches; i++) {
        if (h->patches[i].id == handle) {
            h->patches[i] = h->patches[--h->npatches];
            found = 1;
            break;
        }
    }
    pthread_mutex_unlock(&h->lock);
    ALOGI("release_audio_patch %d: %s", handle, found ? "ok" : "unknown");
    return found ? 0 : -EINVAL;
}

static int adev_get_audio_port(struct audio_hw_device *dev, struct audio_port *port)
{
    (void)dev;
    (void)port;
    return -ENOSYS;             /* measured: the blob answers -38 */
}

static int adev_set_audio_port_config(struct audio_hw_device *dev,
                                      const struct audio_port_config *config)
{
    (void)dev;
    (void)config;
    return -ENOSYS;             /* measured: the blob answers -38 */
}

/* ------------------------------------------------------------- lifecycle */

static int adev_close(struct hw_device_t *device);

static int adev_open(const hw_module_t *module, const char *name, hw_device_t **device)
{
    ct07_hal *h;

    if (strcmp(name, AUDIO_HARDWARE_INTERFACE))
        return -EINVAL;

    h = calloc(1, sizeof(*h));
    if (!h)
        return -ENOMEM;
    pthread_mutex_init(&h->lock, NULL);

    h->device.common.tag = HARDWARE_DEVICE_TAG;
    h->device.common.version = AUDIO_DEVICE_API_VERSION_3_0;
    h->device.common.module = (hw_module_t *)module;
    h->device.common.close = adev_close;

    h->device.get_supported_devices = adev_get_supported_devices;
    h->device.init_check = adev_init_check;
    h->device.set_voice_volume = adev_set_voice_volume;
    h->device.set_master_volume = adev_set_master_volume;
    h->device.get_master_volume = adev_get_master_volume;
    h->device.set_mode = adev_set_mode;
    h->device.set_mic_mute = adev_set_mic_mute;
    h->device.get_mic_mute = adev_get_mic_mute;
    h->device.set_parameters = adev_set_parameters;
    h->device.get_parameters = adev_get_parameters;
    h->device.get_input_buffer_size = adev_get_input_buffer_size;
    h->device.open_output_stream = adev_open_output_stream;
    h->device.close_output_stream = adev_close_output_stream;
    h->device.open_input_stream = adev_open_input_stream;
    h->device.close_input_stream = adev_close_input_stream;
    h->device.get_microphones = adev_get_microphones;
    h->device.dump = adev_dump;            /* returns 0, as the blob */
    h->device.set_master_mute = NULL;      /* as the blob */
    h->device.get_master_mute = NULL;      /* as the blob (old layout has no slot) */
    h->device.create_audio_patch = adev_create_audio_patch;
    h->device.release_audio_patch = adev_release_audio_patch;
    h->device.get_audio_port = adev_get_audio_port;
    h->device.set_audio_port_config = adev_set_audio_port_config;

    h->mode = AUDIO_MODE_NORMAL;
    h->next_patch = 1;
    h->master_volume = 1.0f;
    h->voice_volume = 1.0f;

    h->mixer = routes_mixer_open();
    if (!h->mixer) {
        ALOGE("no mixer: audio will not work");
        /* Keep going: init_check() reports the failure to the framework. */
    }
    h->cfg = devcfg_load(XML_PATH);
    routes_reset(h);
    /* The blob creates its speech messenger when the audio hardware object is
     * built, not when a call starts: the CCCI port is opened and the handshake
     * packet is sent at start-up (measured: one 0x2f76 packet at device open in
     * every scenario). */
    h->speech = speech_open();
    /* The blob writes the VOW configuration after the speech messenger has
     * opened (measured order in the device trace). */
    routes_vow_init(h);

    *device = &h->device.common;
    ALOGI("opened (mixer %p, xml %p)", (void *)h->mixer, (void *)h->cfg);
    return 0;
}

static int adev_close(struct hw_device_t *device)
{
    ct07_hal *h = (ct07_hal *)device;

    if (h->speech)
        speech_close(h->speech);
    devcfg_free(h->cfg);
    routes_mixer_close(h->mixer);
    pthread_mutex_destroy(&h->lock);
    free(h);
    return 0;
}

static struct hw_module_methods_t hal_module_methods = {
    .open = adev_open,
};

struct audio_module HAL_MODULE_INFO_SYM = {
    .common = {
        .tag = HARDWARE_MODULE_TAG,
        /* The blob reports 0x01000001 here: module_api_version 1, hal_api_version 1. */
        .module_api_version = 1,
        .hal_api_version = 1,
        .id = "audio",
        .name = "CT07 audio HAL",
        .author = "re-audio",
        .methods = &hal_module_methods,
    },
};
