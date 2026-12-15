/*
 * Analog gain for the CT07 audio HAL.
 *
 * Everything here is measured against the stock HAL, not invented:
 *
 *  - the enum strings and their clamps come from its own control writes, read
 *    back through the recorder in tests/ (the blob's writers clamp the shared
 *    20-step PGA table to 0..19, the speaker table to 0..15 reversed, the ADC
 *    table to 0..5);
 *
 *  - the volume curve is the blob's: logToLinear(v) = 256 - (int)(0.5 - 80 *
 *    log10 v), i.e. a 0.25 dB index where 256 is 0 dB and 0 is mute, and
 *    DegradedBGain = range + (64 - range) * (256 - gain) / 256, truncated;
 *
 *  - the per-slot `range` values are the ones the blob loads from NVRAM and
 *    logs itself: "AudioALSAVolumeController: SetVolumeRange mode=N,
 *    MaxVolume=.., MinVolume=.., VolumeRange = X".  With the default record
 *    (a phone that never had /data/nvram, which is what libnvram creates from
 *    its compiled-in table) they are the k_vol_range[] table below.
 *
 * The result reproduces the blob's control writes at all 101 volume steps of
 * the four sweeps in tests/run.sh (master_speaker, master_headset,
 * master_earpiece, master_sweep), and never selects a value above what the
 * blob selects for the same volume.
 */
#include <errno.h>
#include <math.h>
#include <string.h>

#include "hal.h"

/* 20-step shared DAC PGA: index 0 is the loudest.  Same order as the kernel's
 * enum (mt_soc_codec_63xx.c), same table for handset, headset L/R and
 * line-out L/R. */
static const char *const dac_pga[] = {
    "8Db", "7Db", "6Db", "5Db", "4Db", "3Db", "2Db", "1Db", "0Db", "-1Db",
    "-2Db", "-3Db", "-4Db", "-5Db", "-6Db", "-7Db", "-8Db", "-9Db", "-10Db", "-40Db",
};

/* Speaker amplifier PGA, 16 entries, selected as table[16 - index]. */
static const char *const spk_pga[] = {
    "MUTE", "0Db", "4Db", "5Db", "6Db", "7Db", "8Db", "9Db", "10Db",
    "11Db", "12Db", "13Db", "14Db", "15Db", "16Db", "17Db",
};

/* ADC PGA in front of the microphones (Audio_PGA1..4_Setting). */
static const char *const adc_pga[] = { "0Db", "6Db", "12Db", "18Db", "24Db", "30Db" };

/*
 * Per-slot volume range, as the blob logs it at start-up from the NVRAM record
 * (Audio_Volume_Ver1): mode 0..15 = earpiece, headset, speaker, ...  The blob
 * indexes this array with its "device" argument, which is a small index (0..15)
 * and not the audio_devices_t bitmask: setMasterVolume() maps EARPIECE(1) to 0,
 * SPEAKER(2) to 3, WIRED_HEADSET(4) to 1, WIRED_HEADPHONE(8) to 2, and the
 * "no single device" case to 6 and 7.
 */
static const int k_vol_range[16] = {
    8, 5, 5, 10, 8, 7, 7, 12, 8, 5, 5, 15, 8, 5, 5, 15,
};

static const char *ctl_name_for(enum ct07_gain_ctl which)
{
    switch (which) {
    case GAIN_HEADSET_L: return "Headset_PGAL_GAIN";
    case GAIN_HEADSET_R: return "Headset_PGAR_GAIN";
    case GAIN_HANDSET: return "Handset_PGA_GAIN";
    case GAIN_LINEOUT_L: return "Lineout_PGAL_GAIN";
    case GAIN_LINEOUT_R: return "Lineout_PGAR_GAIN";
    case GAIN_SPEAKER: return "Audio_Speaker_PGA_gain";
    case GAIN_MIC1: return "Audio_PGA1_Setting";
    case GAIN_MIC2: return "Audio_PGA2_Setting";
    case GAIN_MIC3: return "Audio_PGA3_Setting";
    case GAIN_MIC4: return "Audio_PGA4_Setting";
    }
    return NULL;
}

static const char *const *table_for(enum ct07_gain_ctl which, size_t *n)
{
    switch (which) {
    case GAIN_SPEAKER:
        *n = sizeof(spk_pga) / sizeof(spk_pga[0]);
        return spk_pga;
    case GAIN_MIC1:
    case GAIN_MIC2:
    case GAIN_MIC3:
    case GAIN_MIC4:
        *n = sizeof(adc_pga) / sizeof(adc_pga[0]);
        return adc_pga;
    default:
        *n = sizeof(dac_pga) / sizeof(dac_pga[0]);
        return dac_pga;
    }
}

