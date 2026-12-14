# boot stream: CT07 device tree for LineageOS 18.1

`T` = /srv/forge/android/nx549j/rom-nx549j-lineage-18.1-tissot. All line
numbers refer to that tree. Nothing here was built or run on hardware.

Branch `a11-boot` in `~/w/a11-port/boot/device`, rebased on `ct07-a11`
(dc63401). Exports:

- `patches/device/bird/ct07/0001..0008` (`git format-patch ct07-a11`;
  `git am` in order on a fresh ct07-a11 clone: OK)
- `patches/system/libhidl/0001-no-getservice-sleep.patch`
  (`patch -p1 -N --dry-run -d $T/system/libhidl`: OK)

## How this device boots on 11

- LK passes the cmdline; the kernel DT has `firmware/android/fstab/system`
  and `boot_devices`. First-stage init reads the DT fstab
  (`init/first_stage_mount.cpp:159` ReadFirstStageFstab,
  `fs_mgr/fs_mgr_fstab.cpp:325-404` ReadFstabFromDt, `:848-865`
  GetBootDevices) and creates `/dev/block/by-name/*` only for the boot
  devices (`init/devices.cpp:353-370`). This works on 18.1 unchanged; a
  ramdisk fallback fstab is pointless, because without the DT node there
  are no boot_devices and so no by-name links either.
- With /system in the first-stage fstab, init mounts it and does
  `SwitchRoot("/system")` (`first_stage_mount.cpp:448-470`). On 11,
  system.img always holds the root (`build/make/tools/releasetools/build_image.py:138-172`);
  the boot ramdisk is only `TARGET_RAMDISK_OUT` with `init_first_stage`
  (`system/core/init/Android.mk:64-69,134-136`). So `root/` files of
  PRODUCT_COPY_FILES are allowed (only VINTF copies are rejected,
  `build/make/core/Makefile:20-39`), but they land in the read-only
  system root, not in a ramdisk.
- Second stage: init.rc imports `/init.${ro.hardware}.rc` and
  `/vendor/etc/init/hw/init.${ro.hardware}.rc` (`rootdir/init.rc:9-10`);
  ueventd reads `/system/etc/ueventd.rc`, `/vendor/ueventd.rc`,
  `/odm/ueventd.rc`, `/ueventd.${ro.hardware}.rc` (`init/ueventd.cpp:291`);
  fs_mgr/vold use `/odm/etc/fstab.X`, `/vendor/etc/fstab.X`, `/fstab.X`
  (`fs_mgr_fstab.cpp:410-425`). `/vendor` is the symlink to
  `/system/vendor` (`rootdir/Android.mk:90`).
- Sepolicy is monolithic: shipping API 23 gives PRODUCT_SEPOLICY_SPLIT
  false (`build/make/core/config.mk:690-718`), `sepolicy` goes to the
  system root (`system/sepolicy/Android.mk:1262-1265`).

## Device tree commits

### 0001 ct07: boot files under /vendor for the Android 11 root layout
- init.mt6735/.project/.modem/.mt6735.usb/.ct07 rc to
  `/vendor/etc/init/hw/`, fstab to `/vendor/etc/fstab.mt6735`, ueventd rules
  to `/vendor/ueventd.rc` (paths above; same as `$T/device/meizu/m95/rootdir/Android.mk`).
  Imports made absolute: relative imports were resolved against the old
  ramdisk root.
- Removed `mount ext4 /dev/block/mmcblk0p20 /system ro wait` from `on fs`
  and `on charger`: after the switch_root, /system is the root and a second
  mount would put system.img over /system. `mount_all` skips "/" and
  "/system" anyway (`fs_mgr/fs_mgr.cpp:1350`).
