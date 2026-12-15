LOCAL_PATH := $(call my-dir)

ifneq ($(filter modem,$(CT07_OPEN_PARTS)),)

include $(CLEAR_VARS)
LOCAL_MODULE := md_ctrl
LOCAL_MODULE_TAGS := optional
LOCAL_MULTILIB := 32
LOCAL_SRC_FILES := src/md_ctrl/md_ctrl.c
LOCAL_SHARED_LIBRARIES := liblog libcutils libshim_ct07_exec
LOCAL_CFLAGS := -Wall -Wno-unused-parameter -Wno-sign-compare
include $(BUILD_EXECUTABLE)

include $(CLEAR_VARS)
LOCAL_MODULE := muxreport
LOCAL_MODULE_TAGS := optional
LOCAL_MULTILIB := 32
LOCAL_SRC_FILES := src/muxreport/muxreport.c
LOCAL_SHARED_LIBRARIES := liblog libcutils
LOCAL_CFLAGS := -Wall -Wno-unused-parameter -Wno-sign-compare
include $(BUILD_EXECUTABLE)

include $(CLEAR_VARS)
LOCAL_MODULE := gsm0710muxd
LOCAL_MODULE_TAGS := optional
LOCAL_MULTILIB := 32
LOCAL_SRC_FILES := src/gsm0710muxd/channel.c src/gsm0710muxd/frame.c src/gsm0710muxd/loop.c src/gsm0710muxd/main.c src/gsm0710muxd/modem.c
LOCAL_SHARED_LIBRARIES := liblog
LOCAL_CFLAGS := -Wall -Wno-unused-parameter -Wno-sign-compare
include $(BUILD_EXECUTABLE)

include $(CLEAR_VARS)
LOCAL_MODULE := ccci_fsd
LOCAL_MODULE_TAGS := optional
LOCAL_MULTILIB := 32
LOCAL_SRC_FILES := src/ccci_fsd/ccci_fsd.c
LOCAL_SHARED_LIBRARIES := liblog
LOCAL_CFLAGS := -Wall -Wno-unused-parameter -Wno-sign-compare
include $(BUILD_EXECUTABLE)

include $(CLEAR_VARS)
LOCAL_MODULE := libccci_util
LOCAL_MODULE_TAGS := optional
LOCAL_MULTILIB := 32
LOCAL_SRC_FILES := src/libccci_util/ccci_util_cfg.c src/libccci_util/ccci_util_log.c src/libccci_util/ccci_util_prop.c
LOCAL_SHARED_LIBRARIES := liblog libcutils
LOCAL_CFLAGS := -Wall -Wno-unused-parameter -Wno-sign-compare
include $(BUILD_SHARED_LIBRARY)

endif

ifneq ($(filter mdinit,$(CT07_OPEN_PARTS)),)
include $(CLEAR_VARS)
LOCAL_MODULE := ccci_mdinit
LOCAL_MODULE_TAGS := optional
LOCAL_MULTILIB := 32
LOCAL_SRC_FILES := src/ccci_mdinit/ccci_mdinit.c
LOCAL_SHARED_LIBRARIES := liblog libcutils libnvram
LOCAL_CFLAGS := -Wall -Wno-unused-parameter -Wno-sign-compare
include $(BUILD_EXECUTABLE)
endif