int volume_gain_max(enum ct07_gain_ctl which)
{
    size_t n;
    table_for(which, &n);
    return (int)n - 1;
}

/*
 * One PGA write with the blob's clamp: 0..19 for the shared table, and for the
 * speaker the index is reversed (table[16 - index], index 0 and every negative
 * index reading the neighbouring array's "8Db" as the blob does, index > 15
 * giving "0Db"), 0..5 for the ADC.
 */
int volume_set_gain(struct mixer *m, enum ct07_gain_ctl which, int index)
{
    const char *name = ctl_name_for(which);
    const char *const *tab;
    struct mixer_ctl *c;
    size_t n;

    if (!m || !name)
        return -EINVAL;
    tab = table_for(which, &n);
    c = mixer_get_ctl_by_name(m, name);
    if (!c)
        return -ENODEV;

    switch (which) {
    case GAIN_SPEAKER: {
        int t;
        if (index < 0)
            t = 16;             /* reads past the table: "8Db" in the blob */
        else if (index > 15)
            t = 1;              /* "0Db" */
        else
            t = 16 - index;
        return mixer_ctl_set_enum_by_string(c, t >= (int)n ? dac_pga[0] : tab[t]);
    }
    default:
        if (index < 0)
            index = 0;
        if (index >= (int)n)
            index = (int)n - 1;
        return mixer_ctl_set_enum_by_string(c, tab[index]);
    }
}

/* The blob's logToLinear(): 256 - (int)(0.5 - 80*log10(v)); 0 for v == 0. */
static int log_to_linear(float v)
{
    if (v <= 0.0f)
        return 0;
    return 256 - (int)(0.5 - 80.0 * log10((double)v));
}

/* DegradedBGain = range + (64 - range) * (256 - gain) / 256, truncated. */
static int degraded_bgain(int range, int gain)
{
    return (int)((float)range + (float)(64 - range) * ((256.0f - (float)gain) * (1.0f / 256.0f)));
}

static void set_pair(struct mixer *m, enum ct07_gain_ctl l, enum ct07_gain_ctl r, int index)
{
    volume_set_gain(m, l, index);
    volume_set_gain(m, r, index);
}

/*
 * The device the blob maps with, as a slot index (see k_vol_range): it is a
 * property of the *stream* the HAL currently plays through, and "no single
 * device" (0) when no stream is open, which takes the blob's dual-mode path.
 */
static int slot_for(audio_devices_t device)
{
    switch (device) {
    case AUDIO_DEVICE_OUT_EARPIECE: return 0;
    case AUDIO_DEVICE_OUT_WIRED_HEADSET: return 1;
    case AUDIO_DEVICE_OUT_WIRED_HEADPHONE: return 2;
    case AUDIO_DEVICE_OUT_SPEAKER: return 3;
    default: return -1;         /* not a single known device bit */
    }
}

/*
 * setMasterVolume: AudioFlinger's device volume.  Measured write sequences
 * (identical to the blob's, in order):
 *
 *   no stream     headset L,R = slot 6; lineout L,R = "0Db"; speaker = slot 7
 *   speaker       lineout L,R then headset L,R, all = slot 3
 *   headset       headset L,R = slot 1
 *   earpiece      handset = slot 0
 */
void volume_apply_master(ct07_hal *h, audio_devices_t device, float v)
{
    struct mixer *m = h->mixer;
    int g, idx, slot;

    if (!m)
        return;
    g = log_to_linear(v);
    slot = slot_for(device);

    if (slot < 0) {
        /* The blob's dual-mode path: two slots, 6 for the headphones and 7 for
         * the amplifier and the speaker. */
        idx = degraded_bgain(k_vol_range[6], g);
        set_pair(m, GAIN_HEADSET_L, GAIN_HEADSET_R, idx);
        volume_set_gain(m, GAIN_LINEOUT_L, 8);
        volume_set_gain(m, GAIN_LINEOUT_R, 8);
        volume_set_gain(m, GAIN_SPEAKER, degraded_bgain(k_vol_range[7], g));
        return;
    }

    idx = degraded_bgain(k_vol_range[slot], g);
    switch (device) {
    case AUDIO_DEVICE_OUT_EARPIECE:
        volume_set_gain(m, GAIN_HANDSET, idx);
        break;
    case AUDIO_DEVICE_OUT_SPEAKER:
        set_pair(m, GAIN_LINEOUT_L, GAIN_LINEOUT_R, idx);
        set_pair(m, GAIN_HEADSET_L, GAIN_HEADSET_R, idx);
        break;
    default:
        set_pair(m, GAIN_HEADSET_L, GAIN_HEADSET_R, idx);
        break;
    }
}

