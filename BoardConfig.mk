# Ctyon CT07 (Bird bd6737t_35g_a_m0): MT6737T, 512 MB RAM, 4 GB eMMC,
# 240x320 SPI panel, no touchscreen. Non-Treble: the stock Android 6.0 blobs
# stay in /system, /vendor is /system/vendor.

DEVICE_PATH := device/bird/ct07

include vendor/lineage/config/BoardConfigLineage.mk

# Architecture: 32-bit userspace on Cortex-A53, under a 64-bit (arm64) kernel.
TARGET_ARCH := arm
TARGET_ARCH_VARIANT := armv8-a
TARGET_CPU_ABI := armeabi-v7a
TARGET_CPU_ABI2 := armeabi
TARGET_CPU_VARIANT := cortex-a53

# The arm64 kernel speaks only the 64-bit binder ABI, to 32-bit processes too.
TARGET_USES_64_BIT_BINDER := true

# Platform
TARGET_BOARD_PLATFORM := mt6737t
TARGET_BOOTLOADER_BOARD_NAME := mt6735
TARGET_NO_BOOTLOADER := true
TARGET_NO_RADIOIMAGE := true
BOARD_HAS_MTK_HARDWARE := true
BOARD_USES_MTK_HARDWARE := true
MTK_HARDWARE := true

# Boot image: load addresses of the stock boot image.
BOARD_KERNEL_BASE := 0x40000000
BOARD_KERNEL_PAGESIZE := 2048
BOARD_RAMDISK_OFFSET := 0x04000000
BOARD_KERNEL_TAGS_OFFSET := 0x0e000000
BOARD_MKBOOTIMG_ARGS := \
    --ramdisk_offset $(BOARD_RAMDISK_OFFSET) \
    --tags_offset $(BOARD_KERNEL_TAGS_OFFSET) \
    --kernel_offset 0x00080000 \
    --board 6121SO_P3
# ramoops.pmsg_size=0: no room for the user space log in the RAM that
# survives a reboot, so logcat (typed text, numbers) is not kept across it.
# The stock LK passes only the first 99 characters of the boot image
# cmdline (this line plus the buildvariant= the build appends) to the
# kernel, so everything that matters has to fit in them. LK adds
# androidboot.hardware=mt6735 itself.
# bootopt: the third field tells LK the kernel is 64-bit (64N2) and is
# loaded at BASE + 0x80000.
BOARD_KERNEL_CMDLINE := bootopt=64S3,32N2,64N2 androidboot.selinux=permissive log_buf_len=1M ramoops.pmsg_size=0
BOARD_KERNEL_IMAGE_NAME := Image.gz-dtb
TARGET_KERNEL_ARCH := arm
TARGET_KERNEL_HEADER_ARCH := arm

# Kernel: arm64 Image.gz with the appended CT07 DTB (branch ct07-go-ambient:
# ct07-go-arm64 + ambient capabilities, which Android 11 init needs, + chglim), built from
# https://github.com/nomorecoolnicknames/android_kernel_ctyon_ct07
TARGET_PREBUILT_KERNEL := $(DEVICE_PATH)/prebuilt/kernel
# Sources only for the UAPI headers (vendor/lineage generated_kernel_includes).
TARGET_KERNEL_SOURCE := kernel/bird/ct07
TARGET_FORCE_PREBUILT_KERNEL := true
TARGET_KERNEL_CONFIG := ct07_go_defconfig
TARGET_KERNEL_VERSION := 3.18

# Partitions (stock GPT)
BOARD_BOOTIMAGE_PARTITION_SIZE := 16777216
BOARD_RECOVERYIMAGE_PARTITION_SIZE := 16777216
BOARD_SYSTEMIMAGE_PARTITION_SIZE := 1291845632
BOARD_CACHEIMAGE_PARTITION_SIZE := 419430400
BOARD_FLASH_BLOCK_SIZE := 131072
TARGET_USERIMAGES_USE_EXT4 := true
BOARD_CACHEIMAGE_FILE_SYSTEM_TYPE := ext4
BOARD_SYSTEMIMAGE_FILE_SYSTEM_TYPE := ext4
AB_OTA_UPDATER := false
TARGET_COPY_OUT_VENDOR := system/vendor
TARGET_COPY_OUT_SYSTEM_EXT := system/system_ext
TARGET_COPY_OUT_PRODUCT := system/product

# Mount points of fstab.mt6735 entries. On Android 11 the root is the
# read-only system image, so init cannot create them at boot.
BOARD_ROOT_EXTRA_FOLDERS := protect_f protect_s nvdata

# Recovery
TARGET_RECOVERY_FSTAB := $(DEVICE_PATH)/rootdir/recovery.fstab
TARGET_RECOVERY_PIXEL_FORMAT := RGB_565
TARGET_SCREEN_WIDTH := 240
TARGET_SCREEN_HEIGHT := 320

