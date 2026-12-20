/*
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * audio.primary.nougat: runs a primary audio HAL built against the Android 7
 * <hardware/audio.h> on Android 13.
 *
 * Android 9 inserted get_microphones() in front of dump() in audio_hw_device,
 * so in a Nougat HAL every device field from there on holds the function of
 * the next one, and its audio_stream_out/in end where Android 13 starts the
 * MMAP and metadata fields. This module loads the Nougat HAL and hands the
 * framework its own device and stream structures: the fields both layouts
 * share call the HAL, all later ones are NULL. The device reports API 2.0, so
 * the framework routes with set_parameters("routing=...") instead of audio
 * patches.
 *
 * Input streams also
 *  - drop "key=" entries with an empty value before set_parameters(): since
 *    Android 9 a built-in mic without an address gets "bottom" or "back", sent
 *    as a bare key ("bottom=;input_source=1;routing=..."), which a Nougat HAL
 *    rejects as unconsumed, and
 *  - offer get_capture_position() only if the HAL's field points into a loaded
 *    library: a Marshmallow-era audio_stream_in ends at
 *    get_input_frames_lost(), and the next word is the HAL's own data.
 *
 * Setup: ro.hardware.audio.primary=nougat selects this module; it loads
 * audio.primary.<ro.vendor.audio.nougat_hal> from the vendor hw directory,
 * ro.board.platform if that is not set.
 */

#define LOG_TAG "audio_hw_nougat"

#include <dlfcn.h>
#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cutils/properties.h>
#include <hardware/audio.h>
#include <hardware/hardware.h>
#include <log/log.h>

#ifdef __LP64__
#define HAL_DIR "/vendor/lib64/hw"
#else
#define HAL_DIR "/vendor/lib/hw"
#endif

struct nougat_device {
    struct audio_hw_device dev;
    /* The HAL's device. Only fields up to close_input_stream() are valid. */
    struct audio_hw_device *hal;
};

struct nougat_stream {
    union {
        struct audio_stream common;
        struct audio_stream_out out;
        struct audio_stream_in in;
    };
    /*
     * The HAL's stream. Out: fields up to get_presentation_position() are
     * valid; in: up to get_input_frames_lost(), get_capture_position() if
     * has_capture_position.
     */
    union {
        struct audio_stream *hal;
        struct audio_stream_out *hal_out;
        struct audio_stream_in *hal_in;
    };
};

#define NDEV(d) (((struct nougat_device *)(d))->hal)
#define NSTREAM(s) (((struct nougat_stream *)(s))->hal)
#define NOUT(s) (((struct nougat_stream *)(s))->hal_out)
#define NIN(s) (((struct nougat_stream *)(s))->hal_in)

/* ---- audio_stream, shared by both directions ---- */

static uint32_t st_get_sample_rate(const struct audio_stream *s) {
    return NSTREAM(s)->get_sample_rate(NSTREAM(s));
}

static int st_set_sample_rate(struct audio_stream *s, uint32_t rate) {
    return NSTREAM(s)->set_sample_rate(NSTREAM(s), rate);
}

static size_t st_get_buffer_size(const struct audio_stream *s) {
    return NSTREAM(s)->get_buffer_size(NSTREAM(s));
}

static audio_channel_mask_t st_get_channels(const struct audio_stream *s) {
    return NSTREAM(s)->get_channels(NSTREAM(s));
}

static audio_format_t st_get_format(const struct audio_stream *s) {
    return NSTREAM(s)->get_format(NSTREAM(s));
}

static int st_set_format(struct audio_stream *s, audio_format_t format) {
    return NSTREAM(s)->set_format(NSTREAM(s), format);
}

static int st_standby(struct audio_stream *s) {
    return NSTREAM(s)->standby(NSTREAM(s));
}

static int st_dump(const struct audio_stream *s, int fd) {
    return NSTREAM(s)->dump(NSTREAM(s), fd);
}

