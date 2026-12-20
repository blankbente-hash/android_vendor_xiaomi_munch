#!/usr/bin/env bash
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
cache="$here/cache"
donor="$cache/donor/files/lib64/libminigbm_gralloc_msm.so"
libcxx="$cache/rom/lib64/libc++.so"
build="$cache/abi-compat"
ndk="${ANDROID_NDK_HOME:-$HOME/Android/Sdk/ndk/27.2.12479018}"
clang="$ndk/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android34-clang++"

test -x "$clang"
test -f "$donor"
test -f "$libcxx"
mkdir -p "$build/include" "$build/lib"

# Match the platform libc++ inline namespace used by the ROM's Android 17
# mapper.  NDK headers otherwise default to __ndk1 and emit incompatible ABI
# symbols for std::optional<std::vector<uint8_t>>.
sed 's/__ndk1/__1/' \
    "$ndk/toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/include/c++/v1/__config_site" \
    > "$build/include/__config_site"
cp "$libcxx" "$build/lib/libc++.so"

"$clang" --target=aarch64-linux-android34 -std=c++17 -O2 -fPIC -fno-exceptions -fno-rtti \
    -nostdlib++ -I"$build/include" -shared "$here/abi_compat.cpp" \
    -L"$build/lib" -L"$(dirname "$donor")" -Wl,--no-as-needed \
    -Wl,--soname,libminigbm_gralloc.so -Wl,--no-undefined \
    -lminigbm_gralloc_msm -lc++ -o "$build/libminigbm_gralloc.so"

nm -D "$build/libminigbm_gralloc.so" | grep -Fq \
    '_ZNK19cros_gralloc_buffer12get_plane_fdEj'
nm -D "$build/libminigbm_gralloc.so" | grep -Fq \
    '_ZNK19cros_gralloc_buffer16get_smpte2094_50EPNSt3__18optionalINS0_6vectorIhNS0_9allocatorIhEEEEEE'
nm -D "$build/libminigbm_gralloc.so" | grep -Fq \
    '_ZN19cros_gralloc_buffer16set_smpte2094_50ERKNSt3__18optionalINS0_6vectorIhNS0_9allocatorIhEEEEEE'
readelf -d "$build/libminigbm_gralloc.so" | grep -Fq 'libminigbm_gralloc_msm.so'
echo "Built $build/libminigbm_gralloc.so"
