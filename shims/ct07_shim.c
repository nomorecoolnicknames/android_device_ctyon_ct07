/*
 * libshim_ct07: symbols the stock Android 6.0 MediaTek blobs import and
 * newer Android versions no longer export.
 */
#define LOG_TAG "libshim_ct07"

#include <dlfcn.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include <log/log.h>

/*
 * __pthread_gettid: private bionic helper removed in O. Imported by
 * libvcodecdrv.so (loaded with libGLES_mali.so), libMtkOmxVdecEx.so and
 * libmtkjpeg.so.
 */
pid_t __pthread_gettid(pthread_t t)
{
    return pthread_gettid_np(t);
}

/*
 * AudioSystem::getDeviceConnectionState: Android 6.0 mangled audio_devices_t
 * as uint32_t (j), whereas Android 13 libaudioclient.so exports it with the
 * enum type audio_devices_t (15audio_devices_t). The ABI is identical.
 * Imported by audio.primary.mt6737t.so.
 */
typedef int (*a13_get_device_connection_state_fn)(uint32_t device, const char *device_address);

int ct07_AudioSystem_getDeviceConnectionState(uint32_t device, const char *device_address)
    __asm__("_ZN7android11AudioSystem24getDeviceConnectionStateEjPKc");
int ct07_AudioSystem_getDeviceConnectionState(uint32_t device, const char *device_address)
{
    static a13_get_device_connection_state_fn real_fn = NULL;
    if (!real_fn) {
        const char *sym =
            "_ZN7android11AudioSystem24getDeviceConnectionStateE15audio_devices_tPKc";
        real_fn = (a13_get_device_connection_state_fn)dlsym(RTLD_NEXT, sym);
        if (!real_fn) {
            real_fn = (a13_get_device_connection_state_fn)dlsym(RTLD_DEFAULT, sym);
        }
    }
    if (!real_fn) {
        ALOGW("AudioSystem::getDeviceConnectionState(0x%x, %s): target symbol not found",
              device, device_address ? device_address : "");
        return 0; /* AUDIO_POLICY_DEVICE_STATE_UNAVAILABLE */
    }
    return real_fn(device, device_address);
}

/*
 * AudioSystem::setDeviceConnectionState: imported by stock libradioservice.so
 * with the M-era (uint32_t device, audio_policy_dev_state_t state,
 * const char *address, const char *name) signature.
 *
 * In Android 13 libaudioclient.so, the signature changed completely to
 * setDeviceConnectionState(audio_policy_dev_state_t,
 *     const android::media::audio::common::AudioPort&, audio_format_t)
 * (_ZN7android11AudioSystem24setDeviceConnectionStateE24audio_policy_dev_state_tRKNS_5media5audio6common9AudioPortE14audio_format_t),
 * which takes an AIDL AudioPort parcelable and cannot be forwarded directly
 * from C. Return OK cleanly so libradioservice.so resolves without ABI mismatch.
 */
int ct07_AudioSystem_setDeviceConnectionState(uint32_t device, int state,
                                              const char *device_address,
                                              const char *device_name)
    __asm__("_ZN7android11AudioSystem24setDeviceConnectionStateEj24audio_policy_dev_state_tPKcS3_");
int ct07_AudioSystem_setDeviceConnectionState(uint32_t device, int state,
                                              const char *device_address,
                                              const char *device_name)
{
    ALOGW("AudioSystem::setDeviceConnectionState(0x%x, %d, %s, %s): no-op on Android 13",
          device, state, device_address ? device_address : "",
          device_name ? device_name : "");
    return 0; /* OK */
}

/*
 * MediaTek voice-unlock statics on android::AudioSystem, imported by the
 * stock audio.primary.mt6737t.so and never part of AOSP. The HAL calls them
 * only for voice unlock; no-op returns.
 */
#define VU_STUB(ret, name, mangled, params, retval) \
    ret name params __asm__(mangled);               \
    ret name params { return retval; }

#define U __attribute__((unused))
VU_STUB(int, ct07_vu_ReadRefFromRing,
        "_ZN7android11AudioSystem15ReadRefFromRingEPvjS1_",
        (void *a U, uint32_t b U, void *c U), 0)
VU_STUB(int, ct07_vu_SetVoiceUnlockSRC,
        "_ZN7android11AudioSystem17SetVoiceUnlockSRCEjj",
        (uint32_t a U, uint32_t b U), 0)
VU_STUB(int, ct07_vu_stopVoiceUnlockDL,
        "_ZN7android11AudioSystem17stopVoiceUnlockDLEv", (void), 0)
VU_STUB(int, ct07_vu_startVoiceUnlockDL,
        "_ZN7android11AudioSystem18startVoiceUnlockDLEv", (void), 0)
VU_STUB(int, ct07_vu_GetVoiceUnlockULTime,
        "_ZN7android11AudioSystem20GetVoiceUnlockULTimeEPv", (void *a U), 0)
VU_STUB(int, ct07_vu_GetVoiceUnlockDLLatency,
        "_ZN7android11AudioSystem23GetVoiceUnlockDLLatencyEv", (void), 0)
VU_STUB(void *, ct07_vu_getVoiceUnlockDLInstance,
        "_ZN7android11AudioSystem24getVoiceUnlockDLInstanceEv", (void), NULL)
VU_STUB(int, ct07_vu_freeVoiceUnlockDLInstance,
        "_ZN7android11AudioSystem25freeVoiceUnlockDLInstanceEv", (void), 0)