static audio_devices_t st_get_device(const struct audio_stream *s) {
    return NSTREAM(s)->get_device(NSTREAM(s));
}

static int st_set_device(struct audio_stream *s, audio_devices_t device) {
    return NSTREAM(s)->set_device(NSTREAM(s), device);
}

static int st_set_parameters(struct audio_stream *s, const char *kv_pairs) {
    return NSTREAM(s)->set_parameters(NSTREAM(s), kv_pairs);
}

static char *st_get_parameters(const struct audio_stream *s, const char *keys) {
    return NSTREAM(s)->get_parameters(NSTREAM(s), keys);
}

static int st_add_audio_effect(const struct audio_stream *s, effect_handle_t effect) {
    return NSTREAM(s)->add_audio_effect(NSTREAM(s), effect);
}

static int st_remove_audio_effect(const struct audio_stream *s, effect_handle_t effect) {
    return NSTREAM(s)->remove_audio_effect(NSTREAM(s), effect);
}

#define SET_IF(dst, src, field, fn) (dst)->field = (src)->field ? (fn) : NULL

static void wrap_common(struct audio_stream *dst, const struct audio_stream *src) {
    SET_IF(dst, src, get_sample_rate, st_get_sample_rate);
    SET_IF(dst, src, set_sample_rate, st_set_sample_rate);
    SET_IF(dst, src, get_buffer_size, st_get_buffer_size);
    SET_IF(dst, src, get_channels, st_get_channels);
    SET_IF(dst, src, get_format, st_get_format);
    SET_IF(dst, src, set_format, st_set_format);
    SET_IF(dst, src, standby, st_standby);
    SET_IF(dst, src, dump, st_dump);
    SET_IF(dst, src, get_device, st_get_device);
    SET_IF(dst, src, set_device, st_set_device);
    SET_IF(dst, src, set_parameters, st_set_parameters);
    SET_IF(dst, src, get_parameters, st_get_parameters);
    SET_IF(dst, src, add_audio_effect, st_add_audio_effect);
    SET_IF(dst, src, remove_audio_effect, st_remove_audio_effect);
}

/* ---- audio_stream_out ---- */

static uint32_t out_get_latency(const struct audio_stream_out *s) {
    return NOUT(s)->get_latency(NOUT(s));
}

static int out_set_volume(struct audio_stream_out *s, float left, float right) {
    return NOUT(s)->set_volume(NOUT(s), left, right);
}

static ssize_t out_write(struct audio_stream_out *s, const void *buffer, size_t bytes) {
    return NOUT(s)->write(NOUT(s), buffer, bytes);
}

static int out_get_render_position(const struct audio_stream_out *s, uint32_t *dsp_frames) {
    return NOUT(s)->get_render_position(NOUT(s), dsp_frames);
}

static int out_get_next_write_timestamp(const struct audio_stream_out *s, int64_t *timestamp) {
    return NOUT(s)->get_next_write_timestamp(NOUT(s), timestamp);
}

static int out_set_callback(struct audio_stream_out *s, stream_callback_t callback, void *cookie) {
    return NOUT(s)->set_callback(NOUT(s), callback, cookie);
}

static int out_pause(struct audio_stream_out *s) {
    return NOUT(s)->pause(NOUT(s));
}

static int out_resume(struct audio_stream_out *s) {
    return NOUT(s)->resume(NOUT(s));
}

static int out_drain(struct audio_stream_out *s, audio_drain_type_t type) {
    return NOUT(s)->drain(NOUT(s), type);
}

static int out_flush(struct audio_stream_out *s) {
    return NOUT(s)->flush(NOUT(s));
}

static int out_get_presentation_position(const struct audio_stream_out *s, uint64_t *frames,
                                         struct timespec *timestamp) {
    return NOUT(s)->get_presentation_position(NOUT(s), frames, timestamp);
}

/* ---- audio_stream_in ---- */

