/*
 * HAL 3.2 static metadata forwarders for CT07's SP0A09 / SP0A09S sensors.
 *
 * Android 13 CameraService dropped Camera HAL 1.0 (device@1.0) and only
 * enumerates HIDL device@3.x. Stock camera.mt6737t.so supports HAL 3.2 when
 * debug.camera.force_device=3 is set, but libcam.halsensor.so and
 * libcam.metadataprovider.so only ship static metadata tables for MediaTek's
 * reference sensors (OV2680, GC2355, IMX219, IMX135, GC0310) and not for
 * CT07's SP0A09 / SP0A09S modules.
 *
 * Forward SP0A09_MIPI_RAW (rear) -> OV2680_MIPI_RAW and
 * SP0A09S_MIPI_RAW (front) -> GC2355_MIPI_RAW via dlsym.
 */
#include <dlfcn.h>
#include <stddef.h>

typedef int (*ct07_static_meta_fn)(void *, void *);

static int ct07_forward_static_meta(const char *target, void *metadata, void *info)
{
    ct07_static_meta_fn fn = (ct07_static_meta_fn)dlsym(RTLD_DEFAULT, target);
    if (!fn) {
        void *h = dlopen("libcam.metadataprovider.so", RTLD_NOW | RTLD_GLOBAL);
        if (h)
            fn = (ct07_static_meta_fn)dlsym(h, target);
    }
    if (!fn) {
        void *h = dlopen("libcam.halsensor.so", RTLD_NOW | RTLD_GLOBAL);
        if (h)
            fn = (ct07_static_meta_fn)dlsym(h, target);
    }
    return fn ? fn(metadata, info) : 0;
}

#define CT07_FWD_SENSOR(SRC, DST, CAT)                                                   \
    int constructCustStaticMetadata_DEVICE_##CAT##_SENSOR_DRVNAME_##SRC(                 \
            void *metadata, void *info)                                                  \
    {                                                                                    \
        return ct07_forward_static_meta(                                                 \
                "constructCustStaticMetadata_DEVICE_" #CAT "_SENSOR_DRVNAME_" #DST,      \
                metadata, info);                                                         \
    }

#define CT07_FWD_ALL_CATS(SRC, DST)            \
    CT07_FWD_SENSOR(SRC, DST, CAMERA)          \
    CT07_FWD_SENSOR(SRC, DST, LENS)            \
    CT07_FWD_SENSOR(SRC, DST, SENSOR)          \
    CT07_FWD_SENSOR(SRC, DST, TUNING_3A)       \
    CT07_FWD_SENSOR(SRC, DST, FLASHLIGHT)      \
    CT07_FWD_SENSOR(SRC, DST, SCALER)          \
    CT07_FWD_SENSOR(SRC, DST, FEATURE)         \
    CT07_FWD_SENSOR(SRC, DST, REQUEST)

CT07_FWD_ALL_CATS(SP0A09_MIPI_RAW, OV2680_MIPI_RAW)
CT07_FWD_ALL_CATS(SP0A09S_MIPI_RAW, GC2355_MIPI_RAW)