# TWRP for this board reports bd6737t_35g_a_m0.
TARGET_OTA_ASSERT_DEVICE := ct07,bd6737t_35g_a_m0

# releasetools.py: the OTA wipes /data/dalvik-cache.
TARGET_RELEASETOOLS_EXTENSIONS := $(DEVICE_PATH)

# +=: go_defaults_512.mk and go_defaults_common.mk add their prop files
# (heap sizes, lmkd, pm.dexopt.shared) to TARGET_SYSTEM_PROP on Android 11,
# and the product makefiles are read before this file.
TARGET_SYSTEM_PROP += $(DEVICE_PATH)/system.prop

# SELinux: labels for the MediaTek GPU nodes (mali0, /proc/ged)
BOARD_VENDOR_SEPOLICY_DIRS += $(DEVICE_PATH)/sepolicy

# SELinux: the M-era MTK rules violate neverallows; runtime is permissive.
# Without a split policy the build compiles one monolithic /sepolicy into
# the system root (system/sepolicy/Android.mk) and BOARD_SEPOLICY_DIRS go
# into it as vendor policy.
SELINUX_IGNORE_NEVERALLOWS := true

# Selective dexpreopt: keep priv-app DEX compressed inside APKs to save
# ~100 MiB in CT07's 1232 MiB /system partition, strip odex debug info,
# and preopt core UI apps (PRODUCT_DEXPREOPT_SPEED_APPS in lineage_ct07.mk)
# while defaulting everything else to verify.
WITH_DEXPREOPT := true
WITH_DEXPREOPT_BOOT_IMG_AND_SYSTEM_SERVER_ONLY := false
WITH_DEXPREOPT_DEBUG_INFO := false
DONT_UNCOMPRESS_PRIV_APPS_DEXS := true

# jemalloc low-memory configuration (Android Go): one arena, no thread cache
# (external/jemalloc_new/Android.bp).
MALLOC_SVELTE := true

# Wi-Fi: MT6735 CONSYS, driver state and mode through /dev/wmtWifi. AP mode
# brings up ap0 (ro.vendor.wifi.sap.interface).
BOARD_WLAN_DEVICE := MediaTek
WPA_SUPPLICANT_VERSION := VER_0_8_X
BOARD_WPA_SUPPLICANT_DRIVER := NL80211
BOARD_WPA_SUPPLICANT_PRIVATE_LIB := lib_driver_cmd_mt66xx
BOARD_HOSTAPD_DRIVER := NL80211
BOARD_HOSTAPD_PRIVATE_LIB := lib_driver_cmd_mt66xx
WIFI_DRIVER_STATE_CTRL_PARAM := /dev/wmtWifi
WIFI_DRIVER_STATE_ON := 1
WIFI_DRIVER_STATE_OFF := 0
WIFI_DRIVER_FW_PATH_PARAM := /dev/wmtWifi
WIFI_DRIVER_FW_PATH_STA := STA
WIFI_DRIVER_FW_PATH_AP := AP
WIFI_DRIVER_FW_PATH_P2P := P2P

# Bluetooth
BOARD_HAVE_BLUETOOTH := true
BOARD_HAVE_BLUETOOTH_MTK := true
BOARD_BLUETOOTH_DOES_NOT_USE_RFKILL := true

# Graphics: Mali-T720 blobs, HWC 1.x through composer@2.1 (hwc2on1adapter).
NUM_FRAMEBUFFER_SURFACE_BUFFERS := 3
TARGET_RUNNING_WITHOUT_SYNC_FRAMEWORK := false
USE_OPENGL_RENDERER := true

# Optional open GPU stack: Mesa 20.3.4 Panfrost + libpanfrost_kbase over
# /dev/mali0, off by default so the stock libGLES_mali.so stays selected.
# Build with: CT07_PANFROST=true mka bacon
CT07_PANFROST ?= false
ifeq ($(CT07_PANFROST),true)
BOARD_GPU_DRIVERS := panfrost
endif

# RIL: rild from vendor/mediatek, libril from ril/.
BOARD_PROVIDES_LIBRIL := true
TARGET_SPECIFIC_HEADER_PATH := vendor/mediatek/include

# VINTF
DEVICE_MANIFEST_FILE := $(DEVICE_PATH)/manifest.xml

