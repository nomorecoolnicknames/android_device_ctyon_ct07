LOCAL_PATH := $(call my-dir)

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
    KeyCamera KeyPhoto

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

ct07_key_apps :=
