LOCAL_PATH := $(call my-dir)

# Symbols the stock blobs need, wired per consumer in board/shims.mk.
include $(CLEAR_VARS)
LOCAL_MODULE := libshim_ct07
LOCAL_MODULE_TAGS := optional
LOCAL_SRC_FILES := ct07_shim.c strdup16to8.c strdup8to16.c
LOCAL_SHARED_LIBRARIES := libc libdl liblog
LOCAL_MULTILIB := 32
include $(BUILD_SHARED_LIBRARY)

# Everything the stock mtk_agpsd imports that the platform lacks: ICU 55
# ucnv_* forwarders (into libandroidicu) and SSL_ctrl.
include $(CLEAR_VARS)
LOCAL_MODULE := libshim_ct07_icu
LOCAL_MODULE_TAGS := optional
LOCAL_SRC_FILES := icu55.cpp ssl_ctrl.cpp
LOCAL_SHARED_LIBRARIES := libandroidicu libssl liblog
LOCAL_MULTILIB := 32
include $(BUILD_SHARED_LIBRARY)

# SensorManager of the Pie size for the stock camera sensor listener, which
# allocates it with the M size (sensormanager.cpp).
include $(CLEAR_VARS)
LOCAL_MODULE := libshim_ct07_sensor
LOCAL_MODULE_TAGS := optional
LOCAL_SRC_FILES := sensormanager.cpp
LOCAL_SHARED_LIBRARIES := libdl liblog libsensor libutils
LOCAL_MULTILIB := 32
include $(BUILD_SHARED_LIBRARY)

# gralloc, Mali and the audio blobs: CallStack stubs and android_memset16.
include $(CLEAR_VARS)
LOCAL_MODULE := libshim_ct07_gfx
LOCAL_MODULE_TAGS := optional
LOCAL_SRC_FILES := gfx.c callstack_r.cpp
LOCAL_SHARED_LIBRARIES := libc libutils
LOCAL_MULTILIB := 32
include $(BUILD_SHARED_LIBRARY)

# Old signatures of libui and libgui (ui_r.cpp) + HAL3 camera static metadata (cam_meta.c).
include $(CLEAR_VARS)
LOCAL_MODULE := libshim_ct07_ui
LOCAL_MODULE_TAGS := optional
LOCAL_SRC_FILES := ui_r.cpp cam_meta.c
LOCAL_SHARED_LIBRARIES := libui libgui libbinder libutils liblog libdl
LOCAL_MULTILIB := 32
include $(BUILD_SHARED_LIBRARY)

# android_fork_execvp_ext for md_ctrl and resize_ext4 (exec_r.cpp).
include $(CLEAR_VARS)
LOCAL_MODULE := libshim_ct07_exec
LOCAL_MODULE_TAGS := optional
LOCAL_SRC_FILES := exec_r.cpp
LOCAL_SHARED_LIBRARIES := liblogwrap liblog
LOCAL_MULTILIB := 32
include $(BUILD_SHARED_LIBRARY)

# android::Region with the M/N layout, only for libGLES_mali.so (region_n.cpp).
include $(CLEAR_VARS)
LOCAL_MODULE := libshim_ct07_region
LOCAL_MODULE_TAGS := optional
LOCAL_SRC_FILES := region_n.cpp
LOCAL_SHARED_LIBRARIES := liblog
LOCAL_HEADER_LIBRARIES := libutils_headers liblog_headers
LOCAL_CFLAGS := -fvisibility=hidden
LOCAL_MULTILIB := 32
include $(BUILD_SHARED_LIBRARY)

# Thread::rux for libcam.client.so: Thread::run with a null name (thread_r.cpp).
include $(CLEAR_VARS)
LOCAL_MODULE := libshim_ct07_thread
LOCAL_MODULE_TAGS := optional
LOCAL_SRC_FILES := thread_r.cpp
LOCAL_SHARED_LIBRARIES := libutils
LOCAL_MULTILIB := 32
include $(BUILD_SHARED_LIBRARY)

# pthread_mutex_destrox for libmnl.so: a second destroy returns EBUSY as on
# Android 6 instead of aborting (mutex.c, patches/blobs/mnl_mutex.py).
include $(CLEAR_VARS)
LOCAL_MODULE := libshim_ct07_mutex
LOCAL_MODULE_TAGS := optional
LOCAL_SRC_FILES := mutex.c
LOCAL_MULTILIB := 32
include $(BUILD_SHARED_LIBRARY)
