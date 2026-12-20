#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Android 16 AOSP Mesa only has Soong rules for other GPU targets.
# Select the five arm64 Mesa libraries and their notice from Linaro's
# matching DragonBoard distribution, without running the bundled installer.
set -euo pipefail
cd "$(dirname "$0")/../../.."
v=vendor/xiaomi/munch
source device/linaro/dragonboard/vendor-package-ver.sh vars
test "$EXPECTED_LINARO_VENDOR_VERSION" = 20250311
cache=${XDG_CACHE_HOME:-$HOME/.cache}/munch-mesa
mkdir -p "$cache"
pkg="$cache/$EXPECTED_LINARO_VENDOR_VERSION.tgz"
if [[ ! -f $pkg ]]; then
    curl -fLSs --retry 3 -o "$pkg.part" "$VND_PKG_URL"
    mv "$pkg.part" "$pkg"
fi
echo "$EXPECTED_LINARO_VENDOR_SHA  $pkg" | sha512sum -c -
path=vendor/linaro/shared/$EXPECTED_LINARO_VENDOR_VERSION/mesa_prebuilt
dest="$v/mesa/$EXPECTED_LINARO_VENDOR_VERSION"
mkdir -p "$dest"
tar -xzOf "$pkg" "extract-linaro_devices-$EXPECTED_LINARO_VENDOR_VERSION.sh" | tail -n +24 | \
    tar xzf - -C "$dest" --strip-components=5 "$path/LICENSE" "$path/Android.mk" "$path/lib64"
grep -q 'filter db845c sm8x50,' "$dest/Android.mk"
sed -i 's/filter db845c sm8x50,/filter munch,/;s/LOCAL_MULTILIB := both/LOCAL_MULTILIB := 64/;/^LOCAL_SRC_FILES_arm :=/d' "$dest/Android.mk"
test "$(find "$dest/lib64" -name '*.so' | wc -l)" = 5
