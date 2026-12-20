EXPECTED_LINARO_VENDOR_VERSION := 20250311
# SPDX-License-Identifier: Apache-2.0
# Android 16 mainline graphics and DRM labels.
include device/xiaomi/munch/graphics/BoardConfig.mk
BOARD_VENDOR_SEPOLICY_DIRS += device/linaro/dragonboard/sepolicy
BOARD_VENDOR_SEPOLICY_DIRS += vendor/xiaomi/munch/sepolicy
DEVICE_MANIFEST_FILE := vendor/xiaomi/munch/manifest.xml
