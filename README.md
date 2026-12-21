# Vendor tree for POCO F4 (munch) · LineageOS 23.2 (Android 16)

This tree supplies the vendor configuration, hardware service definitions,
camera integration and SELinux policy for the unofficial POCO F4 build.
Check out `lineage-23.2-munch-6.6` at `vendor/xiaomi/munch` alongside the
[device tree](https://github.com/blankbente-hash/android_device_xiaomi_munch/tree/lineage-23.2-munch-6.6) and [Linux 6.6.144 kernel](https://github.com/blankbente-hash/android_kernel_xiaomi_sm8250/tree/lineage-23.2-munch-6.6).

**[Full LineageOS 23.2 build guide](https://github.com/blankbente-hash/android_device_xiaomi_munch/tree/lineage-23.2-munch-6.6#build-the-rom)**

## Stage private inputs

Start in the Android source root. Supply your own matching files from a source
you are authorized to use. Keep firmware, extracted binaries and keys private.

1. Place the files listed in [proprietary-blobs.mk](proprietary-blobs.mk) under
   `vendor/xiaomi/munch/proprietary/`. Preserve the source path on the left
   of each copy rule, including `bin/`, `lib64/` and `etc/`.
2. Prepare a separate firmware directory matching [firmware.mk](firmware.mk).
   It should contain the required `ath11k/`, `qca/` and `qcom/` subdirectories
   and regulatory database files. Replace the example path below.

```bash
python3 vendor/xiaomi/munch/stage-firmware.py /path/to/firmware
```

The staging script checks each firmware file against [inputs.sha256](inputs.sha256)
before copying it. During the ROM build, [fetch-mesa.sh](fetch-mesa.sh) verifies
the pinned Linaro 20250311 package and extracts the ARM64 Mesa libraries.

## Integration and credits

[munch-vendor.mk](munch-vendor.mk) selects the vendor components.
Hardware support remains experimental. The development build uses software
KeyMint and Gatekeeper. See [source credits and licenses](NOTICE.md).