- `mount_all`/`swapon_all` now use `/vendor/etc/fstab.mt6735`.
- `mkdir /protect_f /protect_s /persist /nvdata /custom` in `on init` fail
  on the read-only root; replaced by
  `BOARD_ROOT_EXTRA_FOLDERS := protect_f protect_s nvdata`
  (`system/core/rootdir/Android.mk:79-81`). /persist and /custom have no
  fstab entry, so they were dropped together with the `chown/chmod /persist`.
- zram `max_comp_streams=4` moved from a sysfs write into the fstab flag
  (`fs_mgr/fs_mgr_fstab.cpp:246`); lz4k is still written before swapon.

### 0002 ct07: keep the Android Go prop files
`TARGET_SYSTEM_PROP := system.prop` became `+=`. On 11,
`go_defaults_512.mk:21` and `go_defaults_common.mk:56` add their prop files
through `TARGET_SYSTEM_PROP +=`, and BoardConfig is evaluated after the
product makefiles, so `:=` silently dropped: heapgrowthlimit 128m /
heapsize 256m, ro.lmk.critical_upgrade/upgrade_pressure/downgrade_pressure/
kill_heaviest_task, ro.lmk.medium=700, dalvik.vm.madvise-random,
pm.dexopt.shared=quicken, ro.statsd.enable. `ro.lmk.medium=800` from
lineage_ct07.mk still wins: PRODUCT_PROPERTY_OVERRIDES come after the prop
files in build.prop (`build/make/core/Makefile:415-480`) and the last value
of a property wins at load (`init/property_service.cpp:706-714`). The
"first one wins" comment in lineage_ct07.mk was Pie-era and is fixed.

### 0003 ct07: VINTF manifest for Android 11
- The old manifest declared `android.hardware.wifi 1.2` and
  `wifi.supplicant 1.1`. On 18.1 the wifi service, wpa_supplicant and
  hostapd install their own fragments (IWifi 1.4,
  `hardware/interfaces/wifi/1.4/default/Android.mk:86`; ISupplicant 1.3,
  `external/wpa_supplicant_8/wpa_supplicant/Android.mk:1771`; hostapd 1.2);
  same for health 2.1 (`hardware/interfaces/health/2.1/default/Android.bp:74`)
  and cas 1.2. Same HAL name + same major version is rejected by
  `HalManifest::shouldAdd` (`system/libvintf/HalManifest.cpp:44-65`), which
  makes `VintfObject::addDirectoryManifests` fail (`VintfObject.cpp:212-236`),
  i.e. the whole device manifest is lost.
- New entries (only HALs whose server device.mk ships): audio 2.0
  IDevicesFactory and audio.effect 6.0 IEffectsFactory (libaudiohal loads
  nothing for an undeclared version: `frameworks/av/media/libaudiohal/FactoryHalHidl.cpp:71-99`;
  the audio service registers the first available of 6.0..2.0, device.mk
  ships audio@2.0-impl + effect@6.0-impl); keymaster 3.0 (keystore enumerates
  via listManifestByInterface, `system/security/keystore/keystore_main.cpp:59,107-120`,
  otherwise software keymaster); camera.provider 2.4 legacy/0
  (`CameraProviderManager.cpp:71`); drm 1.0 ICryptoFactory/IDrmFactory
  (`frameworks/av/drm/libmediadrm/DrmUtils.cpp:75`, `CryptoHal.cpp:132`);
  composer 2.1, allocator 2.0, bluetooth 1.0, light 2.0, vibrator 1.0,
  media.omx 1.0 IOmx/IOmxStore, configstore 1.1 (base_vendor.mk); mapper 2.0
  and gnss 1.0 as passthrough.
- No target-level: with PRODUCT_ENFORCE_VINTF_MANIFEST false assemble_vintf
  writes "legacy" (`system/libvintf/AssembleVintf.cpp:483-489`), and the build
  only runs `checkvintf --check-one` on it (`build/make/core/Makefile:3882-3900`).
