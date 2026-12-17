LOCAL_PATH := $(call my-dir)

ifneq ($(filter nvram,$(CT07_OPEN_PARTS)),)

include $(CLEAR_VARS)
LOCAL_MODULE := libcustom_nvram
LOCAL_MODULE_TAGS := optional
LOCAL_MULTILIB := 32
LOCAL_SRC_FILES := src/libcustom_nvram/custom_nvram.c src/libcustom_nvram/extra_defaults.c src/libcustom_nvram/records.c
LOCAL_C_INCLUDES := $(LOCAL_PATH)/include
LOCAL_SHARED_LIBRARIES := liblog libcutils
LOCAL_CFLAGS := -Wall -Wno-unused-parameter
include $(BUILD_SHARED_LIBRARY)

include $(CLEAR_VARS)
LOCAL_MODULE := libnvram_sec
LOCAL_MODULE_TAGS := optional
LOCAL_MULTILIB := 32
LOCAL_SRC_FILES := src/libnvram_sec/nvram_sec.c
LOCAL_C_INCLUDES := $(LOCAL_PATH)/include
LOCAL_SHARED_LIBRARIES := liblog libcutils libcustom_nvram
LOCAL_CFLAGS := -Wall -Wno-unused-parameter
include $(BUILD_SHARED_LIBRARY)

include $(CLEAR_VARS)
LOCAL_MODULE := libnvram_platform
LOCAL_MODULE_TAGS := optional
LOCAL_MULTILIB := 32
LOCAL_SRC_FILES := src/libnvram_platform/nvram_platform.c
LOCAL_C_INCLUDES := $(LOCAL_PATH)/include
LOCAL_SHARED_LIBRARIES := liblog libcutils
LOCAL_CFLAGS := -Wall -Wno-unused-parameter
include $(BUILD_SHARED_LIBRARY)

include $(CLEAR_VARS)
LOCAL_MODULE := libnvram
LOCAL_MODULE_TAGS := optional
LOCAL_MULTILIB := 32
LOCAL_SRC_FILES := src/libnvram/nvram_core.c src/libnvram/nvram_file.c src/libnvram/nvram_misc.c
LOCAL_C_INCLUDES := $(LOCAL_PATH)/include
LOCAL_SHARED_LIBRARIES := liblog libcutils libcustom_nvram libnvram_sec libnvram_platform
LOCAL_CFLAGS := -Wall -Wno-unused-parameter
include $(BUILD_SHARED_LIBRARY)

include $(CLEAR_VARS)
LOCAL_MODULE := libnvram_daemon_callback
LOCAL_MODULE_TAGS := optional
LOCAL_MULTILIB := 32
LOCAL_SRC_FILES := src/libnvram_daemon_callback/nvram_daemon_callback.c
LOCAL_C_INCLUDES := $(LOCAL_PATH)/include
LOCAL_SHARED_LIBRARIES := liblog libcutils libnvram libcustom_nvram
LOCAL_CFLAGS := -Wall -Wno-unused-parameter
include $(BUILD_SHARED_LIBRARY)

include $(CLEAR_VARS)
LOCAL_MODULE := nvram_daemon
LOCAL_MODULE_TAGS := optional
LOCAL_MULTILIB := 32
LOCAL_SRC_FILES := src/nvram_daemon/nvram_daemon.c
LOCAL_C_INCLUDES := $(LOCAL_PATH)/include
LOCAL_SHARED_LIBRARIES := liblog libcutils libnvram libcustom_nvram libnvram_sec libnvram_platform libnvram_daemon_callback libfile_op libhwm
LOCAL_CFLAGS := -Wall -Wno-unused-parameter
include $(BUILD_EXECUTABLE)

# The NVRAM binder service and its client library (camera libraries link the
# client).  Writes to identity records are refused (re-nvram spec).
include $(CLEAR_VARS)
LOCAL_MODULE := libnvramagentclient
LOCAL_MODULE_TAGS := optional
LOCAL_MULTILIB := 32
LOCAL_SRC_FILES := src/libnvramagentclient/INvRAMAgent.cpp src/libnvramagentclient/NvRAMAgentClient.cpp
LOCAL_C_INCLUDES := $(LOCAL_PATH)/include
LOCAL_SHARED_LIBRARIES := liblog libcutils libutils libbinder libnvram
LOCAL_CPPFLAGS := -std=gnu++17 -fno-rtti -Wall
include $(BUILD_SHARED_LIBRARY)

include $(CLEAR_VARS)
LOCAL_MODULE := nvram_agent_binder
LOCAL_MODULE_TAGS := optional
LOCAL_MULTILIB := 32
LOCAL_SRC_FILES := src/nvram_agent_binder/NvRAMAgent.cpp src/nvram_agent_binder/main.cpp src/libnvramagentclient/INvRAMAgent.cpp
LOCAL_C_INCLUDES := $(LOCAL_PATH)/include
LOCAL_SHARED_LIBRARIES := liblog libcutils libutils libbinder libnvram
LOCAL_CPPFLAGS := -std=gnu++17 -fno-rtti -Wall
include $(BUILD_EXECUTABLE)

include $(CLEAR_VARS)
LOCAL_MODULE := libfile_op
LOCAL_MODULE_TAGS := optional
LOCAL_MULTILIB := 32
LOCAL_MODULE_CLASS := SHARED_LIBRARIES
LOCAL_MODULE_SUFFIX := .so
LOCAL_CHECK_ELF_FILES := false
LOCAL_STRIP_MODULE := false
LOCAL_PREBUILT_MODULE_FILE := vendor/ctyon/ct07/proprietary/lib/libfile_op.so
include $(BUILD_PREBUILT)

include $(CLEAR_VARS)
LOCAL_MODULE := libhwm
LOCAL_MODULE_TAGS := optional
LOCAL_MULTILIB := 32
LOCAL_MODULE_CLASS := SHARED_LIBRARIES
LOCAL_MODULE_SUFFIX := .so
LOCAL_CHECK_ELF_FILES := false
LOCAL_STRIP_MODULE := false
LOCAL_PREBUILT_MODULE_FILE := vendor/ctyon/ct07/proprietary/lib/libhwm.so
include $(BUILD_PREBUILT)

endif
