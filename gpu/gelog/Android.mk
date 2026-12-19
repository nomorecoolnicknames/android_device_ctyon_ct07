LOCAL_PATH := $(call my-dir)
include $(CLEAR_VARS)
LOCAL_MODULE := libct07_gelog
LOCAL_MODULE_TAGS := optional
LOCAL_SRC_FILES := gelog.c
LOCAL_SHARED_LIBRARIES := liblog libdl
LOCAL_CFLAGS := -Wall -Werror
LOCAL_MULTILIB := 32
include $(BUILD_SHARED_LIBRARY)
