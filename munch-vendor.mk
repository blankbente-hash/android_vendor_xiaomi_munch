# SPDX-License-Identifier: Apache-2.0
# Build matching HALs from the Android 16 source tree + staged munch modem/camera/HAL prebuilts.
$(call inherit-product, device/xiaomi/munch/graphics/product.mk)

PRODUCT_PACKAGES += \
    com.android.hardware.keymint.rust_nonsecure \
    com.android.hardware.gatekeeper.nonsecure \
    com.android.hardware.memtrack \
    com.android.hardware.thermal \
    com.android.hardware.audio \
    android.hardware.health-service.example \
    android.hardware.health-service.example_recovery \
    android.hardware.power-service.example \
    android.hardware.power.stats-service.example \
    android.hardware.drm-service.clearkey \
    android.hardware.lights-service.example \
    rfs_mdm_mpss_hlos_symlink \
    rfs_mdm_mpss_ramdumps_symlink \
    rfs_mdm_mpss_readonly_firmware_symlink \
    rfs_mdm_mpss_readonly_vendor_firmware_symlink \
    rfs_mdm_mpss_readwrite_symlink \
    rfs_mdm_mpss_shared_symlink \
    rfs_msm_mpss_hlos_symlink \
    rfs_msm_mpss_ramdumps_symlink \
    rfs_msm_mpss_readonly_firmware_symlink \
    rfs_msm_mpss_readonly_vendor_firmware_symlink \
    rfs_msm_mpss_readwrite_symlink \
    rfs_msm_mpss_shared_symlink

PRODUCT_VENDOR_PROPERTIES += media.c2.hal.selection=aidl
PRODUCT_COPY_FILES += \
    device/linaro/dragonboard/shared/utils/set_udc.sh:$(TARGET_COPY_OUT_VENDOR)/bin/set_udc.sh \
    device/linaro/dragonboard/etc/audio_policy_configuration.xml:$(TARGET_COPY_OUT_VENDOR)/etc/audio_policy_configuration.xml \
    hardware/interfaces/audio/aidl/default/audio_effects_config.xml:$(TARGET_COPY_OUT_VENDOR)/etc/audio_effects_config.xml \
    device/linaro/dragonboard/etc/media_codecs.xml:$(TARGET_COPY_OUT_VENDOR)/etc/media_codecs.xml \
    frameworks/av/media/libstagefright/data/media_codecs_google_video.xml:$(TARGET_COPY_OUT_VENDOR)/etc/media_codecs_google_video.xml \
    frameworks/av/media/libstagefright/data/media_codecs_google_audio.xml:$(TARGET_COPY_OUT_VENDOR)/etc/media_codecs_google_audio.xml

$(foreach conf,bluetooth_audio_policy_configuration_7_0 r_submix_audio_policy_configuration usb_audio_policy_configuration default_volume_tables audio_policy_volumes, \
    $(eval PRODUCT_COPY_FILES += frameworks/av/services/audiopolicy/config/$(conf).xml:$(TARGET_COPY_OUT_VENDOR)/etc/$(conf).xml))

include vendor/xiaomi/munch/firmware.mk
include vendor/xiaomi/munch/proprietary-blobs.mk
