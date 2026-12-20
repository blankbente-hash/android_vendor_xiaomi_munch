# Acknowledgements and source boundaries

This is an independent device integration. Credit belongs to the respective
upstream projects and contributors for the components they maintain.

* The Android Open Source Project and Cuttlefish team provide the development
  HALs and [Android CI build 17174557](https://ci.android.com/builds/submitted/17174557/aosp_cf_arm64_only_phone-userdebug/latest).
  See [KeyMint](https://android.googlesource.com/platform/system/keymint/),
  [Gatekeeper](https://android.googlesource.com/platform/system/gatekeeper/)
  and [DRM Hardware Composer](https://android.googlesource.com/platform/external/drm_hwcomposer/).
* The Chromium OS authors and [minigbm contributors](https://android.googlesource.com/platform/external/minigbm/)
  provide the gralloc interfaces and buffer layouts. The compatibility source
  carries a BSD-3-Clause identifier. The [minigbm notice](LICENSES/minigbm-BSD-3-Clause.txt)
  is retained with this export.
* [Mesa](https://mesa3d.org/), Freedreno, Turnip and Linaro contributors
  provide graphics support. External development inputs include the
  [Linaro 20250929 package](https://releases.devboardsforandroid.linaro.org/vendor-packages/20250929/extract-linaro_devices-20250929.tgz)
  and an SM8x50 donor image. The [package notice](LICENSES/Mesa-package.txt)
  is provided for reference.
* PenguinOS contributors, Xiaomi and Qualcomm provide the target ROM,
  board support and associated proprietary components. These remain external.

The Apache-2.0 identifiers on the camera and logging sources refer to
[the Apache License 2.0](LICENSES/Apache-2.0.txt). Respect the notices on
individual files. No blanket relicensing of unmarked material is intended.
The ROM, APEXes, firmware, donor libraries and signing material are excluded.
Preserve upstream notices and record any new imports with a revision and path.
