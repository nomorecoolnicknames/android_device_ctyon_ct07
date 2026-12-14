LOCAL_PATH := $(call my-dir)

ifneq ($(filter gfx,$(CT07_OPEN_PARTS)),)

include $(CLEAR_VARS)
LOCAL_MODULE := gralloc.mt6737t
LOCAL_MODULE_TAGS := optional
LOCAL_MULTILIB := 32
LOCAL_MODULE_PATH := $(TARGET_OUT_SHARED_LIBRARIES)/hw
LOCAL_SRC_FILES := src/gralloc/gralloc.c
LOCAL_C_INCLUDES := $(LOCAL_PATH)/src/include
LOCAL_HEADER_LIBRARIES := libnativewindow_headers libnativebase_headers libarect_headers
LOCAL_SHARED_LIBRARIES := liblog libcutils libhardware libion_mtk libgralloc_extra
LOCAL_CFLAGS := -Wall -Wno-unused-parameter
include $(BUILD_SHARED_LIBRARY)

include $(CLEAR_VARS)
LOCAL_MODULE := libion_mtk
LOCAL_MODULE_TAGS := optional
LOCAL_MULTILIB := 32
LOCAL_SRC_FILES := src/ion_mtk/ion_mtk.c
LOCAL_C_INCLUDES := $(LOCAL_PATH)/src/include
LOCAL_HEADER_LIBRARIES := libnativewindow_headers libnativebase_headers libarect_headers
LOCAL_SHARED_LIBRARIES := liblog libcutils
LOCAL_CFLAGS := -Wall -Wno-unused-parameter
include $(BUILD_SHARED_LIBRARY)

include $(CLEAR_VARS)
LOCAL_MODULE := libgralloc_extra
LOCAL_MODULE_TAGS := optional
LOCAL_MULTILIB := 32
LOCAL_SRC_FILES := src/gralloc_extra/gralloc_extra.c
LOCAL_C_INCLUDES := $(LOCAL_PATH)/src/include
LOCAL_HEADER_LIBRARIES := libnativewindow_headers libnativebase_headers libarect_headers
LOCAL_SHARED_LIBRARIES := liblog libcutils libhardware libutils
LOCAL_CFLAGS := -Wall -Wno-unused-parameter
include $(BUILD_SHARED_LIBRARY)

include $(CLEAR_VARS)
LOCAL_MODULE := memtrack.mt6737t
LOCAL_MODULE_TAGS := optional
LOCAL_MULTILIB := 32
LOCAL_MODULE_PATH := $(TARGET_OUT_SHARED_LIBRARIES)/hw
LOCAL_SRC_FILES := src/stubs/memtrack.c
LOCAL_SHARED_LIBRARIES := liblog libhardware
LOCAL_CFLAGS := -Wall -Wno-unused-parameter
include $(BUILD_SHARED_LIBRARY)

include $(CLEAR_VARS)
LOCAL_MODULE := libui_ext
LOCAL_MODULE_TAGS := optional
LOCAL_MULTILIB := 32
LOCAL_SRC_FILES := src/stubs/ui_ext.c
LOCAL_HEADER_LIBRARIES := libnativewindow_headers libnativebase_headers libarect_headers
LOCAL_SHARED_LIBRARIES := liblog libutils libcutils
LOCAL_CFLAGS := -Wall -Wno-unused-parameter
include $(BUILD_SHARED_LIBRARY)

include $(CLEAR_VARS)
LOCAL_MODULE := libged
LOCAL_MODULE_TAGS := optional
LOCAL_MULTILIB := 32
LOCAL_SRC_FILES := src/stubs/ged.c
LOCAL_SHARED_LIBRARIES := liblog libcutils libsync libutils
LOCAL_CFLAGS := -Wall -Wno-unused-parameter
include $(BUILD_SHARED_LIBRARY)

include $(CLEAR_VARS)
LOCAL_MODULE := libgpu_aux
LOCAL_MODULE_TAGS := optional
LOCAL_MULTILIB := 32
LOCAL_SRC_FILES := src/stubs/gpu_aux.c
LOCAL_SHARED_LIBRARIES := liblog libcutils libhardware libgralloc_extra
LOCAL_CFLAGS := -Wall -Wno-unused-parameter
include $(BUILD_SHARED_LIBRARY)

endif
