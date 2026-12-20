LOCAL_PATH := $(call my-dir)

# Key apps: https://github.com/karpfish2/ct07 (apk/, 08.12.2026)
# NotPipe 0.3.0: https://github.com/gohoski/notPipe
#
# Installed byte for byte: they are v2-signed, and zipalign would break that.

ct07_key_apps := \
    KeyLauncher KeyPhone KeySMS KeyContacts KeyClock KeyCalendar KeyCalc \
    KeyMusic KeyGallery KeyFiles KeyRecorder KeyBrowser KeyTorch KeyGames \
    KeyCamera KeyPhoto KeyMagisk NotPipe

define ct07-key-app
include $$(CLEAR_VARS)
LOCAL_MODULE := $(1)
LOCAL_MODULE_CLASS := APPS
LOCAL_MODULE_TAGS := optional
LOCAL_SRC_FILES := $(1).apk
LOCAL_REPLACE_PREBUILT_APK_INSTALLED := $$(LOCAL_PATH)/$(1).apk
LOCAL_MODULE_SUFFIX := $$(COMMON_ANDROID_PACKAGE_SUFFIX)
LOCAL_CERTIFICATE := PRESIGNED
LOCAL_DEX_PREOPT := false
include $$(BUILD_PREBUILT)
endef

$(foreach a,$(ct07_key_apps),$(eval $(call ct07-key-app,$(a))))

# KeyGram: Telegram client on TDLib. The APK keeps its libraries compressed,
# and /system apps do not get them extracted, so they ship next to it in
# lib/arm (unpacked from the same APK into KeyGram-lib/).
include $(CLEAR_VARS)
LOCAL_MODULE := KeyGram
LOCAL_MODULE_CLASS := APPS
LOCAL_MODULE_TAGS := optional
LOCAL_SRC_FILES := KeyGram.apk
LOCAL_REPLACE_PREBUILT_APK_INSTALLED := $(LOCAL_PATH)/KeyGram.apk
LOCAL_MODULE_SUFFIX := $(COMMON_ANDROID_PACKAGE_SUFFIX)
LOCAL_CERTIFICATE := PRESIGNED
LOCAL_DEX_PREOPT := false
LOCAL_MULTILIB := 32
LOCAL_PREBUILT_JNI_LIBS := \
    KeyGram-lib/libtdjni.so \
    KeyGram-lib/libcryptox.so \
    KeyGram-lib/libsslx.so \
    KeyGram-lib/libc++_shared.so
include $(BUILD_PREBUILT)

# KeyVPN: Xray VPN client (TUN). Its libraries are compressed in the APK too.
include $(CLEAR_VARS)
LOCAL_MODULE := KeyVPN
LOCAL_MODULE_CLASS := APPS
LOCAL_MODULE_TAGS := optional
LOCAL_SRC_FILES := KeyVPN.apk
LOCAL_REPLACE_PREBUILT_APK_INSTALLED := $(LOCAL_PATH)/KeyVPN.apk
LOCAL_MODULE_SUFFIX := $(COMMON_ANDROID_PACKAGE_SUFFIX)
LOCAL_CERTIFICATE := PRESIGNED
LOCAL_DEX_PREOPT := false
LOCAL_MULTILIB := 32
LOCAL_PREBUILT_JNI_LIBS := \
    KeyVPN-lib/libxray.so \
    KeyVPN-lib/libqr.so
include $(BUILD_PREBUILT)

# Stock apps the Key apps replace. Dialer and Messaging stay.
include $(CLEAR_VARS)
LOCAL_MODULE := RemoveStockApps
LOCAL_MODULE_CLASS := APPS
LOCAL_MODULE_TAGS := optional
LOCAL_OVERRIDES_PACKAGES := \
    Aperture Jelly Calendar Etar DeskClock ExactCalculator Eleven Gallery2 Contacts Snap \
    Recorder MonoLaunch \
    Home Launcher2 Launcher3 Launcher3QuickStep Trebuchet TrebuchetQuickStep
LOCAL_UNINSTALLABLE_MODULE := true
LOCAL_CERTIFICATE := PRESIGNED
LOCAL_SRC_FILES := /dev/null
include $(BUILD_PREBUILT)

ct07_key_apps :=
