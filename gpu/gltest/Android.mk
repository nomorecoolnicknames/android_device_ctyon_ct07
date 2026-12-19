LOCAL_PATH := $(call my-dir)
include $(CLEAR_VARS)
LOCAL_MODULE := ct07_gltest
LOCAL_MODULE_TAGS := optional
LOCAL_SRC_FILES := ct07_gltest.cpp
LOCAL_SHARED_LIBRARIES := libEGL libGLESv2 libnativewindow
LOCAL_CFLAGS := -Wall -Werror -Wno-unused-parameter -DGL_GLEXT_PROTOTYPES -DEGL_EGLEXT_PROTOTYPES
LOCAL_MULTILIB := 32
include $(BUILD_EXECUTABLE)