/* Drops "key=" and "key" entries (no value), keeps the others in their order. */
static int in_set_parameters(struct audio_stream *s, const char *kv_pairs) {
    char *buf = strdup(kv_pairs ? kv_pairs : "");
    char *out = calloc(1, strlen(buf) + 1);
    if (buf == NULL || out == NULL) {
        free(buf);
        free(out);
        return -ENOMEM;
    }
    char *save = NULL;
    for (char *kv = strtok_r(buf, ";", &save); kv != NULL; kv = strtok_r(NULL, ";", &save)) {
        const char *eq = strchr(kv, '=');
        if (eq == NULL || eq[1] == '\0') {
            ALOGV("%s: dropping \"%s\" for the Nougat HAL", __func__, kv);
            continue;
        }
        if (out[0] != '\0') strcat(out, ";");
        strcat(out, kv);
    }
    int ret = NSTREAM(s)->set_parameters(NSTREAM(s), out);
    free(buf);
    free(out);
    return ret;
}

static int in_set_gain(struct audio_stream_in *s, float gain) {
    return NIN(s)->set_gain(NIN(s), gain);
}

static ssize_t in_read(struct audio_stream_in *s, void *buffer, size_t bytes) {
    return NIN(s)->read(NIN(s), buffer, bytes);
}

static uint32_t in_get_input_frames_lost(struct audio_stream_in *s) {
    return NIN(s)->get_input_frames_lost(NIN(s));
}

static int in_get_capture_position(const struct audio_stream_in *s, int64_t *frames,
                                   int64_t *time) {
    return NIN(s)->get_capture_position(NIN(s), frames, time);
}

static bool hal_has_capture_position(const struct audio_stream_in *hal) {
    Dl_info info;
    if (hal->get_capture_position == NULL) return false;
    if (dladdr((const void *)hal->get_capture_position, &info) != 0) return true;
    ALOGW("input stream has no get_capture_position(), the field is %p",
          (const void *)hal->get_capture_position);
    return false;
}

/* ---- audio_hw_device ---- */

static uint32_t adev_get_supported_devices(const struct audio_hw_device *dev) {
    return NDEV(dev)->get_supported_devices(NDEV(dev));
}

static int adev_init_check(const struct audio_hw_device *dev) {
    return NDEV(dev)->init_check(NDEV(dev));
}

static int adev_set_voice_volume(struct audio_hw_device *dev, float volume) {
    return NDEV(dev)->set_voice_volume(NDEV(dev), volume);
}

static int adev_set_master_volume(struct audio_hw_device *dev, float volume) {
    return NDEV(dev)->set_master_volume(NDEV(dev), volume);
}

static int adev_get_master_volume(struct audio_hw_device *dev, float *volume) {
    return NDEV(dev)->get_master_volume(NDEV(dev), volume);
}

static int adev_set_mode(struct audio_hw_device *dev, audio_mode_t mode) {
    return NDEV(dev)->set_mode(NDEV(dev), mode);
}

static int adev_set_mic_mute(struct audio_hw_device *dev, bool state) {
    return NDEV(dev)->set_mic_mute(NDEV(dev), state);
}

static int adev_get_mic_mute(const struct audio_hw_device *dev, bool *state) {
    return NDEV(dev)->get_mic_mute(NDEV(dev), state);
}

static int adev_set_parameters(struct audio_hw_device *dev, const char *kv_pairs) {
    return NDEV(dev)->set_parameters(NDEV(dev), kv_pairs);
}

static char *adev_get_parameters(const struct audio_hw_device *dev, const char *keys) {
    return NDEV(dev)->get_parameters(NDEV(dev), keys);
}

static size_t adev_get_input_buffer_size(const struct audio_hw_device *dev,
                                         const struct audio_config *config) {
    return NDEV(dev)->get_input_buffer_size(NDEV(dev), config);
}