- Not declared: radio. MTK libril registers only radio@1.0 IRadio
  slot1/slot2 + IOemHook (`vendor/mediatek/ril/libril/ril_service.cpp:8980-9010`);
  a declared hwbinder HAL makes `getService(retry=true)` wait forever, which
  would block the phone process if rild dies. Left as the Pie-style legacy
  lookup; RIL.java retries by itself.
- wpa_supplicant service in init.ct07.rc: added `interface` lines for
  ISupplicant 1.2 and 1.3 (18.1 serves 1.3).

### 0004 ct07: health HAL; drop modules 18.1 does not have
- `android.hardware.health@2.1-impl` + `-service`: 11 has no healthd in the
  system image, and BatteryService throws NoSuchElementException without an
  IHealth "default"/"backup" (`frameworks/base/services/core/java/com/android/server/BatteryService.java:272,332,1493-1494`),
  which stops system_server. Same as m95/m681 device.mk in $T.
- `android.hardware.graphics.composer@2.1-impl` does not exist on 18.1:
  `composer@2.1-service` loads the HWC module itself through
  `composer-passthrough` HwcLoader + libhwc2on1adapter
  (`hardware/interfaces/graphics/composer/2.1/default/Android.bp`).
- `wpa_supplicant.conf` is no longer a module (commented out at
  `external/wpa_supplicant_8/wpa_supplicant/Android.mk:1796`); device.mk
  already copies the template.
- All other PRODUCT_PACKAGES names exist in $T or in the device tree / the
  local_manifests projects (MonoLaunch, CT07KeyMouse); index in
  `work/modules.txt`.

### 0005 ct07: lmkd PSI switch and Android 11 memory limits
- lmkd (`system/memory/lmkd/lmkd.cpp`) reads `ro.lmk.use_psi` (default true)
  and falls back to vmpressure when `/proc/pressure` is missing
  (`:2975-2992`), so the current kernel gets vmpressure and a PSI kernel gets
  PSI with no change. One switch to force vmpressure on a PSI kernel:
  `setprop persist.ct07.lmk_psi 0`, reboot. lmkd starts in `on init`
  (`rootdir/init.rc:392`), before persistent props, so ct07-lowram.rc sets
  `ro.lmk.use_psi false` and `lmkd.reinit 1`; the reinit re-reads props and
  rebuilds the monitors (`lmkd.cpp:1442-1452`, `lmkd.rc`). ro.lmk.use_psi has
  no property_contexts type on 18.1, lmkd.reinit is `int`.
- In PSI mode on a low-RAM device lmkd uses the new strategy
  (`lmkd.cpp:2860-2861`) with the low-RAM defaults (partial stall 200 ms,
  thrashing 30 %, decay 50 %); `ro.lmk.medium/critical` apply only to the
  vmpressure mode. Tunables if needed: `ro.lmk.psi_partial_stall_ms`,
  `ro.lmk.psi_complete_stall_ms`, `ro.lmk.thrashing_limit`,
  `ro.lmk.swap_free_low_percentage` (`:3290-3326`).
- `ro.vendor.qti.sys.fw.bg_apps_limit=16` has no reader on 18.1. The cached
  process limit is the `activity_manager/max_cached_processes` device_config
  flag (`ActivityManagerConstants.java:94,681-695`, default 32);
  ct07-lowram.rc sets it to 16 at boot_completed through
  `/system/bin/device_config`.
- `dalvik.vm.dex2oat-threads=2` (read by installd,
  `frameworks/native/cmds/installd/dexopt.cpp:362-366`). dex2oat-Xmx stays at
  runtime_libart.mk's 512m (zram backs it).

### 0006 ct07: drop the stock swap services
`enableswap` (class late_start, started on every boot) and `swapoff_action`
ran `/enableswap.sh`/`/disableswap.sh` (not installed) with seclabels
`enableswap`/`disableswap` that 18.1 policy does not define. A bad seclabel
only aborts the forked child (`init/service.cpp:245-246`, `init/util.cpp:675-683`),
so this is cleanup, not a boot fix.

