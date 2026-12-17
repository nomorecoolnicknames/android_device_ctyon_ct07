LOCAL_PATH := $(call my-dir)

ifneq ($(filter bt,$(CT07_OPEN_PARTS)),)

# The vendor library the generic AOSP Bluetooth HAL dlopens
# (hardware/interfaces/bluetooth/1.0/default/vendor_interface.cc:31,195).
# It folds in the vendor core of the stock libbluetooth_mtk.so; the stock
# libbt-vendor.so was that library's only consumer.
include $(CLEAR_VARS)
LOCAL_MODULE := libbt-vendor
LOCAL_MODULE_TAGS := optional
LOCAL_MULTILIB := 32
LOCAL_CPP_EXTENSION := .cc
LOCAL_SRC_FILES := bt_vendor_lib.cc bt_radio.cc
LOCAL_SHARED_LIBRARIES := libcutils liblog libnvram
LOCAL_CFLAGS := -Wall -Wno-unused-parameter
include $(BUILD_SHARED_LIBRARY)

endif
