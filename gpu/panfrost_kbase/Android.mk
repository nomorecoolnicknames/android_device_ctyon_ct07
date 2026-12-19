# SPDX-License-Identifier: Apache-2.0
#
# libpanfrost_kbase - Panfrost DRM ioctl shim over the CT07 kbase r7p0
# interface (BASE_UK 10.0), for the Android 11 tree.
#
# Build it from this directory in the tree (add the directory to the build,
# or copy Android.mk, include/ and src/ into a package).  The Mesa patch in
# patches/mesa/0001-panfrost-use-libpanfrost-kbase.patch makes libGLES_mesa
# and the panfrost driver call this library; apply it to external/mesa3d with
# HAVE_GALLIUM_PANFROST := true.
#
# 32-bit only: the phone runs a 32-bit Android userspace on an arm64 kernel,
# and the kbase UK ABI structures are the 32-bit compat layouts (SPEC.md
# section 1).  Mesa's own modules are vendor modules
# (external/mesa3d/Android.common.mk sets LOCAL_PROPRIETARY_MODULE := true),
# so this library is one too and installs beside them in /vendor/lib.

LOCAL_PATH := $(call my-dir)

include $(CLEAR_VARS)

LOCAL_MODULE := libpanfrost_kbase
LOCAL_MODULE_TAGS := optional
LOCAL_PROPRIETARY_MODULE := true
LOCAL_SRC_FILES := src/panfrost_kbase.c
LOCAL_C_INCLUDES := $(LOCAL_PATH)/include
# panfrost_kbase.h is included by the patched Mesa files in panfrost/lib and
# panfrost/gallium; exported so any module that links this one gets it.
LOCAL_EXPORT_C_INCLUDE_DIRS := $(LOCAL_PATH)/include
LOCAL_MULTILIB := 32
LOCAL_SHARED_LIBRARIES := liblog
LOCAL_CFLAGS := -Wall -Werror -Wno-unused-parameter

include $(BUILD_SHARED_LIBRARY)
