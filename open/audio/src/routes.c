/*
 * Device routing for the CT07 audio HAL.
 *
 * Two sources of truth, both external to the code:
 *
 *  - the analog switch sequences live in /system/etc/audio_device.xml, which is
 *    the file MediaTek's HAL reads too (AudioALSADeviceConfigManager,
 *    /system/etc/audio_device.xml appears in its rodata at 0xe...; see SPEC.md);
 *
 *  - the names of the sequences to run for a given audio_devices_t are the ones
 *    the stock HAL runs: OpenSpeakerPath() applies "headphone_output" and
 *    "ext_speaker_output", OpenHeadphonePath() applies "headphone_output",
 *    OpenReceiverPath() applies "receiver_output" (blob addresses in SPEC.md).
 */
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hal.h"

/* --------------------------------------------------------------- logging */

#include <stdarg.h>
#include <stdio.h>

void hal_log(int prio, const char *fmt, ...)
{
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    __android_log_print(prio, LOG_TAG, "%s", msg);
}

/* ---------------------------------------------------------- xml database */

#define MAX_KCTL 16

struct kc {
    char ctl[64];
    char val[32];
};

struct seq {
    char name[48];
    int n;
    struct kc kc[MAX_KCTL];
};

struct devcfg {
    struct seq seq[96];
    int n;
};

static const char *find_tag_value(const char *p, const char *end, const char *attr)
{
    /* p points just after the tag name; look for attr="..." before '>' */
    char pat[32];
    snprintf(pat, sizeof(pat), "%s=\"", attr);
    while (p < end) {
        if (*p == '>')
            return NULL;
        if (end - p >= (long)strlen(pat) && !strncmp(p, pat, strlen(pat))) {
            p += strlen(pat);
            return p;
        }
        p++;
    }
    return NULL;
}

static void copy_until(char *dst, size_t dstsz, const char *src, char terminator)
{
    size_t i = 0;
    while (src[i] && src[i] != terminator && i + 1 < dstsz) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = 0;
}

struct devcfg *devcfg_load(const char *path)
{
    FILE *f = fopen(path, "r");
    struct devcfg *d;
    char *buf;
    long len;
    const char *p, *end;