### 0007 ct07: charger service for off-mode charging
Neither Pie nor 18.1 system/core defines `service charger`; 11 expects the
device to declare `/system/bin/charger` (`hardware/interfaces/health/2.1/README.md:125-145`).
`charger` is in base_system.mk:50; it uses the health 2.1 HAL
(`system/core/healthd/charger_utils.cpp:28-40`), whose service is
`class hal charger`, and hwservicemanager is started from `on init`.

### 0008 ct07: board config comments for 18.1
Comments only: WITH_DEXPREOPT_BOOT_IMG_AND_SYSTEM_SERVER_ONLY defaults to true
only for eng on 11 (`build/make/core/dex_preopt_config.mk:15-22`), so the
explicit false is kept; jemalloc path is `external/jemalloc_new`;
monolithic sepolicy note.

## ROM patch

### system/libhidl/0001-no-getservice-sleep.patch
`getRawServiceInternal` (`transport/ServiceManagement.cpp:761-769`) sleeps
1 s in every getService when the manifest is not enforced: also for declared
HALs, for getStub lookups (every `registerPassthroughServiceImplementation`
service at start) and for every version probe (RIL.java tries
IRadio 1.5..1.0, i.e. 5 s before the 1.0 match on each proxy lookup). The
patch drops the sleep and logs one warning only for undeclared, non-stub
lookups. Declared HALs still wait through the Waiter; undeclared ones get the
single lookup they had before 11. Not needed if the lead prefers to keep
stock libhidl; then expect seconds of extra boot time.

## Checked, no change needed
- Init rc syntax: every keyword in the device rc files is a valid 18.1
  service option or builtin (`init/service_parser.cpp`, `init/builtins.cpp`);
  all user/group names exist in `android_filesystem_config.h`; the
  `setprop` values fit the property_contexts types. Note
  `copy-init-script-file-checked` runs host_init_verifier on all
  `init*.rc` and `etc/init` copies at build time
  (`build/make/core/definitions.mk:2478-2505`, `core/Makefile:58-60`), so a
  parse error now fails the build. The verifier itself was not run (no host
  build here).
- Actions in /vendor rc files run in the vendor_init subcontext on a
  non-split device (`init/selinux.cpp:581-585` returns FUTURE,
  `init/subcontext.cpp:333`). With permissive SELinux this only logs;
  `mount_all`/`swapon_all`/`start` still run in init.
- Services keep `/system/bin` paths for the MTK blobs; nothing in 18.1 init
  restricts vendor rc services to /vendor.
- Sepolicy: all types used by `sepolicy/` exist in 18.1 (gpu_device,
  graphics_device, proc_type, fs_type); BOARD_SEPOLICY_DIRS is merged into
  the vendor dirs (`system/sepolicy/Android.mk:103-104`);
  SELINUX_IGNORE_NEVERALLOWS is accepted for non-user builds (`:89-96`).
  `androidboot.selinux=permissive` needs a userdebug/eng build.
- `TARGET_USES_64_BIT_BINDER := true` is still honoured
  (`build/make/core/soong_config.mk:9-12`). MALLOC_SVELTE still maps to
  Malloc_not_svelte (`soong_config.mk:141`).