/*
 * setVoiceVolume: the in-call volume.  The blob turns the volume into a
 * 0.25 dB index, then into a degradeDb of (256 - index) / 4, and the analog
 * write depends on the device bit (measured over the same 101 steps):
 *
 *   earpiece (bit 1)   handset PGA = 2 * degradeDb, saturating at 18
 *   speaker  (bit 2)   headset PGA = 2 * degradeDb, saturating at 5
 *   headset  (bit 0xc) headset PGA = a value that does not move with the
 *                      volume at all; the blob writes 6 for the whole sweep
 *                      (see SPEC.md: the table it would index is not the one
 *                      its own log names, so this follows the measurement)
 */
/*
 * After the DAC write the blob re-applies the call microphone's ADC gain on
 * every in-call volume set: all four Audio_PGA*_Setting controls, set to the
 * value its Audio_MIC record holds for the microphone the route uses - "6Db"
 * (index 1) for the handset microphone an earpiece or speaker call uses,
 * "18Db" (index 3) for the headset one.  Measured: 102 such writes per sweep
 * (one per setVoiceVolume) in voice_earpiece, voice_speaker and voice_headset,
 * and none at all in the master_* sweeps outside a call.
 */
static void voice_apply_call_adc(struct mixer *m, audio_devices_t device)
{
    int idx;

    if (device & (AUDIO_DEVICE_OUT_WIRED_HEADSET | AUDIO_DEVICE_OUT_WIRED_HEADPHONE))
        idx = 3;
    else
        idx = 1;
    volume_set_gain(m, GAIN_MIC1, idx);
    volume_set_gain(m, GAIN_MIC2, idx);
    volume_set_gain(m, GAIN_MIC3, idx);
    volume_set_gain(m, GAIN_MIC4, idx);
}

void volume_apply_voice(ct07_hal *h, audio_devices_t device, float v)
{
    struct mixer *m = h->mixer;
    int idx, dd;

    if (!m)
        return;
    idx = log_to_linear(v);
    dd = 256 - idx;
    if (dd < 0)
        dd += 3;
    dd >>= 2;

    if (device & AUDIO_DEVICE_OUT_EARPIECE) {
        int gain = 2 * dd;
        if (gain > 18)
            gain = 18;
        volume_set_gain(m, GAIN_HANDSET, gain);
    } else if (device & (AUDIO_DEVICE_OUT_WIRED_HEADSET | AUDIO_DEVICE_OUT_WIRED_HEADPHONE)) {
        /* Right before left: the blob writes the two headset controls in that
         * order on this path (measured, voice_headset). */
        volume_set_gain(m, GAIN_HEADSET_R, 6);
        volume_set_gain(m, GAIN_HEADSET_L, 6);
    } else if (device & AUDIO_DEVICE_OUT_SPEAKER) {
        int gain = 2 * dd;
        if (gain > 5)
            gain = 5;
        /* A speaker call also parks the line-out pair at 0 Db and writes the
         * headset pair right before left (measured, voice_speaker). */
        volume_set_gain(m, GAIN_LINEOUT_L, 8);
        volume_set_gain(m, GAIN_LINEOUT_R, 8);
        volume_set_gain(m, GAIN_HEADSET_R, gain);
        volume_set_gain(m, GAIN_HEADSET_L, gain);
    } else {
        /* No device bit: the blob writes nothing at all, which is what a
         * setVoiceVolume() before any stream gives it (**[measured]**, the
         * `call` scenario: 11 steps, no control write on either side). */
        return;
    }
    voice_apply_call_adc(m, device);
}

/*
 * Capture gain: the blob applies its ADC PGA (Audio_PGA1..4_Setting) from the
 * microphone parameters of the mode and source; with the default NVRAM record
 * every source this phone uses lands on the same index, "18Db" (index 3), and
 * all four controls are written.  Measured on the capture, mic_gain and call
 * scenarios.
 */
void volume_apply_capture(ct07_hal *h)
{
    struct mixer *m = h->mixer;
    if (!m)
        return;
    volume_set_gain(m, GAIN_MIC1, 3);
    volume_set_gain(m, GAIN_MIC2, 3);
    volume_set_gain(m, GAIN_MIC3, 3);
    volume_set_gain(m, GAIN_MIC4, 3);
}
