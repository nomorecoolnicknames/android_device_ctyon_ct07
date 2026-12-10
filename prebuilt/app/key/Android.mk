LOCAL_PATH := $(call my-dir)

# NotPipe (https://github.com/gohoski/notPipe, 0.3.0): keypad YouTube client
# over Invidious/Piped instances; KeyMagisk goes in only with
# CT07_WITH_MAGISK=true (it needs the Magisk boot).
#
# Key apps by karpfish2 (https://github.com/karpfish2/ct07, APKs from apk/ of
# commit "KeyPhoto: добавить фоторедактор и APK в общий набор", 08.12.2026):
# keypad apps made for the CT07 screen, also shipped in his LineageOS 14.1.
#
# The APKs are installed byte for byte (LOCAL_REPLACE_PREBUILT_APK_INSTALLED):
# they carry v2 signatures, and the usual zipalign and .so uncompress step for
# PRESIGNED APKs would break them. Kept with their own key, so the author's
# updates install over them. They go to /system/app, not priv-app: the one
# privileged permission they ask for (WRITE_SECURE_SETTINGS) only matters on
# the stock firmware (its mouse_support_list).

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

# The stock apps the Key apps replace: browser, calendar, clock, calculator,
# music, gallery, contacts, camera, recorder and the MonoLaunch home screen,
# plus the launchers MonoLaunch kept out (KeyLauncher is the home screen).
# Dialer and Messaging stay: the in-call screen and the default SMS app.
include $(CLEAR_VARS)
LOCAL_MODULE := RemoveStockApps
LOCAL_MODULE_CLASS := APPS
LOCAL_MODULE_TAGS := optional
LOCAL_OVERRIDES_PACKAGES := \
    Jelly Calendar DeskClock ExactCalculator Eleven Gallery2 Contacts Snap \
    Recorder MonoLaunch \
    Home Launcher2 Launcher3 Launcher3QuickStep Trebuchet TrebuchetQuickStep
LOCAL_UNINSTALLABLE_MODULE := true
LOCAL_CERTIFICATE := PRESIGNED
LOCAL_SRC_FILES := /dev/null
include $(BUILD_PREBUILT)

ct07_key_apps :=