- Unread BoardConfig vars (harmless): BOARD_HAS_MTK_HARDWARE,
  BOARD_USES_MTK_HARDWARE, BOARD_HAVE_BLUETOOTH_MTK,
  BOARD_BLUETOOTH_DOES_NOT_USE_RFKILL, USE_OPENGL_RENDERER,
  TARGET_KERNEL_HEADER_ARCH (lead's), BOARD_RAMDISK_OFFSET /
  BOARD_KERNEL_TAGS_OFFSET (used inside BOARD_MKBOOTIMG_ARGS).
- ueventd: device rules in `/vendor/ueventd.rc` are read after the system
  file and win; old-format lines are still accepted.

## Kernel-facing (3.18 config `~/w/kout-repro-a64/.work/.config`)
- eBPF: BPF_SYSCALL off is fine. `getBpfSupportLevel()` returns NONE for
  kernel < 4.9 with first_api_level 23
  (`system/bpf/libbpf_android/BpfUtils.cpp:133-157`); bpfloader exits
  (`bpfloader/BpfLoader.cpp:83`), netd runs without BPF
  (`TrafficController.cpp:172`), traffic stats use xt_qtaguid
  (`com_android_server_net_NetworkStatsService.cpp:41-42`;
  CONFIG_NETFILTER_XT_MATCH_QTAGUID=y). Do not set `ro.kernel.ebpf.supported`.
- memfd vs ashmem: libcutils uses memfd only with `sys.use_memfd=true`
  (`libcutils/ashmem-dev.cpp:66-98`), default false; ASHMEM=y. No change.
- binderfs: absent; init.rc's binderfs mount fails harmlessly
  (`rootdir/init.rc:175-189`), /dev/binder, hwbinder, vndbinder come from
  CONFIG_ANDROID_BINDER_DEVICES and ueventd.rc.
- mmap entropy: init is 32-bit, so SetMmapRndBits needs 16 compat bits
  (`init/security.cpp`, `__arm__` branch); kernel has
  ARCH_MMAP_RND_COMPAT_BITS_MAX=16. A failure here is LOG(FATAL) in PID 1.
- cgroups: cpuset (CONFIG_CPUSETS off), schedtune, uclamp, freezer,
  blkio and cgroup v2 are missing. libprocessgroup warns and continues
  for each missing controller (`cgroup_map_write.cpp:385-391`); task profiles
  on them log and still return success (`task_profiles.cpp:529-559`);
  `writepid /dev/cpuset/...` lines fail silently. The cpu controller
  (/dev/cpuctl, CGROUP_SCHED + RT_GROUP_SCHED) is used only for the root
  rt_runtime write (`rootdir/init.rc:268-272`) and uclamp attributes, never
  child groups, so SCHED_FIFO for audio/SurfaceFlinger is not affected. No
  vendor cgroups.json/task_profiles.json added.
- Recommended to the kernel stream: CONFIG_CPUSETS=y (foreground/background
  placement is cpuset-based on 11; without it background apps compete with
  the foreground on all 4 cores); PSI backport (picked up automatically by
  lmkd, see 0005).

## LOS 16 patches in this slice
- `system/core/0001-init-also-publish-sockets-under-their-unmangled-name`:
  not needed, already in $T (`system/core/init/service_utils.cpp:165-192`).
- No other LOS 16 patch touches init, fs_mgr, sepolicy or lmkd. Not in the
  lead's lineage-18.1 set and outside this slice (not checked here):
  bionic 0001, frameworks/opt/telephony 0002, hardware/interfaces 0004
  (gnss NMEA) and 0010 (AP iface from ro.vendor.wifi.sap.interface; system.prop
  still sets that prop), FMRadio 0004, Dialer 0002/0006, vendor/mediatek
  0001-0005.

## Not verified / risks
- Nothing built: host_init_verifier, checkvintf and sepolicy compile run
  only in the lead's build. The manifest XML is well-formed.
- Every hwbinder entry in manifest.xml needs a running service, otherwise
  its clients block. If a HAL service dies at boot (camera provider and
  keymaster with stock blobs are the likeliest), remove its entry rather
  than debug a hang.
- Off-mode charging: whether this LK passes `androidboot.mode=charger` for
  KPOC is unknown; if not, `on charger` never runs (was the same on Pie).
- Recovery (separate recovery.img) was not reviewed beyond keeping
  `recovery/root/fstab.mt6735`.
- `device_config put activity_manager max_cached_processes 16` persists in
  the settings DB; if the lead does not want that, drop the line in
  ct07-lowram.rc (the default is 32).
- The libhidl patch changes behaviour for every non-enforced device on the
  tree (the Meizu ports too): no more 1 s grace for late, undeclared HAL
  servers.
