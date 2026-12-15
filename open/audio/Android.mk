LOCAL_PATH := $(call my-dir)

ifneq ($(filter audio,$(CT07_OPEN_PARTS)),)

include $(CLEAR_VARS)

LOCAL_MODULE := audio.primary.mt6737t
LOCAL_MODULE_TAGS := optional
LOCAL_VENDOR_MODULE := false

LOCAL_SRC_FILES := \
    src/audio_hal.c \
    src/routes.c \
    src/streams.c \
    src/volume.c \
    src/speech.c

LOCAL_C_INCLUDES := \
    $(LOCAL_PATH)/src \
    $(call include-path-for, audio-utils)

# libnvram and libdl are for the speech parameter blocks: the four NVRAM
# records the blob sends over the speech port are read through
# NVM_GetFileDesc() from libnvram.so, which is dlopen()ed at the first call, so
# a phone whose vendor library is missing loses the parameters and nothing else.
LOCAL_SHARED_LIBRARIES := \
    liblog \
    libcutils \
    libtinyalsa \
    libdl

LOCAL_CFLAGS := -Wall -Wno-unused-parameter -Wno-macro-redefined
LOCAL_MULTILIB := 32
LOCAL_MODULE_RELATIVE_PATH := hw

include $(BUILD_SHARED_LIBRARY)
endif
