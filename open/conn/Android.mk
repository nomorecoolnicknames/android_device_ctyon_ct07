LOCAL_PATH := $(call my-dir)

ifneq ($(filter conn,$(CT07_OPEN_PARTS)),)

include $(CLEAR_VARS)
LOCAL_MODULE := wmt_loader
LOCAL_MODULE_TAGS := optional
LOCAL_MULTILIB := 32
LOCAL_SRC_FILES := src/wmt_loader.c
LOCAL_SHARED_LIBRARIES := liblog libcutils
LOCAL_CFLAGS := -Wall -Wno-unused-parameter
include $(BUILD_EXECUTABLE)

include $(CLEAR_VARS)
LOCAL_MODULE := 6620_launcher
LOCAL_MODULE_TAGS := optional
LOCAL_MULTILIB := 32
LOCAL_SRC_FILES := src/launcher.c
LOCAL_SHARED_LIBRARIES := liblog libcutils
LOCAL_CFLAGS := -Wall -Wno-unused-parameter
include $(BUILD_EXECUTABLE)

endif
