> **Android 16 branch**  Use munch-vendor.mk with the matching LineageOS device tree. The Android 17 notes below describe the earlier trial.

## Private inputs for LineageOS 23.2

Use the matching `lineage-23.2-munch-6.6` kernel and device branches.
Stage the files listed in [proprietary-blobs.mk](proprietary-blobs.mk)
under `vendor/xiaomi/munch/proprietary/` using the source paths in that file.
These local inputs include the modem and camera services, libraries and
configuration files. Run [stage-firmware.py](stage-firmware.py) with your
firmware directory to verify and stage the separate firmware inputs.
The build fetches the pinned Mesa package through [fetch-mesa.sh](fetch-mesa.sh).
Keep proprietary files and firmware out of Git.

# POCO F4 (munch) · Android 17 development vendor

This repository builds a temporary vendor layer for the [Linux 6.6 port](https://github.com/blankbente-hash/android_kernel_xiaomi_sm8250).
The V44 integration uses the existing PenguinOS partitions as read-only
inputs. Changes are staged in memory. There is no standalone vendor.img here.

## Components

| Source | Purpose |
| --- | --- |
| [path_a.py](path_a.py) | Verify development APEX payloads, adapt the manifest, service labels and product properties |
| [stage.py](graphics/prebuilt/stage.py) | Assemble Mesa, minigbm, DRM composer, Bluetooth, Wi-Fi and the camera experiment |
| [abi_compat.cpp](graphics/prebuilt/abi_compat.cpp) | Bridge specific mapper methods to the older MSM minigbm driver |
| [elfcheck.py](graphics/prebuilt/elfcheck.py) | Check shared libraries and symbols against Android and the ROM |
| [gatekeeper.cil](gatekeeper.cil) and [diagnostic.cil](graphics/diagnostic.cil) | Additional development SELinux rules |
| [camera_munch.c](graphics/camera_munch.c) | Experimental Camera3 module for the OV8856 path |
| [validate_aidl.py](graphics/prebuilt/validate_aidl.py) | Check the packed V44 images and graphics integration |

## Build with the device repository

Start with the [device assembly instructions](https://github.com/blankbente-hash/android_device_xiaomi_munch/tree/android-17).
The assembler copies [the source list](sources.txt) into a new local workspace.
Keep all external inputs there. The paths below are relative to that workspace.

* Place matching extracted ext4 images under `~/.cache/munch-caf-build/caf_build/`.
  The device scripts check the ROM files against their reference hashes.
* Under `android/ref/ci/`, supply the Android 17 composer and CF gralloc
  APEXes. The KeyMint, Gatekeeper and Wi-Fi packages can also be fetched by
  [path_a.py](path_a.py) from the pinned CI build.
* Under `android/graphics/prebuilt/cache/`, supply the Linaro archive
  `linaro.tgz`, extracted Mesa files under `lib/` and `lib64/`, the matching
  `sm8x50-super.img.gz` and its selected vendor files under `donor/files/`.
  Put extracted CF gralloc files in `cf-gralloc/` and the matching ROM's
  system C++ runtime in `rom/lib64/libc++.so`.
* Supply the GPU, wireless and regulatory files under `firmware/`.
  See [the V44 input checksums](inputs.sha256) for exact paths. Run
  `sha256sum -c /path/to/android_vendor_xiaomi_munch/inputs.sha256` from
  the staged workspace to check these inputs once populated.
  The checksums identify files and do not grant redistribution rights.

Run the device packer followed by `python3 android/graphics/prebuilt/validate_aidl.py`.
The older `validate.py` in the same directory targets a legacy image profile.

## Limits

Software KeyMint and Gatekeeper provide no hardware-backed key protection.
Use blank volatile storage only. Never sign into accounts or enter real
credentials. Audio uses a stub. Camera and wireless hardware still require
device testing. The diagnostic logger can expose private information over
USB. Keep all logs, output images, firmware and extracted files local.

See [credits and licensing](NOTICE.md). Contributions should identify their
source revisions and include the validation performed with matching inputs.
