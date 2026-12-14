# lowlevel stream: notes

Base tree: `$T` = rom-nx549j-lineage-18.1-tissot as it is, including the m95/m681/m5c
edits other ports left in it (device/meizu is hidden at build time, but their changes in
hardware/interfaces, system/core, bionic, frameworks/* stay in the build). Several LOS 16
patches turned out to be in `$T` already because of that.

All patches here apply to `$T` with `patch -p1 -N --dry-run`, and in sequence per project
on a scratch copy, with no fuzz. hardware/interfaces 0008 shows offsets on its own because
it sits on top of 0005; in sequence it is clean. None of the projects overlaps with the
patches of the other streams or with `device-a11/patches/lineage-18.1`.

## Patch list

| 18.1 patch | from LOS 16 | change against LOS 16 |
|---|---|---|
| hardware/interfaces/0001 audio: skip get_capture_position | hi/0001 | file is now `audio/core/all-versions/default/StreamIn.cpp` |
| hardware/interfaces/0002 audio: master mute not supported | hi/0002 | `Device.cpp`; same macro approach |
| hardware/interfaces/0003 bluetooth h4 single write | hi/0003 | same |
| hardware/interfaces/0004 hwc2on1adapter no acquire fence | hi/0005 | applies unchanged (still in hardware/interfaces/graphics/composer/2.1/utils/hwc2on1adapter) |
| hardware/interfaces/0005 camera device@1.0 MTK HAL1 | hi/0006 | only the ANativeWindowBuffer half; the NULL-cookie/sOpenDevice half is already in `$T` |
| hardware/interfaces/0006 camera provider@2.4 legacy MTK | hi/0007 | only RTLD_GLOBAL preload of libcam.halsensor/libmtkcam_metastore and the sdcard_rw/media_rw groups; `/dev/binder` is already in `$T` (m95) |
| hardware/interfaces/0007 wifi HAL groups | hi/0008 | file is now `wifi/1.4/default/*.rc`; lazy rc gets the same groups |
| hardware/interfaces/0008 camera device@1.0 YUV recording | hi/0009 | applies as is on top of 0005 |
| hardware/libhardware/0001 get_microphones at the end | lh/0001 | moved after the A11 add/remove_device_effect members |
| frameworks/av/0001 ACodec buffer count fallback | av/0001 | unchanged |
| frameworks/av/0002 audioflinger no lock across openDevice | av/0002 | A11 also holds mHardwareLock in loadHwModule(); both locks are released around openDevice() and retaken in order (mLock, then mHardwareLock). Callers of loadHwModule_l(): loadHwModule() and findSuitableHwDev_l(), both hold both locks |
| frameworks/av/0003 RecordThread resample buffer | av/0003 | unchanged |
| system/core/0001 liblog __xlog_buf_printf | core/0002 | liblog is C++ now (`logger_write.cpp`, still in system/core on A11). `extern "C"`, Android-only, symbol in `LIBLOG_PRIVATE` so it stays out of NDK/LLNDK/APEX stubs. Runtime behaviour kept: logs only while `ro.disable.xlog` is "0"; unset reads back empty, so xlog is off by default exactly as on LOS 16 |
| system/core/0002 libnetutils ifc_* | core/0003 | unchanged (libnetutils still in system/core on A11) |
| system/bt/0001 bt: degrade instead of aborting | bt/0001 | first hunk adapted (P had ble_offload_features_supported) |
| frameworks/opt/telephony/0001 RIL re-arm proxy | tel/0001 | A11 only catches RemoteException there; the replay goes into that catch |

## LOS 16 patches not ported

- hardware/interfaces/0004 gnss NMEA copy: already in `$T` (`gnss/1.0/default/Gnss.cpp`,
  Meizu MX6 fix, copies `std::string(nmea, length)` after a null/negative check).
- hardware/interfaces/0010 wifi AP name from `ro.vendor.wifi.sap.interface`: upstream in
  A11 (`wifi/1.4/default/wifi_chip.cpp` getApIfaceName/allocateApIfaceName).
  `device-a11/system.prop` already sets `ro.vendor.wifi.sap.interface=ap0`.
- system/core/0001 init unmangled socket names: already in `$T`
  (`init/service_utils.cpp` Descriptor::Publish, ported earlier from this LOS 16 patch).
- bionic/0001 null printf format: already in `$T` (`libc/stdio/vfprintf.cpp`).
- frameworks/opt/telephony/0002 single active SIM gets data/voice/SMS: superseded.
  A11 MultiSimSettingController.updateDefaults() sets data, voice and SMS to the only
  primary subscription on boot (PRIMARY_SUB_INITIALIZED), on SIM added and on swap. A
  shutdown guard is not needed because nothing reassigns the defaults to the last
  remaining slot on the way down. One difference: hot removal of one of two SIMs on a
  dual-modem device clears the defaults and asks via notification, as AOSP intends.
- vendor/mediatek 0001-0005: all already in the 18.1 vendor/mediatek:
  - 0001 libgui/libui shims: `symbols/gui.cpp` and `ui.cpp` carry the same
    GraphicBuffer ctors, setName, GLConsumer::getCurrentBuffer(), IDumpTunnel, Fence
    ctor/dtor and int-usage GraphicBufferMapper::lock; `Android.mk` has both
    MULTILIB and -Wno-return-type-c-linkage.
  - 0002 MTK_SYMBOLS_GUI_ONLY: present. libmtkshim_ui is outside the guard (not for
    TARGET_DEVICE m681). libmtkshim_sensor and libmtkshim_icu are also outside it now,
    so ct07 builds them too through `device-a11/Android.mk`.
  - 0003 wifi_hal build fixes: present (GSCAN_SUBCMD_GET_CHANNEL_LIST, no
    wifi_wait_for_driver_ready).
  - 0004 rild cflags: present.
  - 0005 roamingProtocol guard: present in `include/telephony/ril.h`. ct07 builds its own
    libril (`device-a11/ril/libril`), which already defines MTK_RIL_IAA_NO_ROAMING_PROTOCOL
    and MTK_RIL_DEVICE_IDENTITY_FROM_IMEI. The vendor/mediatek libril filter (m5c m5s
    m2note) does not matter for ct07.

## Things in `$T` from other ports that also hit ct07

These are in the lower tree and need no patch. They are worth knowing when reading logs:
- camera provider runs on `/dev/binder` (m95). hal_camera_default needs binder_device in
  sepolicy (ct07 needed this on LOS 16 too).
- composer 2.1 service writes `m95composer: ...` lines to /dev/kmsg at start (debug left
  in `graphics/composer/2.1/default/service.cpp`). Harmless.
- `ro.vendor.audio.legacy_nougat_abi` guards in the audio HAL: they only cover code under
  `MAJOR_VERSION >= 4`. ct07 builds `android.hardware.audio@2.0-impl`, where none of those
  paths exist, so the property is not needed.
- telephony: baseband version trimming (GsmCdmaPhone) and a 30 s timeout for carrier
  privilege rule loading (UiccCarrierPrivilegeRules). The second is the same M-era
  mtk-ril stale-token problem.
- vendor_interface.cc can mask LE features byte 0 through `ro.vendor.bt.le_features_mask0`
  (MT6797 DLE quirk). system/bt 0001 handles the same refusal in the stack, so ct07 does
  not need the property.

## Meizu M6 (m3_meizu_m6-common/patches) review

None of these patches applies to `$T`. They were carried over from the cm-12.1/13 era:
`external/bluetooth/bluedroid`, `PhoneBase`/`GSMPhone`, socket-based `MediaTekRIL.java`,
`policy/src/.../impl`, `services/inputflinger/InputDispatcher.cpp`, netd
`SoftapController`. A dry run against `$T` fails on every file or finds no file. The M6
build on this tree does not use them (`apply.sh` is not called by anything here). The
decision for each against the needs of ct07 (A11, 3.18 kernel, M blobs):

| M6 patch | needed for ct07? | reason |
|---|---|---|
| frameworks_av 0001: MZCameraService (`meizu.camera`), Meizu camcorder qualities | no | Meizu camera app/service only |
| frameworks_av 0001: AudioSystem/IAudioFlinger get/setAudioData + audio_hw_device set/get_audio_data | no | MTK engineering-mode audio path; nothing in AOSP calls it, and ct07 has no MTK EM apps. It would also need the matching audio.h slots |
| frameworks_av 0001: openInput_l accepts a HAL rate > 2x the requested one | no | LOS 16 capture works without it on the same HAL; A11 RecordThread resamples anyway. Candidate if `openInput` fails with BAD_VALUE for 8/16 kHz requests |
| frameworks_av 0002: revert b/28466701 ANW pointer adjust | no | the adjust code is gone upstream since N. Recording with the M HAL1 is handled by hardware/interfaces 0008 (YUV callbacks) |
| frameworks_base 0001 (8000 lines): Meizu BuildExt/MzSettings/gestures/DeviceControlService, MTK PerfService, Xlog.java, thermal, GPS status ext, telephony constants | no | Flyme/MTK framework APIs used by Flyme and MTK apps; ct07 runs none. Telephony constants live in the HIDL RIL now |
| frameworks_base 0002: zygote fd allowlist `/proc/ged` | no (watch) | LOS 16 did not need it with the same Mali/GED blobs, and A11 preloads the graphics driver the same way Pie did. If the zygote aborts with "Unsupported fd /proc/ged" or "Not whitelisted (… /proc/ged)", either add `/proc/ged` to `kPathWhitelist` in `frameworks/base/core/jni/fd_utils.cpp` or set `ro.zygote.disable_gl_preload=true` |
| frameworks_native 0001: Meizu keycodes, MTK PerfService touch boost in InputDispatcher | no | ct07 keypad uses AOSP keycodes; perfservice boost is optional and libperfservicenative is not shipped |
| frameworks_opt_net_wifi: OUI parse fallback, SAP 2G channel list parse, WifiVendorHal channel fallback | no | A11 scanning and SoftAP take channels from wificond (`WifiNative.getChannelsForBand` → `WifiCondManager`), not from the vendor HAL. The OUI/channel-list parsing only matters with a malformed overlay value, and ct07 sets none |
| frameworks_opt_telephony 0001 (10000 lines): MediaTekRIL socket RIL, world phone, radio capability, fake ICCID, IccCardProxyEx … | no | Lollipop telephony. On A11, M-era mtk-ril is driven through vendor/mediatek rild + device libril (HIDL radio 1.0), which already translates MTK quirks. The single useful RIL quirk (stale proxy) is ported as telephony 0001 |
| hardware_libhardware 0001: audio_hw_device dummy/set_audio_data, bt interface members commented out, gps.h GnssSvStatus inserted into GpsCallbacks | no | the bt parts are for bluedroid; the audio members are for the EM path above. The gps.h change inserts `gnss_sv_status_cb` before `nmea_cb`, which would shift the callbacks for a blob built that way. The ct07 GPS blob works on LOS 16 with the AOSP layout (NMEA arrives through `nmea_cb`), so it is not built that way |
| packages_services_Telephony 0001: getRadioAccessFamily | no | upstream in A11 |
| system_core 0001: ifc_set_txq_state / ifc_ccmni_md_cfg / ifc_set_throttle | covered | the LOS 16 version is ported as system/core 0002. The M6 version issues the ioctl on the global `ifc_ctl_sock` instead of the socket it opens (bug), and `ifc_set_throttle` is a stub |
| system_netd 0001: SoftapController hostapd on ap0 | no | SoftapController no longer exists. A11 runs hostapd through IHostapd, and the AP interface comes from `ro.vendor.wifi.sap.interface=ap0` (already set) |
| external_bluetooth_bluedroid, packages_apps_Bluetooth | no | build fixes for the CM bluedroid variant with the QC interface members |

Typical candidates from the brief, checked separately:
- netd/bpf without eBPF: not needed. `getBpfSupportLevel()` returns NONE for a 3.18
  kernel (below 4.9, and `ro.kernel.ebpf.supported` is unset). bpfloader exits, and netd
  TrafficController/Tether/Clatd skip BPF. NetworkStatsFactory falls back to
  `/proc/net/xt_qtaguid` when the BPF maps are absent, so the kernel needs
  CONFIG_NETFILTER_XT_MATCH_QTAGUID as on LOS 16.
- MTK fence/HWC quirks in frameworks/native: covered without touching frameworks/native.
  The fence fd leak is in hwc2on1adapter (hardware/interfaces 0004). The Fence
  ctor/dtor symbols the MTK HWC and libgui_ext import are in libmtkshim_gui
  (vendor/mediatek/symbols/gui.cpp). `vendor/mediatek/patches/frameworks_native_fence.patch`
  is stale P-era material and is not applied by anything.
- telephony RIL quirks: see above; only the proxy re-arm is needed.

## Could not be checked without a build or the phone

- Nothing was compiled. Checks were done against the 18.1 sources: APIs, includes, lock
  order, AIDL/HIDL signatures.
- liblog: `__xlog_buf_printf` is exported through the version script in LIBLOG_PRIVATE.
  The ABI check (`header-abi-diff`) runs with `-allow-unreferenced-elf-symbol-changes`
  for every library (build/soong/cc/builder.go), and the symbol is in no exported
  header. So the liblog NDK dump comparison should not fail. The same applies to the
  libnetutils VNDK dump and the new `ifc_*` symbols.
- libhardware audio.h reorder: every module in the tree that fills `audio_hw_device` does
  it by member name, so the change is source compatible. Any prebuilt vendor audio HAL
  built against stock A11 headers would break, but ct07 has only the M blob.
- AudioFlinger 0002: if two threads loaded the same module at the same time, the second
  open is dropped (its DeviceHalInterface is released). Same as on LOS 16.
- system/bt 0001: on A11 the legacy controller start-up runs while GD is off (the
  default). With GD enabled the gd controller would be used and this patch would not
  apply to that path.
- Device properties these patches read are already in `device-a11/system.prop`
  (`ro.audio.legacy_hal_no_capture_position=1`,
  `ro.camera.legacy_hal1_yuv_recording=1`). They are system properties read by vendor
  HAL processes. On A11 the reading domains need read access to their property context
  (`default_prop` unless labelled), so it is worth checking the audit log for denials on
  them.
- vendor/mediatek: there is nothing to add for ct07, but the comment in
  vendor/mediatek/Android.mk says libmtkshim_sensor/libmtkshim_icu fail the vendor link
  check on a full-VNDK build. ct07 now builds them through `include
  vendor/mediatek/symbols/Android.mk`. `device-a11/BoardConfig.mk` does not set
  BOARD_VNDK_VERSION, so this should link. If VNDK enforcement is turned on later, the
  build would stop here first (lead's area).