    if (!f) {
        ALOGE("devcfg: cannot open %s: %s", path, strerror(errno));
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    len = ftell(f);
    fseek(f, 0, SEEK_SET);
    buf = malloc(len + 1);
    if (!buf || fread(buf, 1, len, f) != (size_t)len) {
        free(buf);
        fclose(f);
        return NULL;
    }
    buf[len] = 0;
    fclose(f);

    d = calloc(1, sizeof(*d));
    p = buf;
    end = buf + len;

    /* <path name="X" value="turnon"> <kctl name="A" value="B" /> ... </path> */
    while ((p = strstr(p, "<path ")) != NULL && d->n < (int)(sizeof(d->seq) / sizeof(d->seq[0]))) {
        const char *name, *value, *block_end;
        struct seq *s;
        size_t nlen;

        name = find_tag_value(p, end, "name");
        if (!name)
            break;
        value = find_tag_value(p + 6, end, "value");
        if (!value)
            break;
        s = &d->seq[d->n];
        copy_until(s->name, sizeof(s->name), name, '"');
        nlen = strlen(s->name);
        if (value) {
            /* key the sequence by "name:value" so turnon and turnoff coexist */
            s->name[nlen] = ':';
            copy_until(s->name + nlen + 1, sizeof(s->name) - nlen - 1, value, '"');
        }
        block_end = strstr(p, "</path>");
        if (block_end) {
            const char *q = p;
            while ((q = strstr(q, "<kctl ")) != NULL && q < block_end && s->n < MAX_KCTL) {
                const char *kn = find_tag_value(q, block_end, "name");
                const char *kv = find_tag_value(q + 6, block_end, "value");
                if (kn && kv) {
                    copy_until(s->kc[s->n].ctl, sizeof(s->kc[s->n].ctl), kn, '"');
                    copy_until(s->kc[s->n].val, sizeof(s->kc[s->n].val), kv, '"');
                    s->n++;
                }
                q += 6;
            }
        }
        d->n++;
        p += 6;
    }

    free(buf);
    ALOGI("devcfg: %d sequences from %s", d->n, path);
    return d;
}

void devcfg_free(struct devcfg *d)
{
    free(d);
}

static struct seq *devcfg_find(struct devcfg *d, const char *name, const char *value)
{
    char key[64];
    int i;
    if (!d)
        return NULL;
    snprintf(key, sizeof(key), "%s:%s", name, value);
    for (i = 0; i < d->n; i++)
        if (!strcmp(d->seq[i].name, key))
            return &d->seq[i];
    ALOGW("devcfg: no sequence \"%s\" for \"%s\"", name, value);
    return NULL;
}

int devcfg_apply(struct devcfg *d, struct mixer *m, const char *name, const char *value)
{
    struct seq *s = devcfg_find(d, name, value);
    int i, rc = 0;

    if (!s || !m)
        return -ENOENT;
    for (i = 0; i < s->n; i++) {
        struct mixer_ctl *c = mixer_get_ctl_by_name(m, s->kc[i].ctl);
        if (!c) {
            ALOGW("devcfg: control \"%s\" not in kernel", s->kc[i].ctl);
            rc = -ENODEV;
            continue;
        }
        if (mixer_ctl_get_type(c) == MIXER_CTL_TYPE_ENUM) {
            if (mixer_ctl_set_enum_by_string(c, s->kc[i].val))
                rc = -EINVAL;
        } else {
            if (mixer_ctl_set_value(c, 0, atoi(s->kc[i].val)))
                rc = -EINVAL;
        }
        ALOGD("devcfg: %s.%s %s = %s", name, value, s->kc[i].ctl, s->kc[i].val);
    }
    return rc;
}

/* ------------------------------------------------------------- mixer */

struct mixer *routes_mixer_open(void)
{
    struct mixer *m = mixer_open(PCM_CARD);
    if (!m)
        ALOGE("mixer_open(card %d) failed", PCM_CARD);
    return m;
}

void routes_mixer_close(struct mixer *m)
{
    if (m)
        mixer_close(m);
}

void set_enum_named(struct mixer *m, const char *name, const char *val)
{
    struct mixer_ctl *c;
    if (!m)
        return;
    c = mixer_get_ctl_by_name(m, name);
    if (!c) {
        ALOGW("control \"%s\" missing", name);
        return;
    }
    if (mixer_ctl_set_enum_by_string(c, val))
        ALOGW("control \"%s\" rejects \"%s\"", name, val);
}

/*
 * ResetDevice(): the eight switches the stock HAL turns off when the audio
 * device is created (blob 0x590cc, seen in the recorder trace at device open).
 */
void routes_reset(ct07_hal *h)
{
    struct mixer *m = h->mixer;

    set_enum_named(m, "Audio_Amp_R_Switch", "Off");
    set_enum_named(m, "Audio_Amp_L_Switch", "Off");
    set_enum_named(m, "Voice_Amp_Switch", "Off");
    set_enum_named(m, "Speaker_Amp_Switch", "Off");
    set_enum_named(m, "Headset_Speaker_Amp_Switch", "Off");
    set_enum_named(m, "Ext_Speaker_Amp_Switch", "Off");
    set_enum_named(m, "Audio_ADC_1_Switch", "Off");
    set_enum_named(m, "Audio_ADC_2_Switch", "Off");

    /* DC calibration of the headphone amplifier: the blob reads the two offset
     * controls here and writes them back after calibrating.  Without a way to
     * measure the offset we only read them, like the blob does before it has
     * a calibration value. */
    if (m) {
        struct mixer_ctl *c = mixer_get_ctl_by_name(m, "Audio HPL Offset");
        if (c && mixer_ctl_get_type(c) == MIXER_CTL_TYPE_INT)
            ALOGD("HPL offset %d", mixer_ctl_get_value(c, 0));
        c = mixer_get_ctl_by_name(m, "Audio HPR Offset");
        if (c && mixer_ctl_get_type(c) == MIXER_CTL_TYPE_INT)
            ALOGD("HPR offset %d", mixer_ctl_get_value(c, 0));
    }

    /* setMicType(): the mic bias mode, ACC for all four inputs unless a
     * property asks for something else (the blob's setMicType()). */
    devcfg_apply(h->cfg, m, "Mic1TypeACCMode", "setting");
    devcfg_apply(h->cfg, m, "Mic2TypeACCMode", "setting");
    devcfg_apply(h->cfg, m, "Mic3TypeACCMode", "setting");
    devcfg_apply(h->cfg, m, "Mic4TypeACCMode", "setting");

}

/*
 * The blob programs the voice-wakeup block after it has opened the speech
 * messenger, even though VOW is dead on this platform (no /dev/vow in this
 * kernel): three integer controls with these measured values at every device
 * open.
 */
void routes_vow_init(ct07_hal *h)
{
    struct mixer *m = h->mixer;
    struct mixer_ctl *c;

    if (!m)
        return;
    c = mixer_get_ctl_by_name(m, "Audio VOWCFG2 Data");
    if (c)
        mixer_ctl_set_value(c, 0, 8738);
    c = mixer_get_ctl_by_name(m, "Audio VOWCFG3 Data");
    if (c)
        mixer_ctl_set_value(c, 0, 34663);
    c = mixer_get_ctl_by_name(m, "Audio VOWCFG4 Data");
    if (c)
        mixer_ctl_set_value(c, 0, 14);
}

void routes_aud_clk_buf(struct mixer *m, bool on)
{
    set_enum_named(m, "AUD_CLK_BUF_Switch", on ? "On" : "Off");
}

void routes_irq_period(struct mixer *m, unsigned frames)
{
    struct mixer_ctl *c;
    if (!m)
        return;
    c = mixer_get_ctl_by_name(m, "Audio IRQ1 CNT");
    if (!c) {
        ALOGW("control \"Audio IRQ1 CNT\" missing");
        return;
    }
    if (mixer_ctl_set_value(c, 0, (int)frames))
        ALOGW("Audio IRQ1 CNT rejects %u", frames);
}

/* --------------------------------------------------------- output paths */

/*
 * Which audio_device.xml sequences a device needs.  The names come from the
 * stock HAL's Open*Path() functions (see SPEC.md for the addresses).
 */
struct out_route {
    audio_devices_t device;
    const char *on[3];    /* sequences for turnon, NULL terminated */
    const char *off[3];
};

static const struct out_route out_routes[] = {
    /* The speaker is driven through the headphone amplifier plus the external
     * speaker amplifier: OpenSpeakerPath() applies these two. */
    { AUDIO_DEVICE_OUT_SPEAKER, { "headphone_output", "ext_speaker_output", NULL },
      { "ext_speaker_output", "headphone_output", NULL } },
    { AUDIO_DEVICE_OUT_WIRED_HEADSET, { "headphone_output", NULL }, { "headphone_output", NULL } },
    { AUDIO_DEVICE_OUT_WIRED_HEADPHONE, { "headphone_output", NULL }, { "headphone_output", NULL } },
    { AUDIO_DEVICE_OUT_EARPIECE, { "receiver_output", NULL }, { "receiver_output", NULL } },
};

static const struct out_route *find_out_route(audio_devices_t device)
{
    for (unsigned i = 0; i < sizeof(out_routes) / sizeof(out_routes[0]); i++)
        if (out_routes[i].device == device)
            return &out_routes[i];
    return NULL;
}

/* The blob counts clients per device; the switch goes off only when the last
 * stream that wanted it has gone (AudioALSAHardwareResourceManager::
 * startOutputDevice/stopOutputDevice, mStartOutputDevicesCount). */
/* Find (or record) the client counter for one device. */
static struct dev_ref *dev_ref_get(struct dev_ref *tab, size_t n, audio_devices_t device,
                                   bool create)
{
    for (size_t i = 0; i < n; i++)
        if (tab[i].device == device && tab[i].count)
            return &tab[i];
    if (!create)
        return NULL;
    for (size_t i = 0; i < n; i++)
        if (!tab[i].count) {
            tab[i].device = device;
            return &tab[i];
        }
    return NULL;
}

int routes_output_on(ct07_hal *h, audio_devices_t device)
{
    const struct out_route *r = find_out_route(device);
    struct dev_ref *ref = dev_ref_get(h->out_devs, 8, device, true);
    int count = ref ? ++ref->count : 1;

    if (!r) {
        ALOGW("output device %#x: no route", device);
        return count;
    }
    if (count > 1)
        return count;   /* already on */

    for (int i = 0; r->on[i]; i++)
        devcfg_apply(h->cfg, h->mixer, r->on[i], "turnon");
    return count ? count : 1;
}

int routes_output_off(ct07_hal *h, audio_devices_t device)
{
    const struct out_route *r = find_out_route(device);
    struct dev_ref *ref = dev_ref_get(h->out_devs, 8, device, false);
    int count = ref ? --ref->count : 0;

    if (ref && ref->count == 0)
        ref->device = 0;
    if (!r || count > 0)
        return count;

    for (int i = 0; r->off[i]; i++)
        devcfg_apply(h->cfg, h->mixer, r->off[i], "turnoff");
    return 0;
}

/* ---------------------------------------------------------- input paths */

/*
 * Input sequences.  "builtin_Mic_SingleMic" and "headset_mic_input" are what the
 * blob applies: its log names them when a capture stream opens
 * (capture scenario, ApplyDeviceTurnonSequenceByName()).
 */
struct in_route {
    audio_devices_t device;
    const char *on;
    const char *off;
};

static const struct in_route in_routes[] = {
    { AUDIO_DEVICE_IN_BUILTIN_MIC, "builtin_Mic_SingleMic", "builtin_Mic_SingleMic" },
    { AUDIO_DEVICE_IN_BACK_MIC, "builtin_Mic_BackMic", "builtin_Mic_BackMic" },
    { AUDIO_DEVICE_IN_WIRED_HEADSET, "headset_mic_input", "headset_mic_input" },
};

/*
 * What the blob does when it starts an input device, in this order (**[blob
 * log]**, scenario capture): the ADC gains (Audio_PGA1..4_Setting = 18Db from
 * its NVRAM record), then the microphone mode, then the device's own sequence
 * from audio_device.xml ("ApplyDeviceTurnonSequenceByName() DeviceName =
 * builtin_Mic_SingleMic"), and it leaves the path on until the device is
 * stopped.
 *
 * The mode is the one its log names: `setMIC1Mode(), isphonemic 0, micmode 2`
 * gives DCCMODE (scenario capture, source DEFAULT) and `isphonemic 1, micmode
 * 6` gives DCCECMSINGLEMODE (source MIC). Only MIC1 and MIC2 are set.
 */
static const char *input_mic_mode_name(audio_source_t source)
{
    bool phonemic = source == AUDIO_SOURCE_MIC || source == AUDIO_SOURCE_VOICE_RECOGNITION ||
                    source == AUDIO_SOURCE_VOICE_COMMUNICATION ||
                    source == AUDIO_SOURCE_VOICE_CALL;
    return phonemic ? "DCCECMSINGLEMODE" : "DCCMODE";
}

static void input_mic_mode(ct07_hal *h, audio_source_t source)
{
    const char *mode = input_mic_mode_name(source);

    volume_apply_capture(h);
    set_enum_named(h->mixer, "Audio_MIC1_Mode_Select", mode);
    set_enum_named(h->mixer, "Audio_MIC2_Mode_Select", mode);
}

/*
 * The voice call's own input path, applied when the mode goes to IN_CALL and
 * nothing else: the blob's log names "setMIC1Mode(), isphonemic 0, micmode 2",
 * then the two mode settings, then the "builtin_Mic_SingleMic" turn-on
 * sequence, and no ADC gains - those arrive with the first capture stream
 * (SetCaptureGain, "Audio_PGA1..4_Setting = 18Db").
 */
void routes_call_input_on(ct07_hal *h)
{
    set_enum_named(h->mixer, "Audio_MIC1_Mode_Select", "DCCMODE");
    set_enum_named(h->mixer, "Audio_MIC2_Mode_Select", "DCCMODE");
    devcfg_apply(h->cfg, h->mixer, "builtin_Mic_SingleMic", "turnon");
}

/* Leaving the call sets MIC1's mode again before the turn-off sequence,
 * exactly as stopping a capture device does. */
void routes_call_input_off(ct07_hal *h)
{
    set_enum_named(h->mixer, "Audio_MIC1_Mode_Select", "DCCMODE");
    devcfg_apply(h->cfg, h->mixer, "builtin_Mic_SingleMic", "turnoff");
}

int routes_input_on(ct07_hal *h, audio_devices_t device, audio_source_t source)
{
    struct dev_ref *ref = dev_ref_get(h->in_devs, 8, device, true);
    int count = ref ? ++ref->count : 1;
    const struct in_route *r = NULL;

    for (unsigned i = 0; i < sizeof(in_routes) / sizeof(in_routes[0]); i++)
        if (in_routes[i].device == device)
            r = &in_routes[i];

    if (!r) {
        ALOGW("input device %#x: no route", device);
        return count;
    }
    if (count > 1)
        return count;
    input_mic_mode(h, source);
    devcfg_apply(h->cfg, h->mixer, r->on, "turnon");
    return 1;
}

int routes_input_off(ct07_hal *h, audio_devices_t device, audio_source_t source)
{
    struct dev_ref *ref = dev_ref_get(h->in_devs, 8, device, false);
    int count = ref ? --ref->count : 0;
    const struct in_route *r = NULL;

    if (ref && ref->count == 0)
        ref->device = 0;
    for (unsigned i = 0; i < sizeof(in_routes) / sizeof(in_routes[0]); i++)
        if (in_routes[i].device == device)
            r = &in_routes[i];

    if (!r || count > 0)
        return count;
    /* Stop sets the mode of MIC1 again (and only MIC1) before the turnoff
     * sequence: both opens in scenario capture show the extra write. */
    set_enum_named(h->mixer, "Audio_MIC1_Mode_Select", input_mic_mode_name(source));
    devcfg_apply(h->cfg, h->mixer, r->off, "turnoff");
    return 0;
}
