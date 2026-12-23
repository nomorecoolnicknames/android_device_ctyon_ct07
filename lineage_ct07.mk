# LineageOS 20.0 (Android 13 Go, 512 MB profile) for the Ctyon CT07.

# Override handheld_core_hardware.xml on vendor BEFORE full_base_telephony.mk
# so android.hardware.touchscreen is NOT declared (CT07 is a keypad-only phone).
PRODUCT_COPY_FILES += \
    device/bird/ct07/permissions/ct07_core_hardware.xml:system/vendor/etc/permissions/handheld_core_hardware.xml

$(call inherit-product, $(SRC_TARGET_DIR)/product/full_base_telephony.mk)

# Product-partition property overrides (/system/product/etc/build.prop is
# loaded last by Android 13 init, overriding /system/build.prop from
# go_defaults_*.prop and default_art_config.mk without duplicate-sysprop
# build errors or affecting host dex2oat):
# - ro.lmk.medium=800: spare the previous app (700) under medium pressure
# - ro.lmk.kill_heaviest_task=true: evict heavy cached apps before kswapd0
#   thrashes SystemUI and system_server
# - dalvik.vm.dex2oat-Xmx=192m: keep on-device dex2oat well below usable
#   427 MiB RAM (AOSP default is 512m)
PRODUCT_PRODUCT_PROPERTIES += \
    ro.lmk.medium=800 \
    ro.lmk.kill_heaviest_task=true \
    dalvik.vm.dex2oat-Xmx=192m

$(call inherit-product, $(SRC_TARGET_DIR)/product/go_defaults_512.mk)
$(call inherit-product, vendor/lineage/config/common_mini_phone.mk)
$(call inherit-product, device/bird/ct07/device.mk)

PRODUCT_NAME := lineage_ct07
PRODUCT_DEVICE := ct07
PRODUCT_BRAND := Ctyon
PRODUCT_MANUFACTURER := Ctyon
PRODUCT_MODEL := CT07
PRODUCT_RELEASE_NAME := ct07

PRODUCT_BUILD_PROP_OVERRIDES += \
    PRODUCT_NAME=lineage_ct07 \
    PRODUCT_DEVICE=ct07 \
    TARGET_DEVICE=ct07

# Launched with Android 6.0; no Treble.
PRODUCT_SHIPPING_API_LEVEL := 23
PRODUCT_FULL_TREBLE_OVERRIDE := false
PRODUCT_GMS_CLIENTID_BASE := android-ctyon

# Dalvik heap: go_defaults_common.prop sets 128m/256m; the rest follows the
# phone-hdpi-512 profile, except the target utilization, which stays at the
# ART default (0.5) as on Android Go. Set here, in the top product makefile,
# to win.
PRODUCT_PROPERTY_OVERRIDES += \
    dalvik.vm.heapstartsize=5m \
    dalvik.vm.heapminfree=512k \
    dalvik.vm.heapmaxfree=2m

# Default non-critical apps to verify (minimal .vdex footprint in 1232 MiB
# /system), while AOT-compiling the core interactive apps so they do not
# trigger live JIT/kswapd thrashing on 512 MB RAM.
PRODUCT_DEX_PREOPT_DEFAULT_COMPILER_FILTER := verify
PRODUCT_DEXPREOPT_SPEED_APPS += \
    SystemUI \
    Settings \
    KeyLauncher KeyPhone KeySMS KeyContacts KeyClock KeyCalendar KeyCalc \
    KeyMusic KeyGallery KeyFiles KeyRecorder KeyBrowser KeyTorch KeyGames \
    KeyCamera KeyPhoto NotPipe \
    TraditionalT9 \
    MonoLaunch