# Shims for symbols the stock Android 6.0 blobs import (shims/,
# vendor/mediatek/symbols; libsensor: SensorManager moved out of libgui).
TARGET_LD_SHIM_LIBS := \
    /system/lib/hw/gralloc.mt6737t.so|/system/lib/libshim_ct07_gfx.so \
    /system/lib/egl/libGLES_mali.so|/system/lib/libshim_ct07_gfx.so \
    /system/lib/egl/libGLES_mali.so|/system/lib/libshim_ct07_region.so \
    /system/lib/libmnl.so|/system/lib/libshim_ct07_mutex.so \
    /system/lib/libcam.client.so|/system/lib/libshim_ct07_thread.so \
    /system/lib/libcam.camadapter.so|/system/lib/libshim_ct07_thread.so \
    /system/lib/libcam.camnode.so|/system/lib/libshim_ct07_thread.so \
    /system/lib/libcam.sdkclient.so|/system/lib/libshim_ct07_thread.so \
    /system/lib/libcam.utils.sensorlistener.so|/system/lib/libshim_ct07_thread.so \
    /system/lib/libcam3_app.so|/system/lib/libshim_ct07_thread.so \
    /system/lib/libcam3_hwnode.so|/system/lib/libshim_ct07_thread.so \
    /system/lib/libcam3_hwpipeline.so|/system/lib/libshim_ct07_thread.so \
    /system/lib/libcam3_utils.so|/system/lib/libshim_ct07_thread.so \
    /system/lib/libcam_utils.so|/system/lib/libshim_ct07_gfx.so \
    /system/lib/libaudiocomponentengine.so|/system/lib/libshim_ct07_gfx.so \
    /system/lib/hw/hwcomposer.mt6737t.so|/system/lib/libshim_ct07_ui.so \
    /system/lib/libui_ext.so|/system/lib/libshim_ct07_ui.so \
    /system/lib/libgui_ext.so|/system/lib/libshim_ct07_ui.so \
    /system/lib/libMtkOmxVdecEx.so|/system/lib/libshim_ct07_ui.so \
    /system/lib/libcam_utils.so|/system/lib/libshim_ct07_ui.so \
    /system/lib/libcam_utils.so|/system/lib/libinput.so \
    /system/lib/libcam.camnode.so|/system/lib/libshim_ct07_ui.so \
    /system/lib/libcam.client.so|/system/lib/libshim_ct07_ui.so \
    /system/lib/libmmsdkservice.feature.so|/system/lib/libshim_ct07_ui.so \
    /system/bin/md_ctrl|/system/lib/libshim_ct07_exec.so \
    /system/bin/resize_ext4|/system/lib/libshim_ct07_exec.so \
    /system/lib/librilmtk.so|/system/lib/libshim_ct07.so \
    /system/lib/librpcril.so|/system/lib/libshim_ct07.so \
    /system/lib/libmal_rilproxy.so|/system/lib/libshim_ct07.so \
    /system/bin/nvram_agent_binder|/system/lib/libshim_ct07.so \
    /system/lib/libvcodecdrv.so|/system/lib/libshim_ct07.so \
    /system/lib/libMtkOmxVdecEx.so|/system/lib/libshim_ct07.so \
    /system/lib/libmtkjpeg.so|/system/lib/libshim_ct07.so \
    /system/vendor/lib/hw/audio.primary.mt6737t.so|/system/lib/libshim_ct07.so \
    /system/lib/libradioservice.so|/system/lib/libshim_ct07.so \
    /system/bin/mtk_agpsd|/system/lib/libshim_ct07_icu.so \
    /system/lib/libgui_ext.so|/system/vendor/lib/libmtkshim_gui.so \
    /system/lib/libMtkOmxVdecEx.so|/system/vendor/lib/libmtkshim_gui.so \
    /system/lib/libMtkOmxVenc.so|/system/vendor/lib/libmtkshim_gui.so \
    /system/lib/libmtk_mmutils.so|/system/vendor/lib/libmtkshim_gui.so \
    /system/lib/libcam_utils.so|/system/vendor/lib/libmtkshim_gui.so \
    /system/lib/libcam.camnode.so|/system/vendor/lib/libmtkshim_gui.so \
    /system/lib/libcam.client.so|/system/vendor/lib/libmtkshim_gui.so \
    /system/lib/libmmsdkservice.feature.so|/system/vendor/lib/libmtkshim_gui.so \
    /system/lib/libmmsdkservice.feature.so|/system/vendor/lib/libmtkshim_ui.so \
    /system/lib/libcam.utils.sensorlistener.so|/system/lib/libshim_ct07_sensor.so \
    /system/lib/libcam.utils.sensorlistener.so|/system/lib/libsensor.so

-include vendor/ctyon/ct07/BoardConfigVendor.mk

# Stock M blobs: their DT_NEEDED lists are not mirrored in the prebuilt modules.
BUILD_BROKEN_PREBUILT_ELF_FILES := true
BUILD_BROKEN_ELF_PREBUILT_PRODUCT_COPY_FILES := true
BUILD_BROKEN_DUP_RULES := true
BUILD_BROKEN_VENDOR_PROPERTY_NAMESPACE := true
BUILD_BROKEN_MISSING_REQUIRED_MODULES := true

# mtk-oss generates a few tables at build time from the stock blobs.
# mtkoss-sysroot/system points at vendor/ctyon/ct07/proprietary.
MTKOSS_SYSROOT := device/bird/ct07/mtkoss-sysroot
# Only the listed components define modules (vendor/ctyon/ct07 has a prebuilt mtk-ril).
CT07_MTKOSS ?=
MTKOSS_BUILD_COMPONENTS := $(CT07_MTKOSS)