static int adev_open_output_stream(struct audio_hw_device *dev, audio_io_handle_t handle,
                                   audio_devices_t devices, audio_output_flags_t flags,
                                   struct audio_config *config,
                                   struct audio_stream_out **stream_out, const char *address) {
    struct audio_stream_out *hal = NULL;
    *stream_out = NULL;
    int ret = NDEV(dev)->open_output_stream(NDEV(dev), handle, devices, flags, config, &hal,
                                            address);
    if (ret != 0 || hal == NULL) return ret != 0 ? ret : -EINVAL;

    struct nougat_stream *ns = calloc(1, sizeof(*ns));
    if (ns == NULL) {
        NDEV(dev)->close_output_stream(NDEV(dev), hal);
        return -ENOMEM;
    }
    ns->hal_out = hal;
    wrap_common(&ns->out.common, &hal->common);
    SET_IF(&ns->out, hal, get_latency, out_get_latency);
    SET_IF(&ns->out, hal, set_volume, out_set_volume);
    SET_IF(&ns->out, hal, write, out_write);
    SET_IF(&ns->out, hal, get_render_position, out_get_render_position);
    SET_IF(&ns->out, hal, get_next_write_timestamp, out_get_next_write_timestamp);
    SET_IF(&ns->out, hal, set_callback, out_set_callback);
    SET_IF(&ns->out, hal, pause, out_pause);
    SET_IF(&ns->out, hal, resume, out_resume);
    SET_IF(&ns->out, hal, drain, out_drain);
    SET_IF(&ns->out, hal, flush, out_flush);
    SET_IF(&ns->out, hal, get_presentation_position, out_get_presentation_position);
    *stream_out = &ns->out;
    return 0;
}

static void adev_close_output_stream(struct audio_hw_device *dev, struct audio_stream_out *s) {
    NDEV(dev)->close_output_stream(NDEV(dev), NOUT(s));
    free(s);
}

static int adev_open_input_stream(struct audio_hw_device *dev, audio_io_handle_t handle,
                                  audio_devices_t devices, struct audio_config *config,
                                  struct audio_stream_in **stream_in, audio_input_flags_t flags,
                                  const char *address, audio_source_t source) {
    struct audio_stream_in *hal = NULL;
    *stream_in = NULL;
    int ret = NDEV(dev)->open_input_stream(NDEV(dev), handle, devices, config, &hal, flags,
                                           address, source);
    if (ret != 0 || hal == NULL) return ret != 0 ? ret : -EINVAL;

    struct nougat_stream *ns = calloc(1, sizeof(*ns));
    if (ns == NULL) {
        NDEV(dev)->close_input_stream(NDEV(dev), hal);
        return -ENOMEM;
    }
    ns->hal_in = hal;
    wrap_common(&ns->in.common, &hal->common);
    SET_IF(&ns->in.common, &hal->common, set_parameters, in_set_parameters);
    SET_IF(&ns->in, hal, set_gain, in_set_gain);
    SET_IF(&ns->in, hal, read, in_read);
    SET_IF(&ns->in, hal, get_input_frames_lost, in_get_input_frames_lost);
    ns->in.get_capture_position = hal_has_capture_position(hal) ? in_get_capture_position : NULL;
    *stream_in = &ns->in;
    return 0;
}

static void adev_close_input_stream(struct audio_hw_device *dev, struct audio_stream_in *s) {
    NDEV(dev)->close_input_stream(NDEV(dev), NIN(s));
    free(s);
}

/* The HAL's dump() sits one field later than here; it is not called. */
static int adev_dump(const struct audio_hw_device *dev __unused, int fd) {
    dprintf(fd, "\nNougat audio HAL behind audio.primary.nougat, its dump() is not called\n");
    return 0;
}

static int adev_close(hw_device_t *device) {
    struct nougat_device *nd = (struct nougat_device *)device;
    int ret = nd->hal->common.close(&nd->hal->common);
    free(nd);
    return ret;
}

