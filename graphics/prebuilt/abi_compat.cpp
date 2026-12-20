/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Compatibility methods for the Android 17 minigbm mapper paired with the
 * Android 15 Qualcomm MSM minigbm driver.  The buffer object's first two
 * members and cros_gralloc_handle layout are unchanged between those tags.
 * Dynamic SMPTE 2094-50 metadata is unavailable in the older driver.
 */
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

struct __attribute__((packed)) cros_gralloc_handle_prefix {
    int32_t version;
    int32_t num_fds;
    int32_t num_ints;
    int32_t fds[5];
    uint32_t strides[4];
    uint32_t offsets[4];
    uint32_t sizes[4];
    uint32_t id;
    uint32_t width;
    uint32_t height;
    uint32_t format;
    uint32_t tiling;
    uint64_t format_modifier;
    uint64_t use_flags;
    uint32_t magic;
    uint32_t pixel_stride;
    int32_t droid_format;
    int64_t usage;
    uint32_t num_planes;
};

struct cros_gralloc_buffer_prefix {
    void *bo;
    cros_gralloc_handle_prefix *handle;
};

static_assert(offsetof(cros_gralloc_buffer_prefix, handle) == sizeof(void *));
static_assert(offsetof(cros_gralloc_handle_prefix, fds) == 12);
static_assert(offsetof(cros_gralloc_handle_prefix, num_planes) == 136);

extern "C" int64_t compat_get_plane_fd(void *buffer, uint32_t plane)
    __asm__("_ZNK19cros_gralloc_buffer12get_plane_fdEj");
extern "C" int64_t compat_get_plane_fd(void *buffer, uint32_t plane) {
    if (!buffer) return -EINVAL;
    auto *state = static_cast<cros_gralloc_buffer_prefix *>(buffer);
    if (!state->handle || plane >= state->handle->num_planes || plane >= 4) return -1;
    return state->handle->fds[plane];
}

using dynamic_hdr_metadata = std::optional<std::vector<uint8_t>>;

extern "C" int32_t compat_get_smpte2094_50(void *buffer, dynamic_hdr_metadata *out)
    __asm__("_ZNK19cros_gralloc_buffer16get_smpte2094_50EPNSt3__18optionalINS0_6vectorIhNS0_9allocatorIhEEEEEE");
extern "C" int32_t compat_get_smpte2094_50(void *buffer, dynamic_hdr_metadata *out) {
    (void)buffer;
    if (!out) return -EINVAL;
    *out = std::nullopt;
    return 0;
}

extern "C" int32_t compat_set_smpte2094_50(
    void *buffer, const dynamic_hdr_metadata *value)
    __asm__("_ZN19cros_gralloc_buffer16set_smpte2094_50ERKNSt3__18optionalINS0_6vectorIhNS0_9allocatorIhEEEEEE");
extern "C" int32_t compat_set_smpte2094_50(
    void *buffer, const dynamic_hdr_metadata *value) {
    (void)buffer;
    if (!value) return -EINVAL;
    return value->has_value() ? -ENOTSUP : 0;
}
