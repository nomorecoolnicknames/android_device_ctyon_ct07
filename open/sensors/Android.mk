LOCAL_PATH := $(call my-dir)

ifneq ($(filter sensors,$(CT07_OPEN_PARTS)),)

include $(CLEAR_VARS)
LOCAL_MODULE := sensors.mt6737t
LOCAL_MODULE_TAGS := optional
LOCAL_MULTILIB := 32
LOCAL_MODULE_PATH := $(TARGET_OUT_SHARED_LIBRARIES)/hw
LOCAL_SRC_FILES := sensors.c
LOCAL_SHARED_LIBRARIES := liblog libcutils
LOCAL_CFLAGS := -Wall -Wno-unused-parameter
include $(BUILD_SHARED_LIBRARY)

endif