static int nougat_open(const hw_module_t *module, const char *name, hw_device_t **device) {
    char variant[PROPERTY_VALUE_MAX];
    char path[PATH_MAX];

    if (strcmp(name, AUDIO_HARDWARE_INTERFACE) != 0) return -EINVAL;

    if (property_get("ro.vendor.audio.nougat_hal", variant, NULL) <= 0 &&
        property_get("ro.board.platform", variant, NULL) <= 0) {
        ALOGE("neither ro.vendor.audio.nougat_hal nor ro.board.platform is set");
        return -ENOENT;
    }
    snprintf(path, sizeof(path), "%s/audio.primary.%s.so", HAL_DIR, variant);

    void *handle = dlopen(path, RTLD_NOW);
    if (handle == NULL) {
        ALOGE("cannot load %s: %s", path, dlerror());
        return -ENOENT;
    }
    struct hw_module_t *hal_module = dlsym(handle, HAL_MODULE_INFO_SYM_AS_STR);
    if (hal_module == NULL || hal_module->methods == NULL ||
        strcmp(hal_module->id, AUDIO_HARDWARE_MODULE_ID) != 0) {
        ALOGE("%s is not an audio HAL", path);
        dlclose(handle);
        return -EINVAL;
    }
    hal_module->dso = handle;

    hw_device_t *hal_device = NULL;
    int ret = hal_module->methods->open(hal_module, AUDIO_HARDWARE_INTERFACE, &hal_device);
    if (ret != 0 || hal_device == NULL) {
        ALOGE("%s: open failed: %d", path, ret);
        dlclose(handle);
        return ret != 0 ? ret : -EINVAL;
    }

    struct nougat_device *nd = calloc(1, sizeof(*nd));
    if (nd == NULL) {
        hal_device->close(hal_device);
        dlclose(handle);
        return -ENOMEM;
    }
    struct audio_hw_device *hal = (struct audio_hw_device *)hal_device;
    nd->hal = hal;
    nd->dev.common.tag = HARDWARE_DEVICE_TAG;
    nd->dev.common.version = AUDIO_DEVICE_API_VERSION_2_0;
    nd->dev.common.module = (struct hw_module_t *)module;
    nd->dev.common.close = adev_close;
    SET_IF(&nd->dev, hal, get_supported_devices, adev_get_supported_devices);
    SET_IF(&nd->dev, hal, init_check, adev_init_check);
    SET_IF(&nd->dev, hal, set_voice_volume, adev_set_voice_volume);
    SET_IF(&nd->dev, hal, set_master_volume, adev_set_master_volume);
    SET_IF(&nd->dev, hal, get_master_volume, adev_get_master_volume);
    SET_IF(&nd->dev, hal, set_mode, adev_set_mode);
    SET_IF(&nd->dev, hal, set_mic_mute, adev_set_mic_mute);
    SET_IF(&nd->dev, hal, get_mic_mute, adev_get_mic_mute);
    SET_IF(&nd->dev, hal, set_parameters, adev_set_parameters);
    SET_IF(&nd->dev, hal, get_parameters, adev_get_parameters);
    SET_IF(&nd->dev, hal, get_input_buffer_size, adev_get_input_buffer_size);
    nd->dev.open_output_stream = adev_open_output_stream;
    nd->dev.close_output_stream = adev_close_output_stream;
    nd->dev.open_input_stream = adev_open_input_stream;
    nd->dev.close_input_stream = adev_close_input_stream;
    nd->dev.dump = adev_dump;

    ALOGI("%s (API %#x) behind the Android 13 interface as API 2.0", path,
          hal->common.version);
    *device = &nd->dev.common;
    return 0;
}

static struct hw_module_methods_t nougat_module_methods = {
    .open = nougat_open,
};

struct audio_module HAL_MODULE_INFO_SYM = {
    .common = {
        .tag = HARDWARE_MODULE_TAG,
        .module_api_version = AUDIO_MODULE_API_VERSION_0_1,
        .hal_api_version = HARDWARE_HAL_API_VERSION,
        .id = AUDIO_HARDWARE_MODULE_ID,
        .name = "Nougat audio HAL wrapper",
        .author = "Meizu device trees",
        .methods = &nougat_module_methods,
    },
};
