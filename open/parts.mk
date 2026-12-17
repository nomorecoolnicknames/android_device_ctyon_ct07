# Open replacements for stock blobs. A part that is listed is built from source
# and its blobs are left out of the image (vendor/ctyon/ct07/ct07-vendor.mk).
# Empty means an all-stock image. Enable parts one at a time when testing:
#   CT07_OPEN_PARTS="lights sensors" mka bacon
# Known parts: lights sensors conn bt modem mdinit nvram gfx hwc audio
# mdinit needs nvram. Its modem-exception paths are tested on the open side only
# (the stock daemon does not reach them in emulation): re-modem AUDIT.md.
CT07_OPEN_PARTS ?=

CT07_OPEN_lights_PACKAGES  := lights.mt6737t
CT07_OPEN_lights_FILES     := lib/hw/lights.mt6737t.so
CT07_OPEN_sensors_PACKAGES := sensors.mt6737t
CT07_OPEN_sensors_FILES    := lib/hw/sensors.mt6737t.so
CT07_OPEN_conn_PACKAGES    := wmt_loader 6620_launcher
CT07_OPEN_conn_FILES       := bin/wmt_loader bin/6620_launcher
CT07_OPEN_bt_PACKAGES      := libbt-vendor
CT07_OPEN_bt_FILES         := lib/libbt-vendor.so
CT07_OPEN_modem_PACKAGES   := md_ctrl muxreport gsm0710muxd ccci_fsd libccci_util
CT07_OPEN_modem_FILES      := bin/md_ctrl bin/muxreport bin/gsm0710muxd bin/ccci_fsd lib/libccci_util.so
CT07_OPEN_mdinit_PACKAGES  := ccci_mdinit libaed
CT07_OPEN_mdinit_FILES     := bin/ccci_mdinit lib/libaed.so
CT07_OPEN_nvram_PACKAGES   := libnvram libcustom_nvram libnvram_platform libnvram_sec libnvram_daemon_callback nvram_daemon libnvramagentclient nvram_agent_binder libfile_op libhwm
CT07_OPEN_nvram_FILES      := lib/libnvram.so lib/libcustom_nvram.so lib/libnvram_platform.so lib/libnvram_sec.so lib/libnvram_daemon_callback.so bin/nvram_daemon lib/libnvramagentclient.so bin/nvram_agent_binder lib/libfile_op.so lib/libhwm.so
CT07_OPEN_gfx_PACKAGES     := gralloc.mt6737t libion_mtk libgralloc_extra memtrack.mt6737t libui_ext libged libgpu_aux
CT07_OPEN_gfx_FILES        := lib/hw/gralloc.mt6737t.so lib/libion_mtk.so lib/libgralloc_extra.so lib/hw/memtrack.mt6737t.so lib/libui_ext.so lib/libged.so lib/libgpu_aux.so
CT07_OPEN_hwc_PACKAGES     := hwcomposer.mt6737t
CT07_OPEN_hwc_FILES        := lib/hw/hwcomposer.mt6737t.so

CT07_OPEN_audio_PACKAGES   := audio.primary.mt6737t
CT07_OPEN_audio_FILES      := lib/hw/audio.primary.mt6737t.so

# ccci_mdinit and libbt-vendor link the open libnvram.
$(foreach p,mdinit bt,$(if $(filter $(p),$(CT07_OPEN_PARTS)),$(if $(filter nvram,$(CT07_OPEN_PARTS)),,$(error CT07_OPEN_PARTS: $(p) needs nvram))))

CT07_OPEN_PACKAGES := $(foreach p,$(CT07_OPEN_PARTS),$(CT07_OPEN_$(p)_PACKAGES))
CT07_OPEN_FILES    := $(foreach p,$(CT07_OPEN_PARTS),$(CT07_OPEN_$(p)_FILES))
