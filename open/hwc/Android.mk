LOCAL_PATH := $(call my-dir)

ifneq ($(filter hwc,$(CT07_OPEN_PARTS)),)

include $(CLEAR_VARS)
LOCAL_MODULE := hwcomposer.mt6737t
LOCAL_MODULE_TAGS := optional
LOCAL_MULTILIB := 32
LOCAL_MODULE_PATH := $(TARGET_OUT_SHARED_LIBRARIES)/hw
LOCAL_SRC_FILES := src/hwc.c
LOCAL_C_INCLUDES := $(LOCAL_PATH)/src
LOCAL_SHARED_LIBRARIES := liblog libhardware libm
LOCAL_CFLAGS := -Wall -Wextra -Wno-unused-parameter -Werror -DLOG_TAG=\"hwc-ct07\"
include $(BUILD_SHARED_LIBRARY)

endif
