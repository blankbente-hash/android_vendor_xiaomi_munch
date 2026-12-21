// SPDX-License-Identifier: Apache-2.0
// Mainline Linux 6.6 QCOM CAMSS + OV8856 Android Camera3 HAL (camera.munch.so)
// Plugs into Android HIDL camera.provider@2.4-service_64 via ro.hardware.camera=munch.

#define _GNU_SOURCE
#include <android/log.h>
#include <camera/NdkCameraMetadataTags.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/media.h>
#include <linux/v4l2-mediabus.h>
#include <linux/v4l2-subdev.h>
#include <linux/videodev2.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define LOG_TAG "camera_munch"
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define ALOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

// --- Android libhardware / camera3 / gralloc ABI definitions (64-bit) ---

#define HAL_MODULE_INFO_SYM HMI
#define HARDWARE_MODULE_TAG 0x48574d54u
#define HARDWARE_DEVICE_TAG 0x48574454u
#define HARDWARE_HAL_API_VERSION 0x0000
#define CAMERA_MODULE_API_VERSION_2_4 0x0204
#define CAMERA_DEVICE_API_VERSION_3_2 0x0302
#define CAMERA_FACING_BACK 0
#define CAMERA_FACING_FRONT 1

#define HAL_PIXEL_FORMAT_RGBA_8888 0x1
#define HAL_PIXEL_FORMAT_RGBX_8888 0x2
#define HAL_PIXEL_FORMAT_BLOB 0x21
#define HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED 0x22
#define HAL_PIXEL_FORMAT_YCbCr_420_888 0x23

#define GRALLOC_USAGE_SW_WRITE_OFTEN 0x00000030u
#define GRALLOC_USAGE_SW_READ_NEVER 0x00000000u

#define CAMERA3_STREAM_OUTPUT 0
#define CAMERA3_BUFFER_STATUS_OK 0
#define CAMERA3_BUFFER_STATUS_ERROR 1
#define CAMERA3_MSG_ERROR 1
#define CAMERA3_MSG_SHUTTER 2
#define CAMERA3_JPEG_BLOB_ID 0x00FF

#define TORCH_MODE_STATUS_NOT_AVAILABLE 0
#define TORCH_MODE_STATUS_AVAILABLE_OFF 1
#define TORCH_MODE_STATUS_AVAILABLE_ON  2

typedef struct camera_metadata_ro_entry {
    size_t index;
    uint32_t tag;
    uint8_t type;
    size_t count;
    union {
        const uint8_t *u8;
        const int32_t *i32;
        const float *f;
        const int64_t *i64;
        const double *d;
        const void *r;
    } data;
} camera_metadata_ro_entry_t;

typedef struct native_handle {
    int version;
    int numFds;
    int numInts;
    int data[];
} native_handle_t;
typedef const native_handle_t *buffer_handle_t;

typedef struct hw_module_t hw_module_t;
typedef struct hw_device_t hw_device_t;

typedef struct hw_module_methods_t {
    int (*open)(const hw_module_t *module, const char *id, hw_device_t **device);
} hw_module_methods_t;

struct hw_module_t {
    uint32_t tag;
    uint16_t module_api_version;
    uint16_t hal_api_version;
    const char *id;
    const char *name;
    const char *author;
    hw_module_methods_t *methods;
    void *dso;
    uint64_t reserved[32 - 7];
};

struct hw_device_t {
    uint32_t tag;
    uint32_t version;
    hw_module_t *module;
    uint64_t reserved[12];
    int (*close)(hw_device_t *device);
};

typedef void camera_metadata_t;
typedef struct vendor_tag_ops {
    int (*get_tag_count)(const struct vendor_tag_ops *v);
    void (*get_all_tags)(const struct vendor_tag_ops *v, uint32_t *tag_array);
    const char *(*get_section_name)(const struct vendor_tag_ops *v, uint32_t tag);
    const char *(*get_tag_name)(const struct vendor_tag_ops *v, uint32_t tag);
    int (*get_tag_type)(const struct vendor_tag_ops *v, uint32_t tag);
    void *reserved[8];
} vendor_tag_ops_t;

typedef struct camera_info {
    int facing;
    int orientation;
    uint32_t device_version;
    const camera_metadata_t *static_camera_characteristics;
    int resource_cost;
    char **conflicting_devices;
    size_t conflicting_devices_length;
} camera_info_t;

typedef struct camera_module_callbacks {
    void (*camera_device_status_change)(const struct camera_module_callbacks *,
                                        int camera_id, int new_status);
    void (*torch_mode_status_change)(const struct camera_module_callbacks *,
                                     const char *camera_id, int new_status);
} camera_module_callbacks_t;

typedef struct camera_module {
    hw_module_t common;
    int (*get_number_of_cameras)(void);
    int (*get_camera_info)(int camera_id, camera_info_t *info);
    int (*set_callbacks)(const camera_module_callbacks_t *callbacks);
    void (*get_vendor_tag_ops)(vendor_tag_ops_t *ops);
    int (*open_legacy)(const hw_module_t *module, const char *id,
                       uint32_t halVersion, hw_device_t **device);
    int (*set_torch_mode)(const char *camera_id, bool enabled);
    int (*init)(void);
    void *reserved[5];
} camera_module_t;

typedef struct camera3_stream {
    int stream_type;
    uint32_t width;
    uint32_t height;
    int format;
    uint32_t usage;
    uint32_t max_buffers;
    void *priv;
    int data_space;
    int rotation;
    const char *physical_camera_id;
    void *reserved[6];
} camera3_stream_t;

typedef struct camera3_stream_configuration {
    uint32_t num_streams;
    camera3_stream_t **streams;
    uint32_t operation_mode;
    const camera_metadata_t *session_parameters;
} camera3_stream_configuration_t;

typedef struct camera3_stream_buffer {
    camera3_stream_t *stream;
    buffer_handle_t *buffer;
    int status;
    int acquire_fence;
    int release_fence;
} camera3_stream_buffer_t;

typedef struct camera3_capture_request {
    uint32_t frame_number;
    const camera_metadata_t *settings;
    camera3_stream_buffer_t *input_buffer;
    uint32_t num_output_buffers;
    const camera3_stream_buffer_t *output_buffers;
    uint32_t num_physcam_settings;
    const char **physcam_id;
    const camera_metadata_t **physcam_settings;
} camera3_capture_request_t;

typedef struct camera3_capture_result {
    uint32_t frame_number;
    const camera_metadata_t *result;
    uint32_t num_output_buffers;
    const camera3_stream_buffer_t *output_buffers;
    const camera3_stream_buffer_t *input_buffer;
    uint32_t partial_result;
    uint32_t num_physcam_metadata;
    const char **physcam_ids;
    const camera_metadata_t **physcam_metadata;
} camera3_capture_result_t;

typedef struct camera3_shutter_msg {
    uint32_t frame_number;
    uint64_t timestamp;
} camera3_shutter_msg_t;

typedef struct camera3_error_msg {
    uint32_t frame_number;
    camera3_stream_t *error_stream;
    int error_code;
} camera3_error_msg_t;

typedef struct camera3_notify_msg {
    int type;
    union {
        camera3_error_msg_t error;
        camera3_shutter_msg_t shutter;
        uint8_t generic[32];
    } message;
} camera3_notify_msg_t;

typedef struct camera3_callback_ops {
    void (*process_capture_result)(const struct camera3_callback_ops *,
                                   const camera3_capture_result_t *result);
    void (*notify)(const struct camera3_callback_ops *,
                   const camera3_notify_msg_t *msg);
} camera3_callback_ops_t;

typedef struct camera3_device camera3_device_t;

typedef struct camera3_device_ops {
    int (*initialize)(const camera3_device_t *, const camera3_callback_ops_t *callback_ops);
    int (*configure_streams)(const camera3_device_t *, camera3_stream_configuration_t *stream_list);
    int (*register_stream_buffers)(const camera3_device_t *, const void *buffer_set);
    const camera_metadata_t *(*construct_default_request_settings)(const camera3_device_t *, int type);
    int (*process_capture_request)(const camera3_device_t *, camera3_capture_request_t *request);
    void (*get_metadata_vendor_tag_ops)(const camera3_device_t *, vendor_tag_ops_t *ops);
    void (*dump)(const camera3_device_t *, int fd);
    int (*flush)(const camera3_device_t *);
    void *reserved[8];
} camera3_device_ops_t;

struct camera3_device {
    hw_device_t common;
    camera3_device_ops_t *ops;
    void *priv;
};

typedef struct camera3_jpeg_blob {
    uint16_t jpeg_blob_id;
    uint32_t jpeg_size;
} camera3_jpeg_blob_t;

struct android_ycbcr {
    void *y;
    void *cb;
    void *cr;
    size_t ystride;
    size_t cstride;
    size_t chroma_step;
    uint32_t reserved[8];
};

struct android_rect {
    int32_t left;
    int32_t top;
    int32_t right;
    int32_t bottom;
};

// Compile-time ABI checks verified against stock android.hardware.camera.provider@2.4
_Static_assert(__builtin_offsetof(camera_module_t, get_number_of_cameras) == 0xf8,
               "camera_module_t offset mismatch");
_Static_assert(__builtin_offsetof(camera_module_t, set_callbacks) == 0x108,
               "camera_module_t set_callbacks offset mismatch");
_Static_assert(__builtin_offsetof(camera3_device_t, ops) == 0x78,
               "camera3_device_t ops offset mismatch");
_Static_assert(__builtin_offsetof(camera3_device_ops_t, flush) == 0x38,
               "camera3_device_ops_t flush offset mismatch");

// --- Dynamic symbol bridges (libcamera_metadata.so + libui.so GraphicBufferMapper) ---

static camera_metadata_t *(*fn_alloc_meta)(size_t, size_t);
static int (*fn_add_meta)(camera_metadata_t *, uint32_t, const void *, size_t);
static int (*fn_sort_meta)(camera_metadata_t *);
static camera_metadata_t *(*fn_clone_meta)(const camera_metadata_t *);
static void (*fn_free_meta)(camera_metadata_t *);
static int (*fn_find_meta_ro)(const camera_metadata_t *, uint32_t, camera_metadata_ro_entry_t *);

static void *(*fn_gbm_get_instance)(void);
static int (*fn_gbm_lock)(void *, buffer_handle_t, uint32_t, const struct android_rect *, void **);
static int (*fn_gbm_lock_ycbcr)(void *, buffer_handle_t, uint32_t, const struct android_rect *,
                                struct android_ycbcr *);
static int (*fn_gbm_unlock)(void *, buffer_handle_t, int *);
static int (*fn_gbm_get_width)(void *, buffer_handle_t, uint64_t *);
static int (*fn_gbm_get_alloc_size)(void *, buffer_handle_t, uint64_t *);
static int (*fn_gbm_get_fourcc)(void *, buffer_handle_t, uint32_t *);
static int (*fn_gbm_get_modifier)(void *, buffer_handle_t, uint64_t *);

static bool resolve_symbols(void) {
    static bool resolved = false;
    static bool ok = false;
    if (resolved) return ok;
    resolved = true;

    void *h_meta = dlopen("libcamera_metadata.so", RTLD_NOW);
    if (!h_meta) {
        ALOGE("dlopen(libcamera_metadata.so) failed: %s", dlerror());
        h_meta = RTLD_DEFAULT;
    }
    void *h_ui = dlopen("libui.so", RTLD_NOW);
    if (!h_ui) {
        ALOGE("dlopen(libui.so) failed: %s", dlerror());
        h_ui = RTLD_DEFAULT;
    }

    fn_alloc_meta = dlsym(h_meta, "allocate_camera_metadata");
    fn_add_meta = dlsym(h_meta, "add_camera_metadata_entry");
    fn_sort_meta = dlsym(h_meta, "sort_camera_metadata");
    fn_clone_meta = dlsym(h_meta, "clone_camera_metadata");
    fn_free_meta = dlsym(h_meta, "free_camera_metadata");
    fn_find_meta_ro = dlsym(h_meta, "find_camera_metadata_ro_entry");

    fn_gbm_get_instance = dlsym(h_ui,
        "_ZN7android9SingletonINS_19GraphicBufferMapperEE11getInstanceEv");
    fn_gbm_lock = dlsym(h_ui,
        "_ZN7android19GraphicBufferMapper4lockEPK13native_handlejRKNS_4RectEPPv");
    fn_gbm_lock_ycbcr = dlsym(h_ui,
        "_ZN7android19GraphicBufferMapper9lockYCbCrEPK13native_handlejRKNS_4RectEP13android_ycbcr");
    fn_gbm_unlock = dlsym(h_ui,
        "_ZN7android19GraphicBufferMapper6unlockEPK13native_handlePNS_4base14unique_fd_implINS4_13DefaultCloserEEE");
    fn_gbm_get_width = dlsym(h_ui,
        "_ZN7android19GraphicBufferMapper8getWidthEPK13native_handlePm");
    fn_gbm_get_alloc_size = dlsym(h_ui,
        "_ZN7android19GraphicBufferMapper17getAllocationSizeEPK13native_handlePm");
    fn_gbm_get_fourcc = dlsym(h_ui,
        "_ZN7android19GraphicBufferMapper20getPixelFormatFourCCEPK13native_handlePj");
    fn_gbm_get_modifier = dlsym(h_ui,
        "_ZN7android19GraphicBufferMapper22getPixelFormatModifierEPK13native_handlePm");

    ok = fn_alloc_meta && fn_add_meta && fn_sort_meta && fn_clone_meta && fn_free_meta &&
         fn_gbm_get_instance && fn_gbm_lock && fn_gbm_lock_ycbcr && fn_gbm_unlock;
    if (!ok) {
        ALOGE("Missing symbols: meta=%p,%p,%p,%p,%p ui=%p,%p,%p,%p",
              fn_alloc_meta, fn_add_meta, fn_sort_meta, fn_clone_meta, fn_free_meta,
              fn_gbm_get_instance, fn_gbm_lock, fn_gbm_lock_ycbcr, fn_gbm_unlock);
    }
    return ok;
}

// --- Minimal self-contained baseline JPEG encoder (for HAL_PIXEL_FORMAT_BLOB) ---

static const uint8_t kStdLumaQuant[64] = {
    16,11,10,16,24,40,51,61, 12,12,14,19,26,58,60,55,
    14,13,16,24,40,57,69,56, 14,17,22,29,51,87,80,62,
    18,22,37,56,68,109,103,77, 24,35,55,64,81,104,113,92,
    49,64,78,87,103,121,120,101, 72,92,95,98,112,100,103,99
};
static const uint8_t kStdChromaQuant[64] = {
    17,18,24,47,99,99,99,99, 18,21,26,66,99,99,99,99,
    24,26,56,99,99,99,99,99, 47,66,99,99,99,99,99,99,
    99,99,99,99,99,99,99,99, 99,99,99,99,99,99,99,99,
    99,99,99,99,99,99,99,99, 99,99,99,99,99,99,99,99
};
static const uint8_t kZigZag[64] = {
     0, 1, 8,16, 9, 2, 3,10, 17,24,32,25,18,11, 4, 5,
    12,19,26,33,40,48,41,34, 27,20,13, 6, 7,14,21,28,
    35,42,49,56,57,50,43,36, 29,22,15,23,30,37,44,51,
    58,59,52,45,38,31,39,46, 53,60,61,54,47,55,62,63
};
static const uint8_t kDcLumaBits[16] = {0,1,5,1,1,1,1,1,1,0,0,0,0,0,0,0};
static const uint8_t kDcLumaVal[12] = {0,1,2,3,4,5,6,7,8,9,10,11};
static const uint8_t kDcChromaBits[16] = {0,3,1,1,1,1,1,1,1,1,1,0,0,0,0,0};
static const uint8_t kDcChromaVal[12] = {0,1,2,3,4,5,6,7,8,9,10,11};
static const uint8_t kAcLumaBits[16] = {0,2,1,3,3,2,4,3,5,5,4,4,0,0,1,125};
static const uint8_t kAcLumaVal[162] = {
    0x01,0x02,0x03,0x00,0x04,0x11,0x05,0x12,0x21,0x31,0x41,0x06,0x13,0x51,0x61,0x07,
    0x22,0x71,0x14,0x32,0x81,0x91,0xa1,0x08,0x23,0x42,0xb1,0xc1,0x15,0x52,0xd1,0xf0,
    0x24,0x33,0x62,0x72,0x82,0x09,0x0a,0x16,0x17,0x18,0x19,0x1a,0x25,0x26,0x27,0x28,
    0x29,0x2a,0x34,0x35,0x36,0x37,0x38,0x39,0x3a,0x43,0x44,0x45,0x46,0x47,0x48,0x49,
    0x4a,0x53,0x54,0x55,0x56,0x57,0x58,0x59,0x5a,0x63,0x64,0x65,0x66,0x67,0x68,0x69,
    0x6a,0x73,0x74,0x75,0x76,0x77,0x78,0x79,0x7a,0x83,0x84,0x85,0x86,0x87,0x88,0x89,
    0x8a,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99,0x9a,0xa2,0xa3,0xa4,0xa5,0xa6,0xa7,
    0xa8,0xa9,0xaa,0xb2,0xb3,0xb4,0xb5,0xb6,0xb7,0xb8,0xb9,0xba,0xc2,0xc3,0xc4,0xc5,
    0xc6,0xc7,0xc8,0xc9,0xca,0xd2,0xd3,0xd4,0xd5,0xd6,0xd7,0xd8,0xd9,0xda,0xe1,0xe2,
    0xe3,0xe4,0xe5,0xe6,0xe7,0xe8,0xe9,0xea,0xf1,0xf2,0xf3,0xf4,0xf5,0xf6,0xf7,0xf8,
    0xf9,0xfa
};
static const uint8_t kAcChromaBits[16] = {0,2,1,2,4,4,3,4,7,5,4,4,0,1,2,119};
static const uint8_t kAcChromaVal[162] = {
    0x00,0x01,0x02,0x03,0x11,0x04,0x05,0x21,0x31,0x06,0x12,0x41,0x51,0x07,0x61,0x71,
    0x13,0x22,0x32,0x81,0x08,0x14,0x42,0x91,0xa1,0xb1,0xc1,0x09,0x23,0x33,0x52,0xf0,
    0x15,0x62,0x72,0xd1,0x0a,0x16,0x24,0x34,0xe1,0x25,0xf1,0x17,0x18,0x19,0x1a,0x26,
    0x27,0x28,0x29,0x2a,0x35,0x36,0x37,0x38,0x39,0x3a,0x43,0x44,0x45,0x46,0x47,0x48,
    0x49,0x4a,0x53,0x54,0x55,0x56,0x57,0x58,0x59,0x5a,0x63,0x64,0x65,0x66,0x67,0x68,
    0x69,0x6a,0x73,0x74,0x75,0x76,0x77,0x78,0x79,0x7a,0x82,0x83,0x84,0x85,0x86,0x87,
    0x88,0x89,0x8a,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99,0x9a,0xa2,0xa3,0xa4,0xa5,
    0xa6,0xa7,0xa8,0xa9,0xaa,0xb2,0xb3,0xb4,0xb5,0xb6,0xb7,0xb8,0xb9,0xba,0xc2,0xc3,
    0xc4,0xc5,0xc6,0xc7,0xc8,0xc9,0xca,0xd2,0xd3,0xd4,0xd5,0xd6,0xd7,0xd8,0xd9,0xda,
    0xe2,0xe3,0xe4,0xe5,0xe6,0xe7,0xe8,0xe9,0xea,0xf2,0xf3,0xf4,0xf5,0xf6,0xf7,0xf8,
    0xf9,0xfa
};

struct huff_code { uint16_t code; uint8_t len; };
struct jpeg_writer {
    uint8_t *buf;
    size_t pos;
    size_t cap;
    uint32_t bitbuf;
    int bitcnt;
};

static struct huff_code g_dc_y[12], g_dc_c[12], g_ac_y[256], g_ac_c[256];
static float g_cos_lut[8][8];
static uint8_t g_gamma_lut10[1024];

static void build_huff(const uint8_t bits[16], const uint8_t *vals,
                       struct huff_code *tbl, int nvals) {
    uint16_t code = 0;
    int idx = 0;
    for (int len = 1; len <= 16; len++) {
        for (int k = 0; k < bits[len - 1] && idx < nvals; k++) {
            uint8_t sym = vals[idx++];
            tbl[sym].code = code++;
            tbl[sym].len = (uint8_t)len;
        }
        code <<= 1;
    }
}

static void init_tables(void) {
    static bool inited = false;
    if (inited) return;
    inited = true;
    build_huff(kDcLumaBits, kDcLumaVal, g_dc_y, 12);
    build_huff(kDcChromaBits, kDcChromaVal, g_dc_c, 12);
    build_huff(kAcLumaBits, kAcLumaVal, g_ac_y, 162);
    build_huff(kAcChromaBits, kAcChromaVal, g_ac_c, 162);
    for (int u = 0; u < 8; u++) {
        float cu = (u == 0) ? 0.35355339f : 0.5f;
        for (int x = 0; x < 8; x++) {
            g_cos_lut[u][x] = cu * cosf(((2.0f * x + 1.0f) * u * 3.14159265f) / 16.0f);
        }
    }
    for (int i = 0; i < 1024; i++) {
        float lin = (float)i / 1023.0f;
        // Rec.709 camera OETF with linear shadow toe: suppresses dark-room sensor
        // noise amplification (11x -> 1x near black) while keeping crisp midtones.
        float g = (lin <= 0.018f) ? (4.5f * lin) : (1.099f * powf(lin, 0.45f) - 0.099f);
        int v = (int)(g * 255.0f + 0.5f);
        g_gamma_lut10[i] = (uint8_t)(v > 255 ? 255 : (v < 0 ? 0 : v));
    }
}

static inline void jw_byte(struct jpeg_writer *jw, uint8_t b) {
    if (jw->pos < jw->cap) jw->buf[jw->pos++] = b;
}

static void jw_bits(struct jpeg_writer *jw, uint32_t code, int len) {
    jw->bitbuf = (jw->bitbuf << len) | (code & ((1u << len) - 1u));
    jw->bitcnt += len;
    while (jw->bitcnt >= 8) {
        jw->bitcnt -= 8;
        uint8_t b = (uint8_t)((jw->bitbuf >> jw->bitcnt) & 0xff);
        jw_byte(jw, b);
        if (b == 0xff) jw_byte(jw, 0x00);
    }
}

static void jw_flush(struct jpeg_writer *jw) {
    if (jw->bitcnt > 0) {
        jw_bits(jw, (1u << (8 - jw->bitcnt)) - 1u, 8 - jw->bitcnt);
    }
}

static void jw_encode_block(struct jpeg_writer *jw, const float block[64],
                            const uint8_t quant[64], const struct huff_code *dc_tbl,
                            const struct huff_code *ac_tbl, int *prev_dc) {
    float tmp[64];
    int coeff[64];
    for (int y = 0; y < 8; y++) {
        for (int u = 0; u < 8; u++) {
            float s = 0.0f;
            for (int x = 0; x < 8; x++) s += block[y * 8 + x] * g_cos_lut[u][x];
            tmp[y * 8 + u] = s;
        }
    }
    for (int u = 0; u < 8; u++) {
        for (int v = 0; v < 8; v++) {
            float s = 0.0f;
            for (int y = 0; y < 8; y++) s += tmp[y * 8 + u] * g_cos_lut[v][y];
            int q = quant[v * 8 + u];
            coeff[v * 8 + u] = (int)lrintf(s / (float)q);
        }
    }
    int dc = coeff[0];
    int diff = dc - *prev_dc;
    *prev_dc = dc;
    int absd = diff < 0 ? -diff : diff;
    int cat = 0;
    while (absd) { cat++; absd >>= 1; }
    jw_bits(jw, dc_tbl[cat].code, dc_tbl[cat].len);
    if (cat) {
        uint32_t bits = (uint32_t)(diff < 0 ? diff + (1 << cat) - 1 : diff);
        jw_bits(jw, bits, cat);
    }
    int zero_run = 0;
    for (int i = 1; i < 64; i++) {
        int val = coeff[kZigZag[i]];
        if (val == 0) {
            zero_run++;
            continue;
        }
        while (zero_run >= 16) {
            jw_bits(jw, ac_tbl[0xf0].code, ac_tbl[0xf0].len);
            zero_run -= 16;
        }
        int absv = val < 0 ? -val : val;
        int vcat = 0;
        while (absv) { vcat++; absv >>= 1; }
        uint8_t sym = (uint8_t)((zero_run << 4) | vcat);
        jw_bits(jw, ac_tbl[sym].code, ac_tbl[sym].len);
        uint32_t bits = (uint32_t)(val < 0 ? val + (1 << vcat) - 1 : val);
        jw_bits(jw, bits, vcat);
        zero_run = 0;
    }
    if (zero_run > 0) jw_bits(jw, ac_tbl[0x00].code, ac_tbl[0x00].len);
}

static size_t encode_yuv420_to_jpeg(const uint8_t *y_plane, const uint8_t *u_plane,
                                    const uint8_t *v_plane, int w, int h,
                                    uint8_t exif_ori, uint8_t *out, size_t cap) {
    struct jpeg_writer jw = { .buf = out, .pos = 0, .cap = cap };
    uint8_t qy[64], qc[64];
    for (int i = 0; i < 64; i++) {
        int vy = (kStdLumaQuant[i] * 30 + 50) / 100;
        int vc = (kStdChromaQuant[i] * 30 + 50) / 100;
        qy[i] = (uint8_t)(vy < 1 ? 1 : (vy > 255 ? 255 : vy));
        qc[i] = (uint8_t)(vc < 1 ? 1 : (vc > 255 ? 255 : vc));
    }
    // SOI + APP0 + minimal EXIF APP1 (Orientation: 6=90 CW back, 8=270 CW front)
    const uint8_t soi_app0_exif[] = {
        0xff,0xd8,
        0xff,0xe0, 0x00,0x10, 'J','F','I','F',0, 1,1, 0, 0,1, 0,1, 0,0,
        0xff,0xe1, 0x00,0x22, 'E','x','i','f',0,0,
        'M','M', 0x00,0x2a, 0x00,0x00,0x00,0x08,
        0x00,0x01,
        0x01,0x12, 0x00,0x03, 0x00,0x00,0x00,0x01, 0x00,exif_ori, 0x00,0x00,
        0x00,0x00,0x00,0x00
    };
    for (size_t i = 0; i < sizeof(soi_app0_exif); i++) jw_byte(&jw, soi_app0_exif[i]);
    // DQT Y & C
    jw_byte(&jw, 0xff); jw_byte(&jw, 0xdb); jw_byte(&jw, 0x00); jw_byte(&jw, 0x43); jw_byte(&jw, 0x00);
    for (int i = 0; i < 64; i++) jw_byte(&jw, qy[kZigZag[i]]);
    jw_byte(&jw, 0xff); jw_byte(&jw, 0xdb); jw_byte(&jw, 0x00); jw_byte(&jw, 0x43); jw_byte(&jw, 0x01);
    for (int i = 0; i < 64; i++) jw_byte(&jw, qc[kZigZag[i]]);
    // SOF0 (4:2:0)
    uint8_t sof0[] = {
        0xff,0xc0, 0x00,0x11, 8, (uint8_t)(h >> 8), (uint8_t)(h & 0xff),
        (uint8_t)(w >> 8), (uint8_t)(w & 0xff), 3,
        1, 0x22, 0,  2, 0x11, 1,  3, 0x11, 1
    };
    for (size_t i = 0; i < sizeof(sof0); i++) jw_byte(&jw, sof0[i]);
    // DHT
    const struct { uint8_t id; const uint8_t *bits; const uint8_t *vals; int n; } huffs[4] = {
        { 0x00, kDcLumaBits, kDcLumaVal, 12 },
        { 0x10, kAcLumaBits, kAcLumaVal, 162 },
        { 0x01, kDcChromaBits, kDcChromaVal, 12 },
        { 0x11, kAcChromaBits, kAcChromaVal, 162 },
    };
    for (int t = 0; t < 4; t++) {
        int len = 2 + 1 + 16 + huffs[t].n;
        jw_byte(&jw, 0xff); jw_byte(&jw, 0xc4);
        jw_byte(&jw, (uint8_t)(len >> 8)); jw_byte(&jw, (uint8_t)(len & 0xff));
        jw_byte(&jw, huffs[t].id);
        for (int i = 0; i < 16; i++) jw_byte(&jw, huffs[t].bits[i]);
        for (int i = 0; i < huffs[t].n; i++) jw_byte(&jw, huffs[t].vals[i]);
    }
    // SOS
    const uint8_t sos[] = {
        0xff,0xda, 0x00,0x0c, 3, 1,0x00, 2,0x11, 3,0x11, 0, 63, 0
    };
    for (size_t i = 0; i < sizeof(sos); i++) jw_byte(&jw, sos[i]);

    int prev_y = 0, prev_u = 0, prev_v = 0;
    int cw = w / 2, ch = h / 2;
    float blk[64];
    for (int my = 0; my < h; my += 16) {
        for (int mx = 0; mx < w; mx += 16) {
            for (int by = 0; by < 2; by++) {
                for (int bx = 0; bx < 2; bx++) {
                    for (int y = 0; y < 8; y++) {
                        int sy = my + by * 8 + y;
                        if (sy >= h) sy = h - 1;
                        for (int x = 0; x < 8; x++) {
                            int sx = mx + bx * 8 + x;
                            if (sx >= w) sx = w - 1;
                            blk[y * 8 + x] = (float)y_plane[sy * w + sx] - 128.0f;
                        }
                    }
                    jw_encode_block(&jw, blk, qy, g_dc_y, g_ac_y, &prev_y);
                }
            }
            for (int y = 0; y < 8; y++) {
                int sy = my / 2 + y;
                if (sy >= ch) sy = ch - 1;
                for (int x = 0; x < 8; x++) {
                    int sx = mx / 2 + x;
                    if (sx >= cw) sx = cw - 1;
                    blk[y * 8 + x] = (float)u_plane[sy * cw + sx] - 128.0f;
                }
            }
            jw_encode_block(&jw, blk, qc, g_dc_c, g_ac_c, &prev_u);
            for (int y = 0; y < 8; y++) {
                int sy = my / 2 + y;
                if (sy >= ch) sy = ch - 1;
                for (int x = 0; x < 8; x++) {
                    int sx = mx / 2 + x;
                    if (sx >= cw) sx = cw - 1;
                    blk[y * 8 + x] = (float)v_plane[sy * cw + sx] - 128.0f;
                }
            }
            jw_encode_block(&jw, blk, qc, g_dc_c, g_ac_c, &prev_v);
        }
    }
    jw_flush(&jw);
    jw_byte(&jw, 0xff); jw_byte(&jw, 0xd9);
    return jw.pos;
}

// --- V4L2 + Media Controller CAMSS pipeline (all 4 lenses: OV64B40, IMX596, OV8856, GC02M1) ---

#define MAX_CAMERAS 4
#define NUM_V4L2_BUFS 8

enum bayer_order {
    BAYER_GRBG = 0,
    BAYER_RGGB = 1,
    BAYER_BGGR = 2,
};

enum gain_model {
    GAIN_OV8856 = 0,
    GAIN_IMX596 = 1,
    GAIN_OV64B40 = 2,
    GAIN_GC02M1 = 3,
};

struct cam_profile {
    const char *label;
    const char *sensor_prefix;
    const char *csiphy_name;
    const char *csid_name;
    const char *vfe_name;
    const char *video_name;
    uint32_t pref_w, pref_h;
    uint32_t fallback_w, fallback_h;
    uint32_t rgb_w, rgb_h;
    uint32_t mbus_code;
    uint32_t v4l2_pixfmt;
    enum bayer_order bayer;
    enum gain_model gain;
    int facing_hal;
    uint8_t facing_meta;
    int32_t orientation;
    uint8_t exif_ori;
    int max_exp;
    int def_exp;
    int32_t active_w, active_h;
    float focal_len;
    float aperture;
    float phys_w, phys_h;
};

static const struct cam_profile kProfiles[MAX_CAMERAS] = {
    {
        .label = "OV64B40-wide",
        .sensor_prefix = "ov64b40",
        .csiphy_name = "msm_csiphy1",
        .csid_name = "msm_csid0",
        .vfe_name = "msm_vfe0_rdi0",
        .video_name = "msm_vfe0_video0",
        .pref_w = 4624, .pref_h = 3472,
        .fallback_w = 0, .fallback_h = 0,
        .rgb_w = 2312, .rgb_h = 1736,
        .mbus_code = MEDIA_BUS_FMT_SBGGR10_1X10,
        .v4l2_pixfmt = V4L2_PIX_FMT_SBGGR10P,
        .bayer = BAYER_BGGR,
        .gain = GAIN_OV64B40,
        .facing_hal = CAMERA_FACING_BACK,
        .facing_meta = ACAMERA_LENS_FACING_BACK,
        .orientation = 90,
        .exif_ori = 6,
        .max_exp = 4400,
        .def_exp = 4400,
        .active_w = 2312, .active_h = 1736,
        .focal_len = 5.42f,
        .aperture = 1.79f,
        .phys_w = 6.47f, .phys_h = 4.86f,
    },
    {
        .label = "IMX596-front",
        .sensor_prefix = "imx596",
        .csiphy_name = "msm_csiphy4",
        .csid_name = "msm_csid1",
        .vfe_name = "msm_vfe1_rdi0",
        .video_name = "msm_vfe1_video0",
        .pref_w = 2592, .pref_h = 1952,
        .fallback_w = 0, .fallback_h = 0,
        .rgb_w = 1296, .rgb_h = 976,
        .mbus_code = MEDIA_BUS_FMT_SRGGB10_1X10,
        .v4l2_pixfmt = V4L2_PIX_FMT_SRGGB10P,
        .bayer = BAYER_RGGB,
        .gain = GAIN_IMX596,
        .facing_hal = CAMERA_FACING_FRONT,
        .facing_meta = ACAMERA_LENS_FACING_FRONT,
        .orientation = 270,
        .exif_ori = 8,
        .max_exp = 6270,
        .def_exp = 6270,
        .active_w = 1280, .active_h = 960,
        .focal_len = 3.52f,
        .aperture = 2.45f,
        .phys_w = 4.15f, .phys_h = 3.12f,
    },
    {
        .label = "OV8856-ultra",
        .sensor_prefix = "ov8856",
        .csiphy_name = "msm_csiphy2",
        .csid_name = "msm_csid2",
        .vfe_name = "msm_vfe2_rdi0",
        .video_name = "msm_vfe2_video0",
        .pref_w = 3280, .pref_h = 2464,
        .fallback_w = 1640, .fallback_h = 1232,
        .rgb_w = 1640, .rgb_h = 1232,
        .mbus_code = MEDIA_BUS_FMT_SGRBG10_1X10,
        .v4l2_pixfmt = V4L2_PIX_FMT_SGRBG10P,
        .bayer = BAYER_GRBG,
        .gain = GAIN_OV8856,
        .facing_hal = CAMERA_FACING_BACK,
        .facing_meta = ACAMERA_LENS_FACING_BACK,
        .orientation = 90,
        .exif_ori = 6,
        .max_exp = 7400,
        .def_exp = 4400,
        .active_w = 1600, .active_h = 1200,
        .focal_len = 1.68f,
        .aperture = 2.2f,
        .phys_w = 3.67f, .phys_h = 2.75f,
    },
    {
        .label = "GC02M1-macro",
        .sensor_prefix = "gc02m1",
        .csiphy_name = "msm_csiphy0",
        .csid_name = "msm_csid3",
        .vfe_name = "msm_vfe3_rdi0",
        .video_name = "msm_vfe3_video0",
        .pref_w = 1600, .pref_h = 1200,
        .fallback_w = 0, .fallback_h = 0,
        .rgb_w = 1600, .rgb_h = 1200,
        .mbus_code = MEDIA_BUS_FMT_SRGGB10_1X10,
        .v4l2_pixfmt = V4L2_PIX_FMT_SRGGB10P,
        .bayer = BAYER_RGGB,
        .gain = GAIN_GC02M1,
        .facing_hal = CAMERA_FACING_BACK,
        .facing_meta = ACAMERA_LENS_FACING_BACK,
        .orientation = 90,
        .exif_ori = 6,
        .max_exp = 1252,
        .def_exp = 1252,
        .active_w = 1600, .active_h = 1200,
        .focal_len = 1.77f,
        .aperture = 2.4f,
        .phys_w = 2.80f, .phys_h = 2.10f,
    },
};

static int g_num_cameras = 0;
static const struct cam_profile *g_cam_map[MAX_CAMERAS] = { NULL };
static const struct cam_profile *g_prof_ultra = NULL;

static void discover_cameras(void) {
    static bool done = false;
    if (done) return;
    done = true;
    int fd = open("/dev/media0", O_RDWR);
    if (fd < 0) return;

    bool found[MAX_CAMERAS] = { false };
    uint32_t id = 0;
    for (;;) {
        struct media_entity_desc desc;
        memset(&desc, 0, sizeof(desc));
        desc.id = id | MEDIA_ENT_ID_FLAG_NEXT;
        if (ioctl(fd, MEDIA_IOC_ENUM_ENTITIES, &desc) < 0) break;
        id = desc.id;
        for (int i = 0; i < MAX_CAMERAS; i++) {
            size_t len = strlen(kProfiles[i].sensor_prefix);
            if (!strncmp(desc.name, kProfiles[i].sensor_prefix, len)) {
                found[i] = true;
            }
        }
    }
    close(fd);
    g_num_cameras = 0;
    g_prof_ultra = NULL;
    for (int i = 0; i < MAX_CAMERAS; i++) {
        if (found[i]) {
            g_cam_map[g_num_cameras++] = &kProfiles[i];
            if (kProfiles[i].gain == GAIN_OV8856) g_prof_ultra = &kProfiles[i];
        }
    }
    ALOGI("Discovered %d camera(s) on /dev/media0 (ov64b40=%d, imx596=%d, ov8856=%d, gc02m1=%d)",
          g_num_cameras, found[0], found[1], found[2], found[3]);
}

struct v4l2_mmap_buf {
    void *start;
    size_t length;
};

struct camss_pipe {
    const struct cam_profile *prof;
    int media_fd;
    int sensor_fd;
    int lens_fd;
    int video_fd;
    bool streaming;
    bool has_valid_rgb;
    uint32_t sensor_w;
    uint32_t sensor_h;
    uint32_t rgb_w;
    uint32_t rgb_h;
    uint32_t bytesperline;
    struct v4l2_mmap_buf bufs[NUM_V4L2_BUFS];
    uint8_t *raw_pair;
    uint16_t *bayer10;
    uint8_t *rgb24;
    uint8_t *rgb24_tmp;
    uint16_t *lsc_x;
    uint16_t *lsc_y;
    uint8_t lut_r[1024];
    uint8_t lut_g[1024];
    uint8_t lut_b[1024];
    int cur_exposure;
    int max_exposure;
    int cur_vblank;
    int cur_gain;
    int cur_dgain;
    float sw_gain;
    int ae_cooldown;
    float awb_r;
    float awb_b;
    float last_avg_g;
    uint32_t frame_idx;
    uint32_t last_grab_ms;
    // DW9800V VCM Contrast-Detection Autofocus state
    int focus_pos;
    int af_phase;          // 0=locked/idle, 1=coarse sweep, 2=fine sweep
    int af_step_idx;
    int af_wait;
    int af_fine_center;
    int af_best_pos;
    uint64_t af_best_score;
    uint64_t af_locked_score;
    int af_blur_cnt;
    uint8_t af_mode;
    uint8_t af_state;
};

// --- Lightweight 4-way persistent parallel strip executor (3 helpers + caller) ---
#define PAR_THREADS 4
typedef void (*par_fn_t)(int tid, int nthreads, void *ctx);

struct par_pool {
    pthread_mutex_t mu;
    pthread_cond_t cv_start;
    pthread_cond_t cv_done;
    pthread_t helpers[PAR_THREADS - 1];
    bool started;
    uint64_t gen;
    int done;
    par_fn_t fn;
    void *ctx;
};

static struct par_pool g_par = {
    .mu = PTHREAD_MUTEX_INITIALIZER,
    .cv_start = PTHREAD_COND_INITIALIZER,
    .cv_done = PTHREAD_COND_INITIALIZER,
    .started = false,
};

struct par_helper_arg { int tid; };
static struct par_helper_arg g_par_args[PAR_THREADS - 1];

static void *par_helper_main(void *arg) {
    int tid = ((struct par_helper_arg *)arg)->tid;
    uint64_t my_gen = 0;
    for (;;) {
        pthread_mutex_lock(&g_par.mu);
        while (g_par.gen == my_gen) pthread_cond_wait(&g_par.cv_start, &g_par.mu);
        my_gen = g_par.gen;
        par_fn_t fn = g_par.fn;
        void *ctx = g_par.ctx;
        pthread_mutex_unlock(&g_par.mu);

        if (fn) fn(tid, PAR_THREADS, ctx);

        pthread_mutex_lock(&g_par.mu);
        g_par.done++;
        if (g_par.done >= PAR_THREADS - 1) pthread_cond_signal(&g_par.cv_done);
        pthread_mutex_unlock(&g_par.mu);
    }
    return NULL;
}

static void par_run(par_fn_t fn, void *ctx) {
    pthread_mutex_lock(&g_par.mu);
    if (!g_par.started) {
        g_par.started = true;
        for (int i = 0; i < PAR_THREADS - 1; i++) {
            g_par_args[i].tid = i + 1;
            pthread_create(&g_par.helpers[i], NULL, par_helper_main, &g_par_args[i]);
        }
    }
    g_par.fn = fn;
    g_par.ctx = ctx;
    g_par.done = 0;
    g_par.gen++;
    pthread_cond_broadcast(&g_par.cv_start);
    pthread_mutex_unlock(&g_par.mu);

    fn(0, PAR_THREADS, ctx);

    pthread_mutex_lock(&g_par.mu);
    while (g_par.done < PAR_THREADS - 1) pthread_cond_wait(&g_par.cv_done, &g_par.mu);
    pthread_mutex_unlock(&g_par.mu);
}

static uint64_t monotonic_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static inline uint8_t clamp_u8(int v) {
    return (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
}

static void rebuild_color_luts(struct camss_pipe *p) {
    float gscale = 1.067f * (p->sw_gain > 1.0f ? p->sw_gain : 1.0f);
    int gg = (int)(gscale * 256.0f + 0.5f);
    int gr = (int)(gscale * p->awb_r * 256.0f + 0.5f);
    int gb = (int)(gscale * p->awb_b * 256.0f + 0.5f);
    for (int i = 0; i < 1024; i++) {
        int bl = (i > 64) ? (i - 64) : 0;
        int vg = (bl * gg) >> 8;
        int vr = (bl * gr) >> 8;
        int vb = (bl * gb) >> 8;
        if (vr > 1023) vr = 1023;
        if (vg > 1023) vg = 1023;
        if (vb > 1023) vb = 1023;
        int out_r = g_gamma_lut10[vr];
        int out_g = g_gamma_lut10[vg];
        int out_b = g_gamma_lut10[vb];
        // Gentle S-curve contrast around midpoint for richer depth & punch
        out_r = out_r + (((out_r - 128) * (255 - abs(out_r - 128))) >> 10);
        out_g = out_g + (((out_g - 128) * (255 - abs(out_g - 128))) >> 10);
        out_b = out_b + (((out_b - 128) * (255 - abs(out_b - 128))) >> 10);
        p->lut_r[i] = clamp_u8(out_r);
        p->lut_g[i] = clamp_u8(out_g);
        p->lut_b[i] = clamp_u8(out_b);
    }
}

static int find_dev_by_major_minor(uint32_t major, uint32_t minor, char *out, size_t out_sz) {
    // Probe /dev/video0..31 and /dev/v4l-subdev0..47 directly by stat() to avoid
    // requiring sysfs read or /dev directory listing under strict SELinux.
    static const struct { const char *fmt; int max; } patterns[] = {
        { "/dev/v4l-subdev%d", 48 },
        { "/dev/video%d", 32 },
    };
    for (size_t pi = 0; pi < sizeof(patterns) / sizeof(patterns[0]); pi++) {
        for (int i = 0; i < patterns[pi].max; i++) {
            char p[64];
            snprintf(p, sizeof(p), patterns[pi].fmt, i);
            struct stat st;
            if (stat(p, &st) == 0 && S_ISCHR(st.st_mode) &&
                (uint32_t)((st.st_rdev >> 8) & 0xfff) == major &&
                (uint32_t)((st.st_rdev & 0xff) | ((st.st_rdev >> 12) & 0xfff00)) == minor) {
                snprintf(out, out_sz, "%s", p);
                return 0;
            }
        }
    }
    return -1;
}

static int set_subdev_fmt(const char *devpath, uint32_t pad, uint32_t w, uint32_t h, uint32_t code) {
    int fd = open(devpath, O_RDWR);
    if (fd < 0) {
        ALOGE("open(%s) failed: %s", devpath, strerror(errno));
        return -1;
    }
    struct v4l2_subdev_format fmt;
    memset(&fmt, 0, sizeof(fmt));
    fmt.which = V4L2_SUBDEV_FORMAT_ACTIVE;
    fmt.pad = pad;
    fmt.format.width = w;
    fmt.format.height = h;
    fmt.format.code = code;
    fmt.format.field = V4L2_FIELD_NONE;
    int rc = ioctl(fd, VIDIOC_SUBDEV_S_FMT, &fmt);
    if (rc < 0) {
        ALOGE("VIDIOC_SUBDEV_S_FMT(%s pad=%u %ux%u) failed: %s", devpath, pad, w, h, strerror(errno));
    } else if (fmt.format.width != w || fmt.format.height != h) {
        ALOGW("subdev %s pad %u got %ux%u (wanted %ux%u)", devpath, pad,
              fmt.format.width, fmt.format.height, w, h);
    }
    close(fd);
    return rc;
}

static void camss_stop(struct camss_pipe *p) {
    // Close DW9800V VCM BEFORE VIDIOC_STREAMOFF turns off ov64b40's pm8008_l6 I2C pull-up
    if (p->lens_fd >= 0) { close(p->lens_fd); p->lens_fd = -1; }
    p->focus_pos = 0;
    if (p->video_fd >= 0) {
        if (p->streaming) {
            enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
            ioctl(p->video_fd, VIDIOC_STREAMOFF, &type);
            p->streaming = false;
        }
        for (int i = 0; i < NUM_V4L2_BUFS; i++) {
            if (p->bufs[i].start && p->bufs[i].start != MAP_FAILED) {
                munmap(p->bufs[i].start, p->bufs[i].length);
                p->bufs[i].start = NULL;
                p->bufs[i].length = 0;
            }
        }
        struct v4l2_requestbuffers req;
        memset(&req, 0, sizeof(req));
        req.count = 0;
        req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        req.memory = V4L2_MEMORY_MMAP;
        ioctl(p->video_fd, VIDIOC_REQBUFS, &req);
        close(p->video_fd);
        p->video_fd = -1;
    }
    if (p->sensor_fd >= 0) { close(p->sensor_fd); p->sensor_fd = -1; }
    if (p->media_fd >= 0) { close(p->media_fd); p->media_fd = -1; }
    free(p->raw_pair); p->raw_pair = NULL;
    free(p->bayer10);  p->bayer10 = NULL;
    free(p->rgb24);    p->rgb24 = NULL;
    free(p->rgb24_tmp); p->rgb24_tmp = NULL;
    free(p->lsc_x);    p->lsc_x = NULL;
    free(p->lsc_y);    p->lsc_y = NULL;
    p->has_valid_rgb = false;
}

static int camss_set_ctrl(int fd, uint32_t id, int32_t val) {
    struct v4l2_control ctrl = { .id = id, .value = val };
    return ioctl(fd, VIDIOC_S_CTRL, &ctrl);
}

static int camss_start_mode(struct camss_pipe *p, uint32_t sw, uint32_t sh) {
    const struct cam_profile *prof = p->prof;
    p->media_fd = open("/dev/media0", O_RDWR);
    if (p->media_fd < 0) {
        ALOGE("open(/dev/media0) failed: %s", strerror(errno));
        return -1;
    }

    struct media_entity_desc ent_sensor = {0}, ent_csiphy = {0}, ent_csid = {0},
                             ent_vfe = {0}, ent_video = {0}, ent_lens = {0};
    bool has_sensor = false, has_csiphy = false, has_csid = false,
         has_vfe = false, has_video = false, has_lens = false;

    uint32_t id = 0;
    size_t sp_len = strlen(prof->sensor_prefix);
    for (;;) {
        struct media_entity_desc desc;
        memset(&desc, 0, sizeof(desc));
        desc.id = id | MEDIA_ENT_ID_FLAG_NEXT;
        if (ioctl(p->media_fd, MEDIA_IOC_ENUM_ENTITIES, &desc) < 0) break;
        id = desc.id;
        if (!strncmp(desc.name, prof->sensor_prefix, sp_len)) { ent_sensor = desc; has_sensor = true; }
        else if (!strcmp(desc.name, prof->csiphy_name)) { ent_csiphy = desc; has_csiphy = true; }
        else if (!strcmp(desc.name, prof->csid_name)) { ent_csid = desc; has_csid = true; }
        else if (!strcmp(desc.name, prof->vfe_name)) { ent_vfe = desc; has_vfe = true; }
        else if (!strcmp(desc.name, prof->video_name)) { ent_video = desc; has_video = true; }
        else if (!strncmp(desc.name, "dw9807", 6)) { ent_lens = desc; has_lens = true; }
    }
    if (!has_sensor || !has_csiphy || !has_csid || !has_vfe || !has_video) {
        ALOGE("[%s] Missing CAMSS entities: sensor=%d csiphy=%d csid=%d vfe=%d video=%d",
              prof->label, has_sensor, has_csiphy, has_csid, has_vfe, has_video);
        camss_stop(p);
        return -1;
    }

    // Disable only conflicting mutable links sourced by our csiphy or csid, then enable our 2 routing links
    const uint32_t clear_ents[2] = { ent_csiphy.id, ent_csid.id };
    for (int ci = 0; ci < 2; ci++) {
        struct media_entity_desc desc;
        memset(&desc, 0, sizeof(desc));
        desc.id = clear_ents[ci];
        if (ioctl(p->media_fd, MEDIA_IOC_ENUM_ENTITIES, &desc) < 0 || desc.links == 0) continue;
        struct media_links_enum le;
        memset(&le, 0, sizeof(le));
        le.entity = desc.id;
        le.links = calloc(desc.links, sizeof(struct media_link_desc));
        if (!le.links) continue;
        if (ioctl(p->media_fd, MEDIA_IOC_ENUM_LINKS, &le) == 0) {
            for (uint32_t i = 0; i < desc.links; i++) {
                if ((le.links[i].flags & MEDIA_LNK_FL_IMMUTABLE) ||
                    !(le.links[i].flags & MEDIA_LNK_FL_ENABLED))
                    continue;
                le.links[i].flags &= ~MEDIA_LNK_FL_ENABLED;
                ioctl(p->media_fd, MEDIA_IOC_SETUP_LINK, &le.links[i]);
            }
        }
        free(le.links);
    }

    const struct { uint32_t src_ent, src_pad, sink_ent, sink_pad; } links[2] = {
        { ent_csiphy.id, 1, ent_csid.id, 0 },
        { ent_csid.id,   1, ent_vfe.id,  0 },
    };
    for (int i = 0; i < 2; i++) {
        struct media_link_desc ld;
        memset(&ld, 0, sizeof(ld));
        ld.source.entity = links[i].src_ent;
        ld.source.index = links[i].src_pad;
        ld.source.flags = MEDIA_PAD_FL_SOURCE;
        ld.sink.entity = links[i].sink_ent;
        ld.sink.index = links[i].sink_pad;
        ld.sink.flags = MEDIA_PAD_FL_SINK;
        ld.flags = MEDIA_LNK_FL_ENABLED;
        if (ioctl(p->media_fd, MEDIA_IOC_SETUP_LINK, &ld) < 0) {
            ALOGE("[%s] MEDIA_IOC_SETUP_LINK[%d] failed: %s", prof->label, i, strerror(errno));
            camss_stop(p);
            return -1;
        }
    }

    char dev_sensor[128], dev_csiphy[128], dev_csid[128], dev_vfe[128], dev_video[128];
    if (find_dev_by_major_minor(ent_sensor.dev.major, ent_sensor.dev.minor, dev_sensor, sizeof(dev_sensor)) ||
        find_dev_by_major_minor(ent_csiphy.dev.major, ent_csiphy.dev.minor, dev_csiphy, sizeof(dev_csiphy)) ||
        find_dev_by_major_minor(ent_csid.dev.major, ent_csid.dev.minor, dev_csid, sizeof(dev_csid)) ||
        find_dev_by_major_minor(ent_vfe.dev.major, ent_vfe.dev.minor, dev_vfe, sizeof(dev_vfe)) ||
        find_dev_by_major_minor(ent_video.dev.major, ent_video.dev.minor, dev_video, sizeof(dev_video))) {
        ALOGE("[%s] Failed to resolve V4L2 device nodes from media0", prof->label);
        camss_stop(p);
        return -1;
    }

    if (set_subdev_fmt(dev_sensor, 0, sw, sh, prof->mbus_code) ||
        set_subdev_fmt(dev_csiphy, 0, sw, sh, prof->mbus_code) ||
        set_subdev_fmt(dev_csiphy, 1, sw, sh, prof->mbus_code) ||
        set_subdev_fmt(dev_csid,   0, sw, sh, prof->mbus_code) ||
        set_subdev_fmt(dev_csid,   1, sw, sh, prof->mbus_code) ||
        set_subdev_fmt(dev_vfe,    0, sw, sh, prof->mbus_code) ||
        set_subdev_fmt(dev_vfe,    1, sw, sh, prof->mbus_code)) {
        camss_stop(p);
        return -1;
    }

    p->sensor_w = sw;
    p->sensor_h = sh;
    p->rgb_w = prof->rgb_w;
    p->rgb_h = prof->rgb_h;
    p->max_exposure = (sw == prof->pref_w) ? prof->max_exp : (prof->max_exp / 2);
    p->sensor_fd = open(dev_sensor, O_RDWR);
    if (p->sensor_fd >= 0) {
        p->cur_exposure = (sw == prof->pref_w) ? prof->def_exp : (prof->def_exp / 2);
        p->sw_gain = 1.0f;
        switch (prof->gain) {
        case GAIN_OV64B40: p->cur_gain = 3584; p->cur_dgain = 1792; p->sw_gain = 1.35f; break;
        case GAIN_IMX596:  p->cur_gain = 832;  p->cur_dgain = 256;  break;
        case GAIN_GC02M1:  p->cur_gain = 6144; p->cur_dgain = 0;    break;
        default:           p->cur_gain = 1792; p->cur_dgain = 1792; p->sw_gain = 1.35f; break;
        }
        p->ae_cooldown = 1;
        p->awb_r = (prof->gain == GAIN_OV8856) ? 1.35f : 1.42f;
        p->awb_b = (prof->gain == GAIN_OV8856) ? 1.16f : 1.35f;
        p->cur_vblank = 0;
        if (prof->gain == GAIN_OV64B40) {
            int vts = (p->cur_exposure > 3624) ? (p->cur_exposure + 24) : 3636;
            p->cur_vblank = vts - 3472;
            camss_set_ctrl(p->sensor_fd, V4L2_CID_VBLANK, p->cur_vblank);
        } else if (prof->gain == GAIN_OV8856 && sw == prof->pref_w) {
            int vts = (p->cur_exposure > 2480) ? (p->cur_exposure + 8) : 2488;
            p->cur_vblank = vts - 2464;
            camss_set_ctrl(p->sensor_fd, V4L2_CID_VBLANK, p->cur_vblank);
        }
        camss_set_ctrl(p->sensor_fd, V4L2_CID_EXPOSURE, p->cur_exposure);
        camss_set_ctrl(p->sensor_fd, V4L2_CID_ANALOGUE_GAIN, p->cur_gain);
        if (prof->gain != GAIN_GC02M1)
            camss_set_ctrl(p->sensor_fd, V4L2_CID_DIGITAL_GAIN, p->cur_dgain);
    }
    rebuild_color_luts(p);

    p->video_fd = open(dev_video, O_RDWR | O_NONBLOCK);
    if (p->video_fd < 0) {
        ALOGE("open(%s) failed: %s", dev_video, strerror(errno));
        camss_stop(p);
        return -1;
    }

    struct v4l2_format vfmt;
    memset(&vfmt, 0, sizeof(vfmt));
    vfmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    vfmt.fmt.pix_mp.width = sw;
    vfmt.fmt.pix_mp.height = sh;
    vfmt.fmt.pix_mp.pixelformat = prof->v4l2_pixfmt;
    vfmt.fmt.pix_mp.field = V4L2_FIELD_NONE;
    vfmt.fmt.pix_mp.num_planes = 1;
    if (ioctl(p->video_fd, VIDIOC_S_FMT, &vfmt) < 0) {
        ALOGE("[%s] VIDIOC_S_FMT(%s %ux%u) failed: %s", prof->label, dev_video, sw, sh, strerror(errno));
        camss_stop(p);
        return -1;
    }
    p->bytesperline = vfmt.fmt.pix_mp.plane_fmt[0].bytesperline;
    if (p->bytesperline < (sw * 5) / 4) p->bytesperline = (sw * 5) / 4;

    struct v4l2_requestbuffers req;
    memset(&req, 0, sizeof(req));
    req.count = NUM_V4L2_BUFS;
    req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    req.memory = V4L2_MEMORY_MMAP;
    if (ioctl(p->video_fd, VIDIOC_REQBUFS, &req) < 0 || req.count < 2) {
        ALOGE("[%s] VIDIOC_REQBUFS failed: %s", prof->label, strerror(errno));
        camss_stop(p);
        return -1;
    }

    for (uint32_t i = 0; i < req.count && i < NUM_V4L2_BUFS; i++) {
        struct v4l2_plane planes[1];
        struct v4l2_buffer buf;
        memset(&buf, 0, sizeof(buf));
        memset(planes, 0, sizeof(planes));
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.index = i;
        buf.length = 1;
        buf.m.planes = planes;
        if (ioctl(p->video_fd, VIDIOC_QUERYBUF, &buf) < 0) {
            ALOGE("[%s] VIDIOC_QUERYBUF[%u] failed: %s", prof->label, i, strerror(errno));
            camss_stop(p);
            return -1;
        }
        p->bufs[i].length = planes[0].length;
        p->bufs[i].start = mmap(NULL, planes[0].length, PROT_READ | PROT_WRITE,
                                MAP_SHARED, p->video_fd, planes[0].m.mem_offset);
        if (p->bufs[i].start == MAP_FAILED) {
            ALOGE("[%s] mmap[%u] failed: %s", prof->label, i, strerror(errno));
            camss_stop(p);
            return -1;
        }
        if (ioctl(p->video_fd, VIDIOC_QBUF, &buf) < 0) {
            ALOGE("[%s] VIDIOC_QBUF[%u] failed: %s", prof->label, i, strerror(errno));
            camss_stop(p);
            return -1;
        }
    }

    p->raw_pair = malloc((size_t)p->bytesperline * 2 * PAR_THREADS);
    p->rgb24 = malloc((size_t)p->rgb_w * p->rgb_h * 3);
    p->rgb24_tmp = (prof->gain == GAIN_OV8856) ? malloc((size_t)p->rgb_w * p->rgb_h * 3) : NULL;
    p->lsc_x = malloc((size_t)p->rgb_w * sizeof(uint16_t));
    p->lsc_y = malloc((size_t)p->rgb_h * sizeof(uint16_t));
    if (sw == p->rgb_w) p->bayer10 = malloc((size_t)sw * sh * sizeof(uint16_t));
    if (!p->raw_pair || !p->rgb24 || (prof->gain == GAIN_OV8856 && !p->rgb24_tmp) ||
        !p->lsc_x || !p->lsc_y || (sw == p->rgb_w && !p->bayer10)) {
        camss_stop(p);
        return -1;
    }
    // Precompute symmetric separable 2D radial lens shading gain (8.8 fixed point, 256 = 1.0x center)
    // Compensates wide/ultrawide cos^4 vignetting cleanly with no color tilt.
    float lsc_kx = (prof->gain == GAIN_OV8856) ? 215.0f : 105.0f;
    float lsc_ky = (prof->gain == GAIN_OV8856) ? 225.0f : 115.0f;
    for (uint32_t x = 0; x < p->rgb_w; x++) {
        float dx = ((float)x - 0.5f * (float)p->rgb_w) / (0.5f * (float)p->rgb_w);
        p->lsc_x[x] = (uint16_t)(lsc_kx * dx * dx + 0.5f);
    }
    for (uint32_t y = 0; y < p->rgb_h; y++) {
        float dy = ((float)y - 0.5f * (float)p->rgb_h) / (0.5f * (float)p->rgb_h);
        p->lsc_y[y] = (uint16_t)(256.0f + lsc_ky * dy * dy + 0.5f);
    }

    enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    if (ioctl(p->video_fd, VIDIOC_STREAMON, &type) < 0) {
        ALOGE("[%s] VIDIOC_STREAMON(%ux%u) failed: %s", prof->label, sw, sh, strerror(errno));
        camss_stop(p);
        return -1;
    }
    p->streaming = true;
    p->has_valid_rgb = false;
    p->frame_idx = 0;

    // Discard OV64B40's first reset-saturated frame (G=255.0) so frame #1 is clean,
    // and open DW9800V VCM lens subdev (now that ov64b40 has powered vaf pm8008_l7).
    if (prof->gain == GAIN_OV64B40) {
        if (has_lens) {
            char dev_lens[128];
            if (find_dev_by_major_minor(ent_lens.dev.major, ent_lens.dev.minor,
                                        dev_lens, sizeof(dev_lens)) == 0) {
                p->lens_fd = open(dev_lens, O_RDWR);
                if (p->lens_fd >= 0) {
                    p->focus_pos = 320;
                    int lrc = camss_set_ctrl(p->lens_fd, V4L2_CID_FOCUS_ABSOLUTE, p->focus_pos);
                    p->af_phase = 1; // run initial coarse+fine CDAF sweep
                    p->af_step_idx = 0;
                    p->af_wait = 2;
                    p->af_fine_center = 380;
                    p->af_best_pos = 380;
                    p->af_best_score = 0;
                    p->af_locked_score = 0;
                    p->af_blur_cnt = 0;
                    p->af_state = ACAMERA_CONTROL_AF_STATE_PASSIVE_SCAN;
                    ALOGI("[%s] VCM %s opened (init pos=%d rc=%d)", prof->label, dev_lens, p->focus_pos, lrc);
                } else {
                    ALOGW("[%s] open(%s) failed: %s", prof->label, dev_lens, strerror(errno));
                }
            }
        }
        struct pollfd spfd = { .fd = p->video_fd, .events = POLLIN };
        if (poll(&spfd, 1, 500) > 0) {
            struct v4l2_plane splanes[1];
            struct v4l2_buffer sbuf;
            memset(&sbuf, 0, sizeof(sbuf));
            memset(splanes, 0, sizeof(splanes));
            sbuf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
            sbuf.memory = V4L2_MEMORY_MMAP;
            sbuf.length = 1;
            sbuf.m.planes = splanes;
            if (ioctl(p->video_fd, VIDIOC_DQBUF, &sbuf) == 0) {
                ioctl(p->video_fd, VIDIOC_QBUF, &sbuf);
            }
        }
    }

    ALOGI("[%s] stream ON (%ux%u -> %ux%u RGB bpl=%u size=%u)",
          prof->label, sw, sh, p->rgb_w, p->rgb_h,
          p->bytesperline, vfmt.fmt.pix_mp.plane_fmt[0].sizeimage);
    return 0;
}

static int camss_start(struct camss_pipe *p) {
    if (p->streaming) return 0;
    const struct cam_profile *prof = p->prof;
    if (camss_start_mode(p, prof->pref_w, prof->pref_h) == 0) return 0;
    if (prof->fallback_w && prof->fallback_h) {
        ALOGW("[%s] Falling back to %ux%u mode", prof->label, prof->fallback_w, prof->fallback_h);
        return camss_start_mode(p, prof->fallback_w, prof->fallback_h);
    }
    return -1;
}

struct debayer_ctx {
    struct camss_pipe *p;
    const uint8_t *src;
    uint64_t sum_r[PAR_THREADS];
    uint64_t sum_g[PAR_THREADS];
    uint64_t sum_b[PAR_THREADS];
    uint32_t sample_cnt[PAR_THREADS];
};

static void debayer_2x2_worker(int tid, int nthreads, void *arg) {
    struct debayer_ctx *c = (struct debayer_ctx *)arg;
    struct camss_pipe *p = c->p;
    const uint8_t *src = c->src;
    const uint8_t *lr = p->lut_r;
    const uint8_t *lg = p->lut_g;
    const uint8_t *lb = p->lut_b;
    const int rw = (int)p->rgb_w;
    const int rh = (int)p->rgb_h;
    const int y0 = (rh * tid) / nthreads;
    const int y1 = (rh * (tid + 1)) / nthreads;
    uint8_t *r0 = p->raw_pair + (size_t)tid * 2 * p->bytesperline;
    uint8_t *r1 = r0 + p->bytesperline;
    uint64_t sr = 0, sg = 0, sb = 0;
    uint32_t sc = 0;

    if (p->prof->bayer == BAYER_RGGB) {
        // RGGB (IMX596): even row = [R0, G0, R1, G1, lsb], odd row = [G0', B0, G1', B1, lsb]
        const bool hi_iso_chroma = (p->prof->gain == GAIN_IMX596 && p->cur_gain >= 768);
        for (int y = y0; y < y1; y++) {
            memcpy(r0, src + (size_t)(2 * y) * p->bytesperline, p->bytesperline);
            memcpy(r1, src + (size_t)(2 * y + 1) * p->bytesperline, p->bytesperline);
            uint8_t *dst = p->rgb24 + (size_t)y * (size_t)rw * 3;
            bool sample_row = ((y & 15) == 0);
            for (int x = 0, bi = 0; x < rw; x += 2, bi += 5) {
                unsigned l0 = r0[bi + 4], l1 = r1[bi + 4];
                unsigned red0 = ((unsigned)r0[bi + 0] << 2) | (l0 & 3u);
                unsigned g0   = ((((unsigned)r0[bi + 1] << 2) | ((l0 >> 2) & 3u)) +
                                 (((unsigned)r1[bi + 0] << 2) | (l1 & 3u))) >> 1;
                unsigned blu0 = ((unsigned)r1[bi + 1] << 2) | ((l1 >> 2) & 3u);
                unsigned red1 = ((unsigned)r0[bi + 2] << 2) | ((l0 >> 4) & 3u);
                unsigned g1   = ((((unsigned)r0[bi + 3] << 2) | ((l0 >> 6) & 3u)) +
                                 (((unsigned)r1[bi + 2] << 2) | ((l1 >> 4) & 3u))) >> 1;
                unsigned blu1 = ((unsigned)r1[bi + 3] << 2) | ((l1 >> 6) & 3u);

                int r0o = lr[red0], g0o = lg[g0], b0o = lb[blu0];
                int r1o = lr[red1], g1o = lg[g1], b1o = lb[blu1];
                if (hi_iso_chroma) {
                    int avg_cr = ((r0o - g0o) + (r1o - g1o)) >> 1;
                    int avg_cb = ((b0o - g0o) + (b1o - g1o)) >> 1;
                    r0o = g0o + avg_cr; b0o = g0o + avg_cb;
                    r1o = g1o + avg_cr; b1o = g1o + avg_cb;
                }
                int y0o = (r0o + (g0o << 1) + b0o) >> 2;
                if (y0o > 44) {
                    dst[0] = clamp_u8(r0o + ((r0o - y0o) >> 3));
                    dst[1] = clamp_u8(g0o + ((g0o - y0o) >> 3));
                    dst[2] = clamp_u8(b0o + ((b0o - y0o) >> 3));
                } else {
                    dst[0] = clamp_u8(r0o - ((r0o - y0o) >> 2));
                    dst[1] = clamp_u8(g0o - ((g0o - y0o) >> 2));
                    dst[2] = clamp_u8(b0o - ((b0o - y0o) >> 2));
                }
                int y1o = (r1o + (g1o << 1) + b1o) >> 2;
                if (y1o > 44) {
                    dst[3] = clamp_u8(r1o + ((r1o - y1o) >> 3));
                    dst[4] = clamp_u8(g1o + ((g1o - y1o) >> 3));
                    dst[5] = clamp_u8(b1o + ((b1o - y1o) >> 3));
                } else {
                    dst[3] = clamp_u8(r1o - ((r1o - y1o) >> 2));
                    dst[4] = clamp_u8(g1o - ((g1o - y1o) >> 2));
                    dst[5] = clamp_u8(b1o - ((b1o - y1o) >> 2));
                }
                dst += 6;

                if (sample_row && ((x & 15) == 0)) {
                    sr += (red0 >> 2); sg += (g0 >> 2); sb += (blu0 >> 2);
                    sc++;
                }
            }
        }
    } else if (p->prof->bayer == BAYER_BGGR) {
        // BGGR (OV64B40): even row = [B0, G0, B1, G1, lsb], odd row = [G0', R0, G1', R1, lsb]
        // Symmetric 2D radial LSC (slightly gentler on R/B than G to match measured edge R/G & B/G)
        // eliminates vignetting cleanly with zero asymmetric red/green tint.
        const bool is_ov64 = (p->prof->gain == GAIN_OV64B40);
        const bool hi_iso_chroma = (is_ov64 && p->cur_gain >= 1536);
        const uint16_t *lsc_x = p->lsc_x;
        for (int y = y0; y < y1; y++) {
            memcpy(r0, src + (size_t)(2 * y) * p->bytesperline, p->bytesperline);
            memcpy(r1, src + (size_t)(2 * y + 1) * p->bytesperline, p->bytesperline);
            uint8_t *dst = p->rgb24 + (size_t)y * (size_t)rw * 3;
            bool sample_row = ((y & 15) == 0);
            int lsc_yv = is_ov64 ? (int)p->lsc_y[y] : 256;
            for (int x = 0, bi = 0; x < rw; x += 2, bi += 5) {
                unsigned l0 = r0[bi + 4], l1 = r1[bi + 4];
                int blu0 = (int)(((unsigned)r0[bi + 0] << 2) | (l0 & 3u));
                int g0   = (int)(((((unsigned)r0[bi + 1] << 2) | ((l0 >> 2) & 3u)) +
                                  (((unsigned)r1[bi + 0] << 2) | (l1 & 3u))) >> 1);
                int red0 = (int)(((unsigned)r1[bi + 1] << 2) | ((l1 >> 2) & 3u));
                int blu1 = (int)(((unsigned)r0[bi + 2] << 2) | ((l0 >> 4) & 3u));
                int g1   = (int)(((((unsigned)r0[bi + 3] << 2) | ((l0 >> 6) & 3u)) +
                                  (((unsigned)r1[bi + 2] << 2) | ((l1 >> 4) & 3u))) >> 1);
                int red1 = (int)(((unsigned)r1[bi + 3] << 2) | ((l1 >> 6) & 3u));
                if (is_ov64) {
                    int lsc0 = lsc_yv + (int)lsc_x[x];
                    int lsc_rb0 = 256 + (((lsc0 - 256) * 168) >> 8);
                    if (red0 > 64) red0 = 64 + (((red0 - 64) * lsc_rb0) >> 8);
                    if (g0   > 64) g0   = 64 + (((g0   - 64) * lsc0)    >> 8);
                    if (blu0 > 64) blu0 = 64 + (((blu0 - 64) * lsc_rb0) >> 8);
                    if (red0 > 1023) red0 = 1023;
                    if (g0   > 1023) g0   = 1023;
                    if (blu0 > 1023) blu0 = 1023;

                    int lsc1 = lsc_yv + (int)lsc_x[x + 1];
                    int lsc_rb1 = 256 + (((lsc1 - 256) * 168) >> 8);
                    if (red1 > 64) red1 = 64 + (((red1 - 64) * lsc_rb1) >> 8);
                    if (g1   > 64) g1   = 64 + (((g1   - 64) * lsc1)    >> 8);
                    if (blu1 > 64) blu1 = 64 + (((blu1 - 64) * lsc_rb1) >> 8);
                    if (red1 > 1023) red1 = 1023;
                    if (g1   > 1023) g1   = 1023;
                    if (blu1 > 1023) blu1 = 1023;
                }
                int r0o = lr[red0], g0o = lg[g0], b0o = lb[blu0];
                int r1o = lr[red1], g1o = lg[g1], b1o = lb[blu1];
                if (hi_iso_chroma) {
                    int avg_cr = ((r0o - g0o) + (r1o - g1o)) >> 1;
                    int avg_cb = ((b0o - g0o) + (b1o - g1o)) >> 1;
                    r0o = g0o + avg_cr; b0o = g0o + avg_cb;
                    r1o = g1o + avg_cr; b1o = g1o + avg_cb;
                }
                int y0o = (r0o + (g0o << 1) + b0o) >> 2;
                if (y0o > 44) {
                    dst[0] = clamp_u8(r0o + ((r0o - y0o) >> 3));
                    dst[1] = clamp_u8(g0o + ((g0o - y0o) >> 3));
                    dst[2] = clamp_u8(b0o + ((b0o - y0o) >> 3));
                } else {
                    dst[0] = clamp_u8(r0o - ((r0o - y0o) >> 2));
                    dst[1] = clamp_u8(g0o - ((g0o - y0o) >> 2));
                    dst[2] = clamp_u8(b0o - ((b0o - y0o) >> 2));
                }
                int y1o = (r1o + (g1o << 1) + b1o) >> 2;
                if (y1o > 44) {
                    dst[3] = clamp_u8(r1o + ((r1o - y1o) >> 3));
                    dst[4] = clamp_u8(g1o + ((g1o - y1o) >> 3));
                    dst[5] = clamp_u8(b1o + ((b1o - y1o) >> 3));
                } else {
                    dst[3] = clamp_u8(r1o - ((r1o - y1o) >> 2));
                    dst[4] = clamp_u8(g1o - ((g1o - y1o) >> 2));
                    dst[5] = clamp_u8(b1o - ((b1o - y1o) >> 2));
                }
                dst += 6;

                if (sample_row && ((x & 15) == 0)) {
                    sr += (unsigned)(red0 >> 2); sg += (unsigned)(g0 >> 2); sb += (unsigned)(blu0 >> 2);
                    sc++;
                }
            }
        }
    } else {
        // GRBG (OV8856 ultrawide): even row = [G0, R0, G1, R1, lsb], odd row = [B0, G0', B1, G1', lsb]
        // Symmetric 2D radial LSC + high-ISO pair chroma smoothing + shadow desaturation
        // eliminates low-signal TV color snow and reddish/magenta side vignetting.
        const bool is_ov88 = (p->prof->gain == GAIN_OV8856);
        const bool hi_iso_chroma = (is_ov88 && p->cur_gain >= 1024);
        const uint16_t *lsc_x = p->lsc_x;
        for (int y = y0; y < y1; y++) {
            memcpy(r0, src + (size_t)(2 * y) * p->bytesperline, p->bytesperline);
            memcpy(r1, src + (size_t)(2 * y + 1) * p->bytesperline, p->bytesperline);
            uint8_t *dst = p->rgb24 + (size_t)y * (size_t)rw * 3;
            bool sample_row = ((y & 15) == 0);
            int lsc_yv = is_ov88 ? (int)p->lsc_y[y] : 256;
            for (int x = 0, bi = 0; x < rw; x += 2, bi += 5) {
                unsigned l0 = r0[bi + 4], l1 = r1[bi + 4];
                int g0   = (int)(((((unsigned)r0[bi + 0] << 2) | (l0 & 3u)) +
                                  (((unsigned)r1[bi + 1] << 2) | ((l1 >> 2) & 3u))) >> 1);
                int red0 = (int)(((unsigned)r0[bi + 1] << 2) | ((l0 >> 2) & 3u));
                int blu0 = (int)(((unsigned)r1[bi + 0] << 2) | (l1 & 3u));
                int g1   = (int)(((((unsigned)r0[bi + 2] << 2) | ((l0 >> 4) & 3u)) +
                                  (((unsigned)r1[bi + 3] << 2) | ((l1 >> 6) & 3u))) >> 1);
                int red1 = (int)(((unsigned)r0[bi + 3] << 2) | ((l0 >> 6) & 3u));
                int blu1 = (int)(((unsigned)r1[bi + 2] << 2) | ((l1 >> 4) & 3u));
                if (is_ov88) {
                    int lsc0 = lsc_yv + (int)lsc_x[x];
                    int lsc_r0 = 256 + (((lsc0 - 256) * 215) >> 8);
                    int lsc_b0 = 256 + (((lsc0 - 256) * 185) >> 8);
                    if (red0 > 64) red0 = 64 + (((red0 - 64) * lsc_r0) >> 8);
                    if (g0   > 64) g0   = 64 + (((g0   - 64) * lsc0)   >> 8);
                    if (blu0 > 64) blu0 = 64 + (((blu0 - 64) * lsc_b0) >> 8);
                    if (red0 > 1023) red0 = 1023;
                    if (g0   > 1023) g0   = 1023;
                    if (blu0 > 1023) blu0 = 1023;

                    int lsc1 = lsc_yv + (int)lsc_x[x + 1];
                    int lsc_r1 = 256 + (((lsc1 - 256) * 215) >> 8);
                    int lsc_b1 = 256 + (((lsc1 - 256) * 185) >> 8);
                    if (red1 > 64) red1 = 64 + (((red1 - 64) * lsc_r1) >> 8);
                    if (g1   > 64) g1   = 64 + (((g1   - 64) * lsc1)   >> 8);
                    if (blu1 > 64) blu1 = 64 + (((blu1 - 64) * lsc_b1) >> 8);
                    if (red1 > 1023) red1 = 1023;
                    if (g1   > 1023) g1   = 1023;
                    if (blu1 > 1023) blu1 = 1023;
                }
                int r0o = lr[red0], g0o = lg[g0], b0o = lb[blu0];
                int r1o = lr[red1], g1o = lg[g1], b1o = lb[blu1];
                if (hi_iso_chroma) {
                    int avg_cr = ((r0o - g0o) + (r1o - g1o)) >> 1;
                    int avg_cb = ((b0o - g0o) + (b1o - g1o)) >> 1;
                    r0o = g0o + avg_cr; b0o = g0o + avg_cb;
                    r1o = g1o + avg_cr; b1o = g1o + avg_cb;
                }
                int y0o = (r0o + (g0o << 1) + b0o) >> 2;
                if (y0o > 48) {
                    dst[0] = clamp_u8(r0o + ((r0o - y0o) >> 3));
                    dst[1] = clamp_u8(g0o + ((g0o - y0o) >> 3));
                    dst[2] = clamp_u8(b0o + ((b0o - y0o) >> 3));
                } else {
                    dst[0] = clamp_u8(r0o - ((r0o - y0o) >> 2));
                    dst[1] = clamp_u8(g0o - ((g0o - y0o) >> 2));
                    dst[2] = clamp_u8(b0o - ((b0o - y0o) >> 2));
                }
                int y1o = (r1o + (g1o << 1) + b1o) >> 2;
                if (y1o > 48) {
                    dst[3] = clamp_u8(r1o + ((r1o - y1o) >> 3));
                    dst[4] = clamp_u8(g1o + ((g1o - y1o) >> 3));
                    dst[5] = clamp_u8(b1o + ((b1o - y1o) >> 3));
                } else {
                    dst[3] = clamp_u8(r1o - ((r1o - y1o) >> 2));
                    dst[4] = clamp_u8(g1o - ((g1o - y1o) >> 2));
                    dst[5] = clamp_u8(b1o - ((b1o - y1o) >> 2));
                }
                dst += 6;

                if (sample_row && ((x & 15) == 0)) {
                    sr += (unsigned)(red0 >> 2); sg += (unsigned)(g0 >> 2); sb += (unsigned)(blu0 >> 2);
                    sc++;
                }
            }
        }
    }
    c->sum_r[tid] = sr;
    c->sum_g[tid] = sg;
    c->sum_b[tid] = sb;
    c->sample_cnt[tid] = sc;
}

struct denoise_ctx {
    const uint8_t *src;
    uint8_t *dst;
    int rw;
    int rh;
    int y_thresh;
    int c_thresh;
};

static void denoise_3x3_worker(int tid, int nthreads, void *arg) {
    struct denoise_ctx *c = (struct denoise_ctx *)arg;
    const int rw = c->rw;
    const int rh = c->rh;
    const size_t stride = (size_t)rw * 3;
    const int yt = c->y_thresh;
    const int ct = c->c_thresh;
    int y0 = (rh * tid) / nthreads;
    int y1 = (rh * (tid + 1)) / nthreads;
    for (int y = y0; y < y1; y++) {
        const uint8_t *sr = c->src + (size_t)y * stride;
        uint8_t *dr = c->dst + (size_t)y * stride;
        if (y == 0 || y == rh - 1) {
            memcpy(dr, sr, stride);
            continue;
        }
        const uint8_t *su = sr - stride;
        const uint8_t *sd = sr + stride;
        dr[0] = sr[0]; dr[1] = sr[1]; dr[2] = sr[2];
        size_t last = (size_t)(rw - 1) * 3;
        dr[last] = sr[last]; dr[last + 1] = sr[last + 1]; dr[last + 2] = sr[last + 2];
        for (int x = 1; x < rw - 1; x++) {
            size_t o = (size_t)x * 3;
            int cr = sr[o], cg = sr[o + 1], cb = sr[o + 2];
            int cy = (cr + (cg << 1) + cb) >> 2;
            int sy = cy * 4, wy = 4;
            int sdr = (cr - cy) * 2, sdg = (cg - cy) * 2, sdb = (cb - cy) * 2, wc = 2;
            const uint8_t *nb[8] = {
                su + o, sr + o - 3, sr + o + 3, sd + o,
                su + o - 3, su + o + 3, sd + o - 3, sd + o + 3
            };
            for (int k = 0; k < 8; k++) {
                int nr = nb[k][0], ng = nb[k][1], nbv = nb[k][2];
                int ny = (nr + (ng << 1) + nbv) >> 2;
                int dy = ny - cy;
                if (dy < 0) dy = -dy;
                if (dy < yt) {
                    int w = (k < 4) ? 2 : 1;
                    sy += ny * w;
                    wy += w;
                }
                if (dy < ct) {
                    int w = (k < 4) ? 2 : 1;
                    sdr += (nr - ny) * w;
                    sdg += (ng - ny) * w;
                    sdb += (nbv - ny) * w;
                    wc += w;
                }
            }
            int oy = sy / wy;
            dr[o + 0] = clamp_u8(oy + sdr / wc);
            dr[o + 1] = clamp_u8(oy + sdg / wc);
            dr[o + 2] = clamp_u8(oy + sdb / wc);
        }
    }
}

struct unsharp_ctx {
    uint8_t *rgb24;
    int rw;
    int rh;
    int gate;
};

static void unsharp_worker(int tid, int nthreads, void *arg) {
    struct unsharp_ctx *c = (struct unsharp_ctx *)arg;
    const int rw = c->rw;
    const int rh = c->rh;
    const int gate = c->gate;
    const size_t stride = (size_t)rw * 3;
    int y0 = 1 + ((rh - 2) * tid) / nthreads;
    int y1 = 1 + ((rh - 2) * (tid + 1)) / nthreads;
    for (int y = y0; y < y1; y++) {
        uint8_t *row = c->rgb24 + (size_t)y * stride;
        bool horiz_only = (y == y0 || y == y1 - 1);
        const uint8_t *up = row - stride;
        const uint8_t *dn = row + stride;
        int prev_g = row[1];
        for (int x = 1; x < rw - 1; x++) {
            uint8_t *px = row + (size_t)x * 3;
            int cg = px[1];
            int blur_g = horiz_only
                ? ((prev_g + (int)px[4]) >> 1)
                : ((prev_g + (int)px[4] + (int)up[(size_t)x * 3 + 1] + (int)dn[(size_t)x * 3 + 1]) >> 2);
            prev_g = cg;
            int diff = cg - blur_g;
            if (diff > gate || diff < -gate) {
                int boost = (diff * 3) >> 3;
                if (boost > 20) boost = 20;
                else if (boost < -20) boost = -20;
                px[0] = clamp_u8((int)px[0] + boost);
                px[1] = clamp_u8(cg + boost);
                px[2] = clamp_u8((int)px[2] + boost);
            }
        }
    }
}

static uint64_t camss_compute_focus_score(const struct camss_pipe *p) {
    if (!p->rgb24 || p->rgb_w < 64 || p->rgb_h < 64) return 0;
    int rw = (int)p->rgb_w;
    int rh = (int)p->rgb_h;
    int x0 = (rw * 3) / 10, x1 = (rw * 7) / 10;
    int y0 = (rh * 3) / 10, y1 = (rh * 7) / 10;
    size_t stride = (size_t)rw * 3;
    uint64_t score = 0;
    uint64_t luma_sum = 0;
    uint32_t cnt = 0;
    for (int y = y0; y < y1; y += 2) {
        const uint8_t *row = p->rgb24 + (size_t)y * stride;
        const uint8_t *dn  = row + stride * 2;
        for (int x = x0; x < x1; x += 2) {
            int g  = row[(size_t)x * 3 + 1];
            int gx = row[(size_t)(x + 2) * 3 + 1] - g;
            int gy = dn[(size_t)x * 3 + 1] - g;
            int mag = gx * gx + gy * gy;
            if (mag > 16) score += (uint64_t)mag;
            luma_sum += (uint64_t)g;
            cnt++;
        }
    }
    if (cnt == 0) return 0;
    uint64_t avg_l = (luma_sum / cnt) + 16;
    return (score * 64ULL) / (avg_l * avg_l);
}

static void camss_af_set_pos(struct camss_pipe *p, int pos) {
    if (pos < 60) pos = 60;
    if (pos > 960) pos = 960;
    if (pos != p->focus_pos) {
        p->focus_pos = pos;
        camss_set_ctrl(p->lens_fd, V4L2_CID_FOCUS_ABSOLUTE, pos);
    }
}

static void camss_af_update(struct camss_pipe *p, uint8_t req_af_mode,
                            uint8_t req_af_trigger, float req_focus_dist) {
    static const int kCoarse[] = { 160, 260, 360, 460, 560, 660, 760, 860 };
    static const int kCoarseN = (int)(sizeof(kCoarse) / sizeof(kCoarse[0]));
    if (p->lens_fd < 0) {
        p->af_mode = ACAMERA_CONTROL_AF_MODE_OFF;
        p->af_state = ACAMERA_CONTROL_AF_STATE_INACTIVE;
        return;
    }
    p->af_mode = req_af_mode;

    if (req_af_mode == ACAMERA_CONTROL_AF_MODE_OFF) {
        float d = req_focus_dist;
        if (d < 0.0f) d = 0.0f;
        if (d > 10.0f) d = 10.0f;
        int target = 160 + (int)(d * 70.0f + 0.5f);
        if (abs(target - p->focus_pos) >= 4) camss_af_set_pos(p, target);
        p->af_phase = 0;
        p->af_state = ACAMERA_CONTROL_AF_STATE_INACTIVE;
        return;
    }

    bool is_auto = (req_af_mode == ACAMERA_CONTROL_AF_MODE_AUTO);
    if (req_af_trigger == ACAMERA_CONTROL_AF_TRIGGER_START) {
        p->af_phase = 1;
        p->af_step_idx = 0;
        p->af_best_score = 0;
        p->af_best_pos = p->focus_pos;
        p->af_blur_cnt = 0;
        camss_af_set_pos(p, kCoarse[0]);
        p->af_wait = 2;
        p->af_state = is_auto ? ACAMERA_CONTROL_AF_STATE_ACTIVE_SCAN
                              : ACAMERA_CONTROL_AF_STATE_PASSIVE_SCAN;
        return;
    }
    if (req_af_trigger == ACAMERA_CONTROL_AF_TRIGGER_CANCEL) {
        p->af_phase = 0;
        p->af_state = ACAMERA_CONTROL_AF_STATE_INACTIVE;
        return;
    }

    if (p->af_phase == 1) {
        if (p->af_wait > 0) { p->af_wait--; return; }
        uint64_t score = camss_compute_focus_score(p);
        if (score >= p->af_best_score) {
            p->af_best_score = score;
            p->af_best_pos = p->focus_pos;
        }
        p->af_step_idx++;
        if (p->af_step_idx < kCoarseN) {
            camss_af_set_pos(p, kCoarse[p->af_step_idx]);
            p->af_wait = 2;
        } else {
            p->af_fine_center = p->af_best_pos;
            p->af_phase = 2;
            p->af_step_idx = 0;
            p->af_best_score = 0;
            camss_af_set_pos(p, p->af_fine_center - 60);
            p->af_wait = 2;
        }
        return;
    }

    if (p->af_phase == 2) {
        if (p->af_wait > 0) { p->af_wait--; return; }
        uint64_t score = camss_compute_focus_score(p);
        if (score >= p->af_best_score) {
            p->af_best_score = score;
            p->af_best_pos = p->focus_pos;
        }
        p->af_step_idx++;
        if (p->af_step_idx < 5) {
            camss_af_set_pos(p, p->af_fine_center + (p->af_step_idx - 2) * 30);
            p->af_wait = 2;
        } else {
            camss_af_set_pos(p, p->af_best_pos);
            p->af_phase = 0;
            p->af_locked_score = p->af_best_score;
            p->af_blur_cnt = 0;
            p->af_wait = 12;
            p->af_state = is_auto ? ACAMERA_CONTROL_AF_STATE_FOCUSED_LOCKED
                                  : ACAMERA_CONTROL_AF_STATE_PASSIVE_FOCUSED;
            ALOGI("[%s] AF locked pos=%d score=%llu",
                  p->prof->label, p->focus_pos, (unsigned long long)p->af_locked_score);
        }
        return;
    }

    // Continuous AF monitoring when locked (phase == 0)
    if (!is_auto) {
        if (p->af_wait > 0) { p->af_wait--; return; }
        if ((p->frame_idx & 3) == 0) {
            uint64_t score = camss_compute_focus_score(p);
            if (p->af_locked_score > 0 &&
                (score * 100ULL < p->af_locked_score * 55ULL ||
                 score * 100ULL > p->af_locked_score * 185ULL)) {
                p->af_blur_cnt++;
                if (p->af_blur_cnt >= 6) {
                    p->af_phase = 1;
                    p->af_step_idx = 0;
                    p->af_best_score = 0;
                    p->af_blur_cnt = 0;
                    camss_af_set_pos(p, kCoarse[0]);
                    p->af_wait = 2;
                    p->af_state = ACAMERA_CONTROL_AF_STATE_PASSIVE_SCAN;
                }
            } else {
                p->af_blur_cnt = 0;
            }
        }
    }
}

static int camss_grab_rgb(struct camss_pipe *p, uint8_t req_af_mode,
                          uint8_t req_af_trigger, float req_focus_dist) {
    if (!p->streaming) return -1;
    uint64_t t0 = monotonic_ms();
    struct pollfd pfd = { .fd = p->video_fd, .events = POLLIN };
    int pr = poll(&pfd, 1, 1500);
    if (pr <= 0) {
        ALOGW("V4L2 poll timeout/error (%d, errno=%d)", pr, errno);
        return -1;
    }

    struct v4l2_plane planes[1];
    struct v4l2_buffer buf;
    memset(&buf, 0, sizeof(buf));
    memset(planes, 0, sizeof(planes));
    buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    buf.memory = V4L2_MEMORY_MMAP;
    buf.length = 1;
    buf.m.planes = planes;
    if (ioctl(p->video_fd, VIDIOC_DQBUF, &buf) < 0) {
        ALOGW("VIDIOC_DQBUF failed: %s", strerror(errno));
        return -1;
    }

    // Drain any fresher frames already queued in the V4L2 ring so preview stays snappy
    struct pollfd pfd2 = { .fd = p->video_fd, .events = POLLIN };
    for (int skip = 0; skip < 6 && poll(&pfd2, 1, 0) > 0; skip++) {
        struct v4l2_plane planes2[1];
        struct v4l2_buffer buf2;
        memset(&buf2, 0, sizeof(buf2));
        memset(planes2, 0, sizeof(planes2));
        buf2.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        buf2.memory = V4L2_MEMORY_MMAP;
        buf2.length = 1;
        buf2.m.planes = planes2;
        if (ioctl(p->video_fd, VIDIOC_DQBUF, &buf2) == 0) {
            ioctl(p->video_fd, VIDIOC_QBUF, &buf);
            buf = buf2;
            planes[0] = planes2[0];
            buf.m.planes = planes;
        } else {
            break;
        }
    }

    const uint8_t *src = (const uint8_t *)p->bufs[buf.index].start;
    const uint8_t *lr = p->lut_r;
    const uint8_t *lg = p->lut_g;
    const uint8_t *lb = p->lut_b;
    const int rw = (int)p->rgb_w;
    const int rh = (int)p->rgb_h;
    uint64_t sum_r = 0, sum_g = 0, sum_b = 0;
    uint32_t sample_cnt = 0;

    if (p->sensor_w == p->rgb_w * 2 && p->sensor_h == p->rgb_h * 2) {
        // 4-way parallel 10-bit MIPI RAW10P 2x2 Bayer quad -> full-color RGB24.
        struct debayer_ctx dctx;
        memset(&dctx, 0, sizeof(dctx));
        dctx.p = p;
        dctx.src = src;
        par_run(debayer_2x2_worker, &dctx);
        for (int t = 0; t < PAR_THREADS; t++) {
            sum_r += dctx.sum_r[t];
            sum_g += dctx.sum_g[t];
            sum_b += dctx.sum_b[t];
            sample_cnt += dctx.sample_cnt[t];
        }
    } else {
        // 1:1 RAW10P -> unpack to cached 10-bit bayer10 via memcpy, then full-res bilinear debayer
        for (int y = 0; y < rh; y++) {
            memcpy(p->raw_pair, src + (size_t)y * p->bytesperline, p->bytesperline);
            const uint8_t *row = p->raw_pair;
            uint16_t *bd = p->bayer10 + (size_t)y * (size_t)rw;
            for (int x = 0, bi = 0; x < rw; x += 4, bi += 5) {
                unsigned l = row[bi + 4];
                bd[x + 0] = (uint16_t)(((unsigned)row[bi + 0] << 2) | (l & 3u));
                bd[x + 1] = (uint16_t)(((unsigned)row[bi + 1] << 2) | ((l >> 2) & 3u));
                bd[x + 2] = (uint16_t)(((unsigned)row[bi + 2] << 2) | ((l >> 4) & 3u));
                bd[x + 3] = (uint16_t)(((unsigned)row[bi + 3] << 2) | ((l >> 6) & 3u));
            }
        }
        bool is_rggb = (p->prof->bayer == BAYER_RGGB);
        for (int y = 0; y < rh; y++) {
            int ym = (y > 0) ? (y - 1) : 1;
            int yp = (y + 1 < rh) ? (y + 1) : (rh - 2);
            const uint16_t *rm = p->bayer10 + (size_t)ym * (size_t)rw;
            const uint16_t *rc = p->bayer10 + (size_t)y * (size_t)rw;
            const uint16_t *rp = p->bayer10 + (size_t)yp * (size_t)rw;
            uint8_t *dst = p->rgb24 + (size_t)y * (size_t)rw * 3;
            bool sample_row = ((y & 15) == 0);
            if ((y & 1) == 0) {
                for (int x = 0; x < rw; x++) {
                    int xm = (x > 0) ? (x - 1) : 1;
                    int xp = (x + 1 < rw) ? (x + 1) : (rw - 2);
                    int r, g, b;
                    if (is_rggb) {
                        if ((x & 1) == 0) {
                            r = rc[x];
                            g = ((int)rc[xm] + (int)rc[xp] + (int)rm[x] + (int)rp[x]) >> 2;
                            b = ((int)rm[xm] + (int)rm[xp] + (int)rp[xm] + (int)rp[xp]) >> 2;
                        } else {
                            g = rc[x];
                            r = ((int)rc[xm] + (int)rc[xp]) >> 1;
                            b = ((int)rm[x] + (int)rp[x]) >> 1;
                        }
                    } else {
                        if ((x & 1) == 0) {
                            g = rc[x];
                            r = ((int)rc[xm] + (int)rc[xp]) >> 1;
                            b = ((int)rm[x] + (int)rp[x]) >> 1;
                        } else {
                            r = rc[x];
                            g = ((int)rc[xm] + (int)rc[xp] + (int)rm[x] + (int)rp[x]) >> 2;
                            b = ((int)rm[xm] + (int)rm[xp] + (int)rp[xm] + (int)rp[xp]) >> 2;
                        }
                    }
                    dst[0] = lr[r]; dst[1] = lg[g]; dst[2] = lb[b];
                    dst += 3;
                    if (sample_row && ((x & 15) == 0)) {
                        sum_r += (unsigned)(r >> 2); sum_g += (unsigned)(g >> 2); sum_b += (unsigned)(b >> 2);
                        sample_cnt++;
                    }
                }
            } else {
                for (int x = 0; x < rw; x++) {
                    int xm = (x > 0) ? (x - 1) : 1;
                    int xp = (x + 1 < rw) ? (x + 1) : (rw - 2);
                    int r, g, b;
                    if (is_rggb) {
                        if ((x & 1) == 0) {
                            g = rc[x];
                            b = ((int)rc[xm] + (int)rc[xp]) >> 1;
                            r = ((int)rm[x] + (int)rp[x]) >> 1;
                        } else {
                            b = rc[x];
                            g = ((int)rc[xm] + (int)rc[xp] + (int)rm[x] + (int)rp[x]) >> 2;
                            r = ((int)rm[xm] + (int)rm[xp] + (int)rp[xm] + (int)rp[xp]) >> 2;
                        }
                    } else {
                        if ((x & 1) == 0) {
                            b = rc[x];
                            g = ((int)rc[xm] + (int)rc[xp] + (int)rm[x] + (int)rp[x]) >> 2;
                            r = ((int)rm[xm] + (int)rm[xp] + (int)rp[xm] + (int)rp[xp]) >> 2;
                        } else {
                            g = rc[x];
                            b = ((int)rc[xm] + (int)rc[xp]) >> 1;
                            r = ((int)rm[x] + (int)rp[x]) >> 1;
                        }
                    }
                    dst[0] = lr[r]; dst[1] = lg[g]; dst[2] = lb[b];
                    dst += 3;
                }
            }
        }
    }

    // Diagnostic on frame #15: log Top/Mid/Bot (Y-axis = portrait Right/Center/Left)
    // and Left/Center/Right color balance to diagnose any sensor lens shading.
    if (p->frame_idx == 15 && p->sensor_w >= 64 && p->sensor_h >= 64) {
        uint64_t tmb_sum[3][4] = {{0}}, tmb_cnt[3] = {0};
        for (uint32_t sy = 0; sy + 1 < p->sensor_h; sy += 32) {
            int yz = (sy * 3) / p->sensor_h;
            if (yz > 2) yz = 2;
            memcpy(p->raw_pair, src + (size_t)sy * p->bytesperline, p->bytesperline);
            memcpy(p->raw_pair + p->bytesperline, src + (size_t)(sy + 1) * p->bytesperline, p->bytesperline);
            const uint8_t *dr0 = p->raw_pair;
            const uint8_t *dr1 = p->raw_pair + p->bytesperline;
            for (uint32_t sx = p->sensor_w / 4, bi = (sx / 4) * 5; sx + 3 < (p->sensor_w * 3) / 4; sx += 16, bi += 20) {
                tmb_sum[yz][0] += dr0[bi + 0];
                tmb_sum[yz][1] += dr0[bi + 1];
                tmb_sum[yz][2] += dr1[bi + 0];
                tmb_sum[yz][3] += dr1[bi + 1];
                tmb_cnt[yz]++;
            }
        }
        if (tmb_cnt[0] > 0 && tmb_cnt[1] > 0 && tmb_cnt[2] > 0) {
            ALOGI("[%s] rawTMB T=(%.1f,%.1f,%.1f,%.1f) M=(%.1f,%.1f,%.1f,%.1f) B=(%.1f,%.1f,%.1f,%.1f)",
                  p->prof->label,
                  (double)tmb_sum[0][0]/tmb_cnt[0], (double)tmb_sum[0][1]/tmb_cnt[0], (double)tmb_sum[0][2]/tmb_cnt[0], (double)tmb_sum[0][3]/tmb_cnt[0],
                  (double)tmb_sum[1][0]/tmb_cnt[1], (double)tmb_sum[1][1]/tmb_cnt[1], (double)tmb_sum[1][2]/tmb_cnt[1], (double)tmb_sum[1][3]/tmb_cnt[1],
                  (double)tmb_sum[2][0]/tmb_cnt[2], (double)tmb_sum[2][1]/tmb_cnt[2], (double)tmb_sum[2][2]/tmb_cnt[2], (double)tmb_sum[2][3]/tmb_cnt[2]);
        }
    }

    // 4-way parallel edge-preserving 3x3 bilateral + 2D chroma denoiser for high-ISO OV8856
    // (eliminates grainy TV snow without softening edges), else noise-gated luma unsharp mask.
    if (p->prof->gain == GAIN_OV8856 && p->rgb24_tmp && p->cur_gain >= 1024 && rw >= 64 && rh >= 64) {
        struct denoise_ctx nctx = {
            .src = p->rgb24,
            .dst = p->rgb24_tmp,
            .rw = rw,
            .rh = rh,
            .y_thresh = (p->cur_gain >= 1600) ? 26 : 18,
            .c_thresh = (p->cur_gain >= 1600) ? 48 : 34,
        };
        par_run(denoise_3x3_worker, &nctx);
        uint8_t *swap = p->rgb24;
        p->rgb24 = p->rgb24_tmp;
        p->rgb24_tmp = swap;
    } else if (rw >= 64 && rh >= 64 && rw <= 2400 && p->sw_gain < 2.2f) {
        struct unsharp_ctx uctx = {
            .rgb24 = p->rgb24,
            .rw = rw,
            .rh = rh,
            .gate = (p->sw_gain > 1.3f) ? 8 : 5,
        };
        par_run(unsharp_worker, &uctx);
    }

    if (ioctl(p->video_fd, VIDIOC_QBUF, &buf) < 0) {
        ALOGW("VIDIOC_QBUF re-queue failed: %s", strerror(errno));
    }

    p->has_valid_rgb = true;
    p->frame_idx++;
    camss_af_update(p, req_af_mode, req_af_trigger, req_focus_dist);
    p->last_grab_ms = (uint32_t)(monotonic_ms() - t0);

    // Damped, oscillation-free AE + smooth AWB with 8-frame settle cooldown
    // (exceeds 4-buffer V4L2 ring + 2-frame sensor exposure apply latency).
    if (sample_cnt > 0) {
        float avg_g = (float)sum_g / (float)sample_cnt;
        float avg_r = (float)sum_r / (float)sample_cnt;
        float avg_b = (float)sum_b / (float)sample_cnt;
        p->last_avg_g = avg_g;

        bool fast_start = (p->frame_idx < 24);
        if ((p->frame_idx % (fast_start ? 4 : 8)) == 0 && avg_r > 20.0f && avg_b > 20.0f && avg_g > 20.0f) {
            float tr = (avg_g - 16.0f) / (avg_r - 16.0f);
            float tb = (avg_g - 16.0f) / (avg_b - 16.0f);
            if (tr < 0.85f) tr = 0.85f; else if (tr > 2.2f) tr = 2.2f;
            if (tb < 0.85f) tb = 0.85f; else if (tb > 2.2f) tb = 2.2f;
            float alpha = fast_start ? 0.35f : 0.10f;
            float nr = p->awb_r * (1.0f - alpha) + tr * alpha;
            float nb = p->awb_b * (1.0f - alpha) + tb * alpha;
            if (fabsf(nr - p->awb_r) > 0.015f || fabsf(nb - p->awb_b) > 0.015f) {
                p->awb_r = nr;
                p->awb_b = nb;
                rebuild_color_luts(p);
            }
        }

        if (p->ae_cooldown > 0) {
            p->ae_cooldown--;
        } else if (p->sensor_fd >= 0) {
            float lin_g = (avg_g > 18.0f ? (avg_g - 16.0f) : 2.0f) * p->sw_gain;
            const float target = 62.0f;
            if (lin_g < target * 0.82f || lin_g > target * 1.22f) {
                float raw_ratio = target / lin_g;
                float ratio = fast_start ? raw_ratio : sqrtf(raw_ratio);
                float max_step = fast_start ? 2.20f : 1.30f;
                float min_step = fast_start ? 0.45f : 0.78f;
                if (ratio > max_step) ratio = max_step;
                if (ratio < min_step) ratio = min_step;

                double cur_ag_x = 1.0, cur_dg_x = 1.0, max_ag_x = 15.5, max_dg_x = 3.95;
                switch (p->prof->gain) {
                case GAIN_IMX596:
                    cur_ag_x = 1024.0 / (double)(1024 - p->cur_gain);
                    cur_dg_x = (double)p->cur_dgain / 256.0;
                    max_ag_x = 16.0; max_dg_x = 2.0;
                    break;
                case GAIN_OV64B40:
                    cur_ag_x = (double)p->cur_gain / 256.0;
                    cur_dg_x = (double)p->cur_dgain / 1024.0;
                    max_ag_x = 15.5; max_dg_x = 2.5;
                    break;
                case GAIN_GC02M1:
                    cur_ag_x = (double)p->cur_gain / 1024.0;
                    cur_dg_x = 1.0;
                    max_ag_x = 12.0; max_dg_x = 1.0;
                    break;
                default: // GAIN_OV8856
                    cur_ag_x = (double)p->cur_gain / 128.0;
                    cur_dg_x = (double)p->cur_dgain / 1024.0;
                    max_ag_x = 15.5; max_dg_x = 2.0;
                    break;
                }
                double cur_ev = (double)p->cur_exposure * cur_ag_x * cur_dg_x * (double)p->sw_gain;
                double new_ev = cur_ev * (double)ratio;
                double max_exp_d = (double)p->max_exposure;

                int new_exp, new_gain, new_dgain = p->cur_dgain;
                float new_sw = 1.0f;
                double ag_x = 1.0, dg_x = 1.0;
                if (new_ev <= max_exp_d) {
                    new_exp = (int)(new_ev + 0.5);
                } else if (new_ev <= max_exp_d * max_ag_x) {
                    new_exp = p->max_exposure;
                    ag_x = new_ev / max_exp_d;
                } else if (new_ev <= max_exp_d * max_ag_x * max_dg_x) {
                    new_exp = p->max_exposure;
                    ag_x = max_ag_x;
                    dg_x = new_ev / (max_exp_d * max_ag_x);
                } else {
                    new_exp = p->max_exposure;
                    ag_x = max_ag_x;
                    dg_x = max_dg_x;
                    new_sw = (float)(new_ev / (max_exp_d * max_ag_x * max_dg_x));
                    float max_sw = (p->prof->gain == GAIN_IMX596) ? 1.5f :
                                   (p->prof->gain == GAIN_OV64B40) ? 2.0f : 1.85f;
                    if (new_sw > max_sw) new_sw = max_sw;
                }
                int min_exp = (p->prof->gain == GAIN_IMX596) ? 16 : 8;
                if (new_exp < min_exp) new_exp = min_exp;
                if (new_exp > p->max_exposure) new_exp = p->max_exposure;
                switch (p->prof->gain) {
                case GAIN_IMX596:
                    new_gain = (int)(1024.0 - (1024.0 / ag_x) + 0.5);
                    if (new_gain < 0) new_gain = 0;
                    if (new_gain > 960) new_gain = 960;
                    new_dgain = (int)(dg_x * 256.0 + 0.5);
                    if (new_dgain < 256) new_dgain = 256;
                    if (new_dgain > 512) new_dgain = 512;
                    break;
                case GAIN_OV64B40:
                    new_gain = (int)(ag_x * 256.0 + 0.5);
                    if (new_gain < 256) new_gain = 256;
                    if (new_gain > 3968) new_gain = 3968;
                    new_dgain = (int)(dg_x * 1024.0 + 0.5);
                    if (new_dgain < 1024) new_dgain = 1024;
                    if (new_dgain > 2560) new_dgain = 2560;
                    break;
                case GAIN_GC02M1:
                    new_gain = (int)(ag_x * 1024.0 + 0.5);
                    if (new_gain < 1024) new_gain = 1024;
                    if (new_gain > 12288) new_gain = 12288;
                    new_dgain = 0;
                    break;
                default:
                    new_gain = (int)(ag_x * 128.0 + 0.5);
                    if (new_gain < 128) new_gain = 128;
                    if (new_gain > 1984) new_gain = 1984;
                    new_dgain = (int)(dg_x * 1024.0 + 0.5);
                    if (new_dgain < 1024) new_dgain = 1024;
                    if (new_dgain > 2048) new_dgain = 2048;
                    break;
                }

                bool hw_changed = false;
                if (new_exp != p->cur_exposure) {
                    if (p->prof->gain == GAIN_OV64B40) {
                        int new_vts = (new_exp > 3624) ? (new_exp + 24) : 3636;
                        int new_vb = new_vts - 3472;
                        if (new_vb > p->cur_vblank) {
                            p->cur_vblank = new_vb;
                            camss_set_ctrl(p->sensor_fd, V4L2_CID_VBLANK, new_vb);
                        }
                        p->cur_exposure = new_exp;
                        camss_set_ctrl(p->sensor_fd, V4L2_CID_EXPOSURE, new_exp);
                        if (new_vb < p->cur_vblank) {
                            p->cur_vblank = new_vb;
                            camss_set_ctrl(p->sensor_fd, V4L2_CID_VBLANK, new_vb);
                        }
                    } else if (p->prof->gain == GAIN_OV8856 && p->sensor_w == p->prof->pref_w) {
                        int new_vts = (new_exp > 2480) ? (new_exp + 8) : 2488;
                        int new_vb = new_vts - 2464;
                        if (new_vb > p->cur_vblank) {
                            p->cur_vblank = new_vb;
                            camss_set_ctrl(p->sensor_fd, V4L2_CID_VBLANK, new_vb);
                        }
                        p->cur_exposure = new_exp;
                        camss_set_ctrl(p->sensor_fd, V4L2_CID_EXPOSURE, new_exp);
                        if (new_vb < p->cur_vblank) {
                            p->cur_vblank = new_vb;
                            camss_set_ctrl(p->sensor_fd, V4L2_CID_VBLANK, new_vb);
                        }
                    } else {
                        p->cur_exposure = new_exp;
                        camss_set_ctrl(p->sensor_fd, V4L2_CID_EXPOSURE, new_exp);
                    }
                    hw_changed = true;
                }
                if (new_gain != p->cur_gain) {
                    p->cur_gain = new_gain;
                    camss_set_ctrl(p->sensor_fd, V4L2_CID_ANALOGUE_GAIN, new_gain);
                    hw_changed = true;
                }
                if (p->prof->gain != GAIN_GC02M1 && new_dgain != p->cur_dgain) {
                    p->cur_dgain = new_dgain;
                    camss_set_ctrl(p->sensor_fd, V4L2_CID_DIGITAL_GAIN, new_dgain);
                    hw_changed = true;
                }
                if (fabsf(new_sw - p->sw_gain) > 0.03f) {
                    p->sw_gain = new_sw;
                    rebuild_color_luts(p);
                }
                if (hw_changed) p->ae_cooldown = fast_start ? 3 : 8;
            }
        }
    }
    return 0;
}

static void compute_crop_and_xmap(int src_w, int src_h, int dst_w, int dst_h,
                                  float digital_zoom,
                                  int *crop_x0, int *crop_y0, int *crop_w, int *crop_h,
                                  uint16_t *x_idx, uint8_t *x_w1) {
    // Aspect-preserving center crop from src_w x src_h
    if ((int64_t)dst_w * src_h > (int64_t)dst_h * src_w) {
        *crop_w = src_w;
        *crop_h = (int)(((int64_t)src_w * dst_h) / dst_w);
        if (*crop_h < 2) *crop_h = 2;
        if (*crop_h > src_h) *crop_h = src_h;
    } else {
        *crop_h = src_h;
        *crop_w = (int)(((int64_t)src_h * dst_w) / dst_h);
        if (*crop_w < 2) *crop_w = 2;
        if (*crop_w > src_w) *crop_w = src_w;
    }
    if (digital_zoom > 1.01f) {
        if (digital_zoom > 4.0f) digital_zoom = 4.0f;
        *crop_w = (int)((float)(*crop_w) / digital_zoom + 0.5f);
        *crop_h = (int)((float)(*crop_h) / digital_zoom + 0.5f);
        if (*crop_w < 16) *crop_w = 16;
        if (*crop_h < 16) *crop_h = 16;
    }
    *crop_x0 = (src_w - *crop_w) / 2;
    *crop_y0 = (src_h - *crop_h) / 2;
    int denom = (dst_w > 1) ? (dst_w - 1) : 1;
    int max_x = *crop_x0 + *crop_w - 2;
    if (max_x < 0) max_x = 0;
    for (int x = 0; x < dst_w; x++) {
        int fp = (int)(((int64_t)x * (*crop_w - 1) * 256) / denom);
        int ix = *crop_x0 + (fp >> 8);
        int w1 = fp & 255;
        if (ix > max_x) { ix = max_x; w1 = 255; }
        x_idx[x] = (uint16_t)ix;
        x_w1[x] = (uint8_t)w1;
    }
}

static inline void bilinear_rgb_px(const uint8_t *r0, const uint8_t *r1,
                                   int ix, int wx1, int wy0, int wy1,
                                   uint8_t *out_r, uint8_t *out_g, uint8_t *out_b) {
    const uint8_t *p00 = r0 + ix * 3;
    const uint8_t *p10 = p00 + 3;
    const uint8_t *p01 = r1 + ix * 3;
    const uint8_t *p11 = p01 + 3;
    int wx0 = 256 - wx1;
    int top_r = p00[0] * wx0 + p10[0] * wx1;
    int bot_r = p01[0] * wx0 + p11[0] * wx1;
    int top_g = p00[1] * wx0 + p10[1] * wx1;
    int bot_g = p01[1] * wx0 + p11[1] * wx1;
    int top_b = p00[2] * wx0 + p10[2] * wx1;
    int bot_b = p01[2] * wx0 + p11[2] * wx1;
    *out_r = (uint8_t)((top_r * wy0 + bot_r * wy1 + 32768) >> 16);
    *out_g = (uint8_t)((top_g * wy0 + bot_g * wy1 + 32768) >> 16);
    *out_b = (uint8_t)((top_b * wy0 + bot_b * wy1 + 32768) >> 16);
}

struct render_ycbcr_ctx {
    const uint8_t *rgb24;
    int rw, rh, w, h, crop_y0, crop_h, y_denom;
    const uint16_t *x_idx;
    const uint8_t *x_w1;
    struct android_ycbcr ycbcr;
};

static void render_ycbcr_worker(int tid, int nthreads, void *arg) {
    const struct render_ycbcr_ctx *c = (const struct render_ycbcr_ctx *)arg;
    const int pairs = c->h / 2;
    const int y0 = ((pairs * tid) / nthreads) * 2;
    const int y1 = (tid == nthreads - 1) ? c->h : ((pairs * (tid + 1)) / nthreads) * 2;
    uint8_t *y_base = (uint8_t *)c->ycbcr.y;
    uint8_t *cb_base = (uint8_t *)c->ycbcr.cb;
    uint8_t *cr_base = (uint8_t *)c->ycbcr.cr;
    for (int y = y0; y < y1; y++) {
        int yfp = (int)(((int64_t)y * (c->crop_h - 1) * 256) / c->y_denom);
        int sy0 = c->crop_y0 + (yfp >> 8);
        int wy1 = yfp & 255;
        if (sy0 >= c->rh - 1) { sy0 = c->rh - 2; wy1 = 255; }
        int wy0 = 256 - wy1;
        const uint8_t *sr0 = c->rgb24 + (size_t)sy0 * (size_t)c->rw * 3;
        const uint8_t *sr1 = sr0 + (size_t)c->rw * 3;
        uint8_t *y_row = y_base + (size_t)y * c->ycbcr.ystride;
        if ((y & 1) == 0) {
            uint8_t *cb_row = cb_base + (size_t)(y >> 1) * c->ycbcr.cstride;
            uint8_t *cr_row = cr_base + (size_t)(y >> 1) * c->ycbcr.cstride;
            for (int x = 0; x < c->w; x++) {
                uint8_t r, g, b;
                bilinear_rgb_px(sr0, sr1, c->x_idx[x], c->x_w1[x], wy0, wy1, &r, &g, &b);
                y_row[x] = (uint8_t)((77 * r + 150 * g + 29 * b) >> 8);
                if ((x & 1) == 0) {
                    int uv = ((-43 * r - 85 * g + 128 * b) >> 8) + 128;
                    int vv = ((128 * r - 107 * g - 21 * b) >> 8) + 128;
                    if (uv < 0) uv = 0; else if (uv > 255) uv = 255;
                    if (vv < 0) vv = 0; else if (vv > 255) vv = 255;
                    size_t coff = (size_t)(x >> 1) * c->ycbcr.chroma_step;
                    cb_row[coff] = (uint8_t)uv;
                    cr_row[coff] = (uint8_t)vv;
                }
            }
        } else {
            for (int x = 0; x < c->w; x++) {
                uint8_t r, g, b;
                bilinear_rgb_px(sr0, sr1, c->x_idx[x], c->x_w1[x], wy0, wy1, &r, &g, &b);
                y_row[x] = (uint8_t)((77 * r + 150 * g + 29 * b) >> 8);
            }
        }
    }
}

struct render_rgba_ctx {
    const uint8_t *rgb24;
    uint8_t *dst;
    size_t row_bytes;
    int rw, rh, w, h, crop_y0, crop_h, y_denom;
    const uint16_t *x_idx;
    const uint8_t *x_w1;
};

static void render_rgba_worker(int tid, int nthreads, void *arg) {
    const struct render_rgba_ctx *c = (const struct render_rgba_ctx *)arg;
    const int y0 = (c->h * tid) / nthreads;
    const int y1 = (c->h * (tid + 1)) / nthreads;
    for (int y = y0; y < y1; y++) {
        int yfp = (int)(((int64_t)y * (c->crop_h - 1) * 256) / c->y_denom);
        int sy0 = c->crop_y0 + (yfp >> 8);
        int wy1 = yfp & 255;
        if (sy0 >= c->rh - 1) { sy0 = c->rh - 2; wy1 = 255; }
        int wy0 = 256 - wy1;
        const uint8_t *sr0 = c->rgb24 + (size_t)sy0 * (size_t)c->rw * 3;
        const uint8_t *sr1 = sr0 + (size_t)c->rw * 3;
        uint8_t *row = c->dst + (size_t)y * c->row_bytes;
        for (int x = 0; x < c->w; x++) {
            uint8_t r, g, b;
            bilinear_rgb_px(sr0, sr1, c->x_idx[x], c->x_w1[x], wy0, wy1, &r, &g, &b);
            row[x * 4 + 0] = r;
            row[x * 4 + 1] = g;
            row[x * 4 + 2] = b;
            row[x * 4 + 3] = 255;
        }
    }
}

static void render_to_buffer(struct camss_pipe *pipe, const camera3_stream_buffer_t *sb,
                             float digital_zoom) {
    camera3_stream_t *st = sb->stream;
    buffer_handle_t handle = *sb->buffer;
    void *gbm = fn_gbm_get_instance();
    struct android_rect bounds = { 0, 0, (int32_t)st->width, (int32_t)st->height };
    int w = (int)st->width;
    int h = (int)st->height;
    int rw = (int)pipe->rgb_w;
    int rh = (int)pipe->rgb_h;
    if (w <= 0 || h <= 0 || w > 2400 || !pipe->rgb24 || rw < 2 || rh < 2) return;
    uint64_t t0 = monotonic_ms();
    bool log_this = (pipe->frame_idx == 1 || (pipe->frame_idx % 120) == 0);

    int crop_x0, crop_y0, crop_w, crop_h;
    uint16_t x_idx[2400];
    uint8_t x_w1[2400];
    compute_crop_and_xmap(rw, rh, w, h, digital_zoom,
                          &crop_x0, &crop_y0, &crop_w, &crop_h, x_idx, x_w1);
    int y_denom = (h > 1) ? (h - 1) : 1;

    if (st->format == HAL_PIXEL_FORMAT_BLOB) {
        uint64_t blob_sz = 0;
        if (!fn_gbm_get_width || fn_gbm_get_width(gbm, handle, &blob_sz) != 0 || blob_sz < 4096) {
            blob_sz = 2 * 1024 * 1024;
        }
        struct android_rect blob_bounds = { 0, 0, (int32_t)blob_sz, 1 };
        void *vaddr = NULL;
        int lrc = fn_gbm_lock(gbm, handle, GRALLOC_USAGE_SW_WRITE_OFTEN, &blob_bounds, &vaddr);
        if (lrc != 0 || !vaddr) {
            ALOGE("[%s] BLOB lock failed (rc=%d blob_sz=%llu)", pipe->prof->label, lrc, (unsigned long long)blob_sz);
            return;
        }
        uint8_t *yp = malloc((size_t)w * h);
        uint8_t *up = malloc((size_t)(w / 2) * (h / 2));
        uint8_t *vp = malloc((size_t)(w / 2) * (h / 2));
        if (yp && up && vp) {
            for (int y = 0; y < h; y++) {
                int yfp = (int)(((int64_t)y * (crop_h - 1) * 256) / y_denom);
                int sy0 = crop_y0 + (yfp >> 8);
                int wy1 = yfp & 255;
                if (sy0 >= rh - 1) { sy0 = rh - 2; wy1 = 255; }
                int wy0 = 256 - wy1;
                const uint8_t *sr0 = pipe->rgb24 + (size_t)sy0 * (size_t)rw * 3;
                const uint8_t *sr1 = sr0 + (size_t)rw * 3;
                uint8_t *y_row = yp + (size_t)y * w;
                for (int x = 0; x < w; x++) {
                    uint8_t r, g, b;
                    bilinear_rgb_px(sr0, sr1, x_idx[x], x_w1[x], wy0, wy1, &r, &g, &b);
                    y_row[x] = (uint8_t)((77 * r + 150 * g + 29 * b) >> 8);
                    if ((y & 1) == 0 && (x & 1) == 0) {
                        int uv = ((-43 * r - 85 * g + 128 * b) >> 8) + 128;
                        int vv = ((128 * r - 107 * g - 21 * b) >> 8) + 128;
                        if (uv < 0) uv = 0; else if (uv > 255) uv = 255;
                        if (vv < 0) vv = 0; else if (vv > 255) vv = 255;
                        int ci = (y / 2) * (w / 2) + (x / 2);
                        up[ci] = (uint8_t)uv;
                        vp[ci] = (uint8_t)vv;
                    }
                }
            }
            size_t max_jpeg = (size_t)blob_sz - sizeof(camera3_jpeg_blob_t);
            size_t jsz = encode_yuv420_to_jpeg(yp, up, vp, w, h, pipe->prof->exif_ori, (uint8_t *)vaddr, max_jpeg);
            camera3_jpeg_blob_t blob = {
                .jpeg_blob_id = CAMERA3_JPEG_BLOB_ID,
                .jpeg_size = (uint32_t)jsz,
            };
            memcpy((uint8_t *)vaddr + blob_sz - sizeof(blob), &blob, sizeof(blob));
            ALOGI("[%s] Encoded JPEG %dx%d -> %zu bytes (blob_sz=%llu)",
                  pipe->prof->label, w, h, jsz, (unsigned long long)blob_sz);
        }
        free(yp); free(up); free(vp);
        int fence = -1;
        fn_gbm_unlock(gbm, handle, &fence);
        if (fence >= 0) close(fence);
        return;
    }

    uint32_t fourcc = 0;
    uint64_t modifier = 0;
    if (log_this) {
        if (fn_gbm_get_fourcc) fn_gbm_get_fourcc(gbm, handle, &fourcc);
        if (fn_gbm_get_modifier) fn_gbm_get_modifier(gbm, handle, &modifier);
    }

    struct android_ycbcr ycbcr;
    memset(&ycbcr, 0, sizeof(ycbcr));
    if (st->format != HAL_PIXEL_FORMAT_RGBA_8888 && st->format != HAL_PIXEL_FORMAT_RGBX_8888 &&
        fn_gbm_lock_ycbcr(gbm, handle, GRALLOC_USAGE_SW_WRITE_OFTEN, &bounds, &ycbcr) == 0 &&
        ycbcr.y && ycbcr.cb && ycbcr.cr) {
        struct render_ycbcr_ctx yctx = {
            .rgb24 = pipe->rgb24, .rw = rw, .rh = rh, .w = w, .h = h,
            .crop_y0 = crop_y0, .crop_h = crop_h, .y_denom = y_denom,
            .x_idx = x_idx, .x_w1 = x_w1, .ycbcr = ycbcr,
        };
        par_run(render_ycbcr_worker, &yctx);
        int fence = -1;
        fn_gbm_unlock(gbm, handle, &fence);
        if (fence >= 0) close(fence);
        if (log_this) {
            ALOGI("[%s] frame #%u YCbCr %dx%d fmt=0x%x 4cc=0x%x ystr=%zu grab=%ums ren=%ums G=%.1f exp=%d ag=%d dg=%d sw=%.2f af=%d",
                  pipe->prof->label, pipe->frame_idx, w, h, st->format, fourcc,
                  ycbcr.ystride, pipe->last_grab_ms, (unsigned)(monotonic_ms() - t0),
                  pipe->last_avg_g, pipe->cur_exposure, pipe->cur_gain, pipe->cur_dgain, pipe->sw_gain, pipe->focus_pos);
        }
        return;
    }

    void *vaddr = NULL;
    if (fn_gbm_lock(gbm, handle, GRALLOC_USAGE_SW_WRITE_OFTEN, &bounds, &vaddr) == 0 && vaddr) {
        size_t row_bytes = (size_t)w * 4;
        // minigbm cros_gralloc_handle carries exact GPU-aligned plane strides[0] right after fds[5].
        // Using strides[0] prevents column skew on non-64px-aligned widths like 1440x1080.
        struct __attribute__((packed)) cros_gralloc_handle_prefix {
            int32_t version, num_fds, num_ints;
            int32_t fds[5];
            uint32_t strides[4];
            uint32_t offsets[4];
            uint32_t sizes[4];
            uint32_t id, width, height, format, tiling;
            uint64_t format_modifier, use_flags;
            uint32_t magic, pixel_stride;
            int32_t droid_format;
            int64_t usage;
            uint32_t num_planes;
        };
        const struct cros_gralloc_handle_prefix *ch =
            (const struct cros_gralloc_handle_prefix *)handle;
        if (ch && ch->num_fds >= 1 && ch->num_fds <= 5 &&
            ch->width == (uint32_t)w && ch->height == (uint32_t)h &&
            ch->strides[0] >= (uint32_t)w * 4u && ch->strides[0] <= (uint32_t)w * 8u) {
            row_bytes = (size_t)ch->strides[0];
        } else {
            uint64_t alloc_sz = 0;
            if (fn_gbm_get_alloc_size && fn_gbm_get_alloc_size(gbm, handle, &alloc_sz) == 0 &&
                alloc_sz >= (uint64_t)row_bytes * (uint64_t)h && (alloc_sz % (uint64_t)h) == 0) {
                size_t derived = (size_t)(alloc_sz / (uint64_t)h);
                if (derived >= row_bytes && derived <= row_bytes + 512) row_bytes = derived;
            }
        }
        struct render_rgba_ctx rctx = {
            .rgb24 = pipe->rgb24, .dst = (uint8_t *)vaddr, .row_bytes = row_bytes,
            .rw = rw, .rh = rh, .w = w, .h = h,
            .crop_y0 = crop_y0, .crop_h = crop_h, .y_denom = y_denom,
            .x_idx = x_idx, .x_w1 = x_w1,
        };
        par_run(render_rgba_worker, &rctx);
        int fence = -1;
        fn_gbm_unlock(gbm, handle, &fence);
        if (fence >= 0) close(fence);
        if (log_this) {
            ALOGI("[%s] frame #%u RGBA %dx%d fmt=0x%x 4cc=0x%x mod=0x%llx rb=%zu grab=%ums ren=%ums G=%.1f exp=%d ag=%d dg=%d sw=%.2f af=%d",
                  pipe->prof->label, pipe->frame_idx, w, h, st->format, fourcc,
                  (unsigned long long)modifier, row_bytes, pipe->last_grab_ms,
                  (unsigned)(monotonic_ms() - t0),
                  pipe->last_avg_g, pipe->cur_exposure, pipe->cur_gain, pipe->cur_dgain, pipe->sw_gain, pipe->focus_pos);
        }
    } else {
        ALOGE("[%s] Failed to lock buffer (format=0x%x %dx%d)", pipe->prof->label, st->format, w, h);
    }
}

// --- Xiaomi / QCOM Vendor Tags (for MIUI Camera / CameraCapabilities) ---

#define VTAG_TYPE_BYTE  0
#define VTAG_TYPE_INT32 1

#define VTAG_XIAOMI_ROLE_CAMERA_ID    0x80000000u
#define VTAG_XIAOMI_SCALER_CFGS       0x80010000u
#define VTAG_XIAOMI_SCALER_LIMIT_CFGS 0x80010001u
#define VTAG_XIAOMI_FEAT_VIDEO_BOKEH  0x80020000u
#define VTAG_XIAOMI_FEAT_QCFA         0x80020001u
#define VTAG_XIAOMI_FEAT_SUPERNIGHT   0x80020002u
#define VTAG_QCOM_LOGICAL_CAM_TYPE    0x80030000u
#define VTAG_XIAOMI_SESS_CLIENT_NAME  0x80040000u
#define VTAG_XIAOMI_SESS_OPERATION    0x80040001u

struct munch_vtag_def {
    uint32_t tag;
    const char *section;
    const char *name;
    int type;
};

static const struct munch_vtag_def kVendorTags[] = {
    { VTAG_XIAOMI_ROLE_CAMERA_ID,    "com.xiaomi.cameraid.role",              "cameraId",                         VTAG_TYPE_INT32 },
    { VTAG_XIAOMI_SCALER_CFGS,       "xiaomi.scaler",                         "availableStreamConfigurations",    VTAG_TYPE_INT32 },
    { VTAG_XIAOMI_SCALER_LIMIT_CFGS, "xiaomi.scaler",                         "availableLimitStreamConfigurations", VTAG_TYPE_INT32 },
    { VTAG_XIAOMI_FEAT_VIDEO_BOKEH,  "com.xiaomi.camera.supportedfeatures",   "videoBokeh",                       VTAG_TYPE_BYTE  },
    { VTAG_XIAOMI_FEAT_QCFA,         "com.xiaomi.camera.supportedfeatures",   "isQcfaSensor",                     VTAG_TYPE_BYTE  },
    { VTAG_XIAOMI_FEAT_SUPERNIGHT,   "com.xiaomi.camera.supportedfeatures",   "superNight",                       VTAG_TYPE_BYTE  },
    { VTAG_QCOM_LOGICAL_CAM_TYPE,    "org.codeaurora.qcamera3.logicalCameraType", "logical_camera_type",          VTAG_TYPE_BYTE  },
    { VTAG_XIAOMI_SESS_CLIENT_NAME,  "com.xiaomi.sessionparams",              "clientName",                       VTAG_TYPE_BYTE  },
    { VTAG_XIAOMI_SESS_OPERATION,    "com.xiaomi.sessionparams",              "operation",                        VTAG_TYPE_INT32 },
};

static const int kNumVendorTags = (int)(sizeof(kVendorTags) / sizeof(kVendorTags[0]));

static int vtag_get_tag_count(const vendor_tag_ops_t *v) {
    (void)v;
    return kNumVendorTags;
}

static void vtag_get_all_tags(const vendor_tag_ops_t *v, uint32_t *tag_array) {
    (void)v;
    if (!tag_array) return;
    for (int i = 0; i < kNumVendorTags; i++) tag_array[i] = kVendorTags[i].tag;
}

static const char *vtag_get_section_name(const vendor_tag_ops_t *v, uint32_t tag) {
    (void)v;
    for (int i = 0; i < kNumVendorTags; i++) {
        if (kVendorTags[i].tag == tag) return kVendorTags[i].section;
    }
    return NULL;
}

static const char *vtag_get_tag_name(const vendor_tag_ops_t *v, uint32_t tag) {
    (void)v;
    for (int i = 0; i < kNumVendorTags; i++) {
        if (kVendorTags[i].tag == tag) return kVendorTags[i].name;
    }
    return NULL;
}

static int vtag_get_tag_type(const vendor_tag_ops_t *v, uint32_t tag) {
    (void)v;
    for (int i = 0; i < kNumVendorTags; i++) {
        if (kVendorTags[i].tag == tag) return kVendorTags[i].type;
    }
    return -1;
}

static void mod_get_vendor_tag_ops(vendor_tag_ops_t *ops) {
    if (!ops) return;
    memset(ops, 0, sizeof(*ops));
    ops->get_tag_count = vtag_get_tag_count;
    ops->get_all_tags = vtag_get_all_tags;
    ops->get_section_name = vtag_get_section_name;
    ops->get_tag_name = vtag_get_tag_name;
    ops->get_tag_type = vtag_get_tag_type;
    ALOGI("get_vendor_tag_ops registered (%d Xiaomi/QCOM vendor tags)", kNumVendorTags);
}

// --- Static metadata & default request templates ---

#define ANDROID_JPEG_MAX_SIZE (ACAMERA_JPEG_START + 8)
#define ANDROID_REQUEST_MAX_NUM_INPUT_STREAMS (ACAMERA_REQUEST_START + 8)

static camera_metadata_t *g_static_meta[MAX_CAMERAS] = { NULL };
static camera_metadata_t *g_templates[MAX_CAMERAS][7] = { { NULL } };

static void add_u8(camera_metadata_t *m, uint32_t tag, const uint8_t *v, size_t n) {
    fn_add_meta(m, tag, v, n);
}
static void add_i32(camera_metadata_t *m, uint32_t tag, const int32_t *v, size_t n) {
    fn_add_meta(m, tag, v, n);
}
static void add_i64(camera_metadata_t *m, uint32_t tag, const int64_t *v, size_t n) {
    fn_add_meta(m, tag, v, n);
}
static void add_f32(camera_metadata_t *m, uint32_t tag, const float *v, size_t n) {
    fn_add_meta(m, tag, v, n);
}

static camera_metadata_t *build_static_metadata(int cam_id) {
    if (cam_id < 0 || cam_id >= g_num_cameras || !g_cam_map[cam_id]) return NULL;
    if (g_static_meta[cam_id]) return g_static_meta[cam_id];
    const struct cam_profile *prof = g_cam_map[cam_id];
    camera_metadata_t *m = fn_alloc_meta(256, 12288);
    if (!m) return NULL;

    uint8_t hw_level = ACAMERA_INFO_SUPPORTED_HARDWARE_LEVEL_LIMITED;
    add_u8(m, ACAMERA_INFO_SUPPORTED_HARDWARE_LEVEL, &hw_level, 1);

    uint8_t facing = prof->facing_meta;
    add_u8(m, ACAMERA_LENS_FACING, &facing, 1);

    int32_t orientation = prof->orientation;
    add_i32(m, ACAMERA_SENSOR_ORIENTATION, &orientation, 1);

    uint8_t ts_src = ACAMERA_SENSOR_INFO_TIMESTAMP_SOURCE_UNKNOWN;
    add_u8(m, ACAMERA_SENSOR_INFO_TIMESTAMP_SOURCE, &ts_src, 1);

    int32_t active_arr[4] = { 0, 0, prof->active_w, prof->active_h };
    add_i32(m, ACAMERA_SENSOR_INFO_ACTIVE_ARRAY_SIZE, active_arr, 4);
    int32_t pixel_arr[2] = { prof->active_w, prof->active_h };
    add_i32(m, ACAMERA_SENSOR_INFO_PIXEL_ARRAY_SIZE, pixel_arr, 2);
    float phys_sz[2] = { prof->phys_w, prof->phys_h };
    add_f32(m, ACAMERA_SENSOR_INFO_PHYSICAL_SIZE, phys_sz, 2);

    if (prof->active_w >= 1920) {
        int32_t stream_cfgs[] = {
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 1920, 1080, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 1600, 1200, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 1600,  720, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 1440, 1080, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 1280,  960, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 1280,  720, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED,  640,  480, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
            HAL_PIXEL_FORMAT_YCbCr_420_888,          1920, 1080, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
            HAL_PIXEL_FORMAT_YCbCr_420_888,          1600, 1200, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
            HAL_PIXEL_FORMAT_YCbCr_420_888,          1440, 1080, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
            HAL_PIXEL_FORMAT_YCbCr_420_888,          1280,  960, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
            HAL_PIXEL_FORMAT_YCbCr_420_888,          1280,  720, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
            HAL_PIXEL_FORMAT_YCbCr_420_888,           640,  480, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
            HAL_PIXEL_FORMAT_BLOB,                   2312, 1736, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
            HAL_PIXEL_FORMAT_BLOB,                   1920, 1080, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
            HAL_PIXEL_FORMAT_BLOB,                   1600, 1200, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
            HAL_PIXEL_FORMAT_BLOB,                   1440, 1080, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
            HAL_PIXEL_FORMAT_BLOB,                   1280,  960, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
            HAL_PIXEL_FORMAT_BLOB,                   1280,  720, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
            HAL_PIXEL_FORMAT_BLOB,                    640,  480, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
        };
        add_i32(m, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS,
                stream_cfgs, sizeof(stream_cfgs) / sizeof(stream_cfgs[0]));
        add_i32(m, VTAG_XIAOMI_SCALER_CFGS,
                stream_cfgs, sizeof(stream_cfgs) / sizeof(stream_cfgs[0]));
        add_i32(m, VTAG_XIAOMI_SCALER_LIMIT_CFGS,
                stream_cfgs, sizeof(stream_cfgs) / sizeof(stream_cfgs[0]));
        int64_t min_durs[] = {
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 1920, 1080, 33333333LL,
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 1600, 1200, 33333333LL,
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 1600,  720, 33333333LL,
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 1440, 1080, 33333333LL,
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 1280,  960, 33333333LL,
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 1280,  720, 33333333LL,
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED,  640,  480, 33333333LL,
            HAL_PIXEL_FORMAT_YCbCr_420_888,          1920, 1080, 33333333LL,
            HAL_PIXEL_FORMAT_YCbCr_420_888,          1600, 1200, 33333333LL,
            HAL_PIXEL_FORMAT_YCbCr_420_888,          1440, 1080, 33333333LL,
            HAL_PIXEL_FORMAT_YCbCr_420_888,          1280,  960, 33333333LL,
            HAL_PIXEL_FORMAT_YCbCr_420_888,          1280,  720, 33333333LL,
            HAL_PIXEL_FORMAT_YCbCr_420_888,           640,  480, 33333333LL,
            HAL_PIXEL_FORMAT_BLOB,                   2312, 1736, 66666666LL,
            HAL_PIXEL_FORMAT_BLOB,                   1920, 1080, 66666666LL,
            HAL_PIXEL_FORMAT_BLOB,                   1600, 1200, 66666666LL,
            HAL_PIXEL_FORMAT_BLOB,                   1440, 1080, 66666666LL,
            HAL_PIXEL_FORMAT_BLOB,                   1280,  960, 66666666LL,
            HAL_PIXEL_FORMAT_BLOB,                   1280,  720, 66666666LL,
            HAL_PIXEL_FORMAT_BLOB,                    640,  480, 66666666LL,
        };
        add_i64(m, ACAMERA_SCALER_AVAILABLE_MIN_FRAME_DURATIONS,
                min_durs, sizeof(min_durs) / sizeof(min_durs[0]));
        int64_t stall_durs[] = {
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 1920, 1080, 0LL,
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 1600, 1200, 0LL,
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 1600,  720, 0LL,
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 1440, 1080, 0LL,
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 1280,  960, 0LL,
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 1280,  720, 0LL,
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED,  640,  480, 0LL,
            HAL_PIXEL_FORMAT_YCbCr_420_888,          1920, 1080, 0LL,
            HAL_PIXEL_FORMAT_YCbCr_420_888,          1600, 1200, 0LL,
            HAL_PIXEL_FORMAT_YCbCr_420_888,          1440, 1080, 0LL,
            HAL_PIXEL_FORMAT_YCbCr_420_888,          1280,  960, 0LL,
            HAL_PIXEL_FORMAT_YCbCr_420_888,          1280,  720, 0LL,
            HAL_PIXEL_FORMAT_YCbCr_420_888,           640,  480, 0LL,
            HAL_PIXEL_FORMAT_BLOB,                   2312, 1736, 200000000LL,
            HAL_PIXEL_FORMAT_BLOB,                   1920, 1080, 200000000LL,
            HAL_PIXEL_FORMAT_BLOB,                   1600, 1200, 200000000LL,
            HAL_PIXEL_FORMAT_BLOB,                   1440, 1080, 200000000LL,
            HAL_PIXEL_FORMAT_BLOB,                   1280,  960, 200000000LL,
            HAL_PIXEL_FORMAT_BLOB,                   1280,  720, 200000000LL,
            HAL_PIXEL_FORMAT_BLOB,                    640,  480, 200000000LL,
        };
        add_i64(m, ACAMERA_SCALER_AVAILABLE_STALL_DURATIONS,
                stall_durs, sizeof(stall_durs) / sizeof(stall_durs[0]));
    } else if (prof->active_w >= 1600) {
        int32_t stream_cfgs[] = {
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 1600, 1200, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 1280,  960, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 1280,  720, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED,  640,  480, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
            HAL_PIXEL_FORMAT_YCbCr_420_888,          1600, 1200, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
            HAL_PIXEL_FORMAT_YCbCr_420_888,          1280,  960, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
            HAL_PIXEL_FORMAT_YCbCr_420_888,          1280,  720, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
            HAL_PIXEL_FORMAT_YCbCr_420_888,           640,  480, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
            HAL_PIXEL_FORMAT_BLOB,                   1600, 1200, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
            HAL_PIXEL_FORMAT_BLOB,                   1280,  960, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
            HAL_PIXEL_FORMAT_BLOB,                   1280,  720, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
            HAL_PIXEL_FORMAT_BLOB,                    640,  480, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
        };
        add_i32(m, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS,
                stream_cfgs, sizeof(stream_cfgs) / sizeof(stream_cfgs[0]));
        add_i32(m, VTAG_XIAOMI_SCALER_CFGS,
                stream_cfgs, sizeof(stream_cfgs) / sizeof(stream_cfgs[0]));
        add_i32(m, VTAG_XIAOMI_SCALER_LIMIT_CFGS,
                stream_cfgs, sizeof(stream_cfgs) / sizeof(stream_cfgs[0]));
        int64_t min_durs[] = {
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 1600, 1200, 33333333LL,
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 1280,  960, 33333333LL,
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 1280,  720, 33333333LL,
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED,  640,  480, 33333333LL,
            HAL_PIXEL_FORMAT_YCbCr_420_888,          1600, 1200, 33333333LL,
            HAL_PIXEL_FORMAT_YCbCr_420_888,          1280,  960, 33333333LL,
            HAL_PIXEL_FORMAT_YCbCr_420_888,          1280,  720, 33333333LL,
            HAL_PIXEL_FORMAT_YCbCr_420_888,           640,  480, 33333333LL,
            HAL_PIXEL_FORMAT_BLOB,                   1600, 1200, 66666666LL,
            HAL_PIXEL_FORMAT_BLOB,                   1280,  960, 66666666LL,
            HAL_PIXEL_FORMAT_BLOB,                   1280,  720, 66666666LL,
            HAL_PIXEL_FORMAT_BLOB,                    640,  480, 66666666LL,
        };
        add_i64(m, ACAMERA_SCALER_AVAILABLE_MIN_FRAME_DURATIONS,
                min_durs, sizeof(min_durs) / sizeof(min_durs[0]));
        int64_t stall_durs[] = {
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 1600, 1200, 0LL,
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 1280,  960, 0LL,
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 1280,  720, 0LL,
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED,  640,  480, 0LL,
            HAL_PIXEL_FORMAT_YCbCr_420_888,          1600, 1200, 0LL,
            HAL_PIXEL_FORMAT_YCbCr_420_888,          1280,  960, 0LL,
            HAL_PIXEL_FORMAT_YCbCr_420_888,          1280,  720, 0LL,
            HAL_PIXEL_FORMAT_YCbCr_420_888,           640,  480, 0LL,
            HAL_PIXEL_FORMAT_BLOB,                   1600, 1200, 200000000LL,
            HAL_PIXEL_FORMAT_BLOB,                   1280,  960, 200000000LL,
            HAL_PIXEL_FORMAT_BLOB,                   1280,  720, 200000000LL,
            HAL_PIXEL_FORMAT_BLOB,                    640,  480, 200000000LL,
        };
        add_i64(m, ACAMERA_SCALER_AVAILABLE_STALL_DURATIONS,
                stall_durs, sizeof(stall_durs) / sizeof(stall_durs[0]));
    } else {
        int32_t stream_cfgs[] = {
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 1280,  960, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 1280,  720, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED,  640,  480, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
            HAL_PIXEL_FORMAT_YCbCr_420_888,          1280,  960, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
            HAL_PIXEL_FORMAT_YCbCr_420_888,          1280,  720, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
            HAL_PIXEL_FORMAT_YCbCr_420_888,           640,  480, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
            HAL_PIXEL_FORMAT_BLOB,                   1280,  960, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
            HAL_PIXEL_FORMAT_BLOB,                   1280,  720, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
            HAL_PIXEL_FORMAT_BLOB,                    640,  480, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
        };
        add_i32(m, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS,
                stream_cfgs, sizeof(stream_cfgs) / sizeof(stream_cfgs[0]));
        add_i32(m, VTAG_XIAOMI_SCALER_CFGS,
                stream_cfgs, sizeof(stream_cfgs) / sizeof(stream_cfgs[0]));
        add_i32(m, VTAG_XIAOMI_SCALER_LIMIT_CFGS,
                stream_cfgs, sizeof(stream_cfgs) / sizeof(stream_cfgs[0]));
        int64_t min_durs[] = {
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 1280,  960, 33333333LL,
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 1280,  720, 33333333LL,
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED,  640,  480, 33333333LL,
            HAL_PIXEL_FORMAT_YCbCr_420_888,          1280,  960, 33333333LL,
            HAL_PIXEL_FORMAT_YCbCr_420_888,          1280,  720, 33333333LL,
            HAL_PIXEL_FORMAT_YCbCr_420_888,           640,  480, 33333333LL,
            HAL_PIXEL_FORMAT_BLOB,                   1280,  960, 66666666LL,
            HAL_PIXEL_FORMAT_BLOB,                   1280,  720, 66666666LL,
            HAL_PIXEL_FORMAT_BLOB,                    640,  480, 66666666LL,
        };
        add_i64(m, ACAMERA_SCALER_AVAILABLE_MIN_FRAME_DURATIONS,
                min_durs, sizeof(min_durs) / sizeof(min_durs[0]));
        int64_t stall_durs[] = {
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 1280,  960, 0LL,
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 1280,  720, 0LL,
            HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED,  640,  480, 0LL,
            HAL_PIXEL_FORMAT_YCbCr_420_888,          1280,  960, 0LL,
            HAL_PIXEL_FORMAT_YCbCr_420_888,          1280,  720, 0LL,
            HAL_PIXEL_FORMAT_YCbCr_420_888,           640,  480, 0LL,
            HAL_PIXEL_FORMAT_BLOB,                   1280,  960, 200000000LL,
            HAL_PIXEL_FORMAT_BLOB,                   1280,  720, 200000000LL,
            HAL_PIXEL_FORMAT_BLOB,                    640,  480, 200000000LL,
        };
        add_i64(m, ACAMERA_SCALER_AVAILABLE_STALL_DURATIONS,
                stall_durs, sizeof(stall_durs) / sizeof(stall_durs[0]));
    }

    float max_zoom = 4.0f;
    add_f32(m, ACAMERA_SCALER_AVAILABLE_MAX_DIGITAL_ZOOM, &max_zoom, 1);
    float zoom_range[2] = { (cam_id == 0 && g_prof_ultra) ? 0.6f : 1.0f, 4.0f };
    add_f32(m, ACAMERA_CONTROL_ZOOM_RATIO_RANGE, zoom_range, 2);
    uint8_t crop_type = ACAMERA_SCALER_CROPPING_TYPE_CENTER_ONLY;
    add_u8(m, ACAMERA_SCALER_CROPPING_TYPE, &crop_type, 1);

    uint8_t caps[] = { ACAMERA_REQUEST_AVAILABLE_CAPABILITIES_BACKWARD_COMPATIBLE };
    add_u8(m, ACAMERA_REQUEST_AVAILABLE_CAPABILITIES, caps, 1);
    int32_t max_out[3] = { 0, 2, 1 };
    add_i32(m, ACAMERA_REQUEST_MAX_NUM_OUTPUT_STREAMS, max_out, 3);
    int32_t max_in = 0;
    add_i32(m, ANDROID_REQUEST_MAX_NUM_INPUT_STREAMS, &max_in, 1);
    uint8_t pipe_depth = 4;
    add_u8(m, ACAMERA_REQUEST_PIPELINE_MAX_DEPTH, &pipe_depth, 1);
    int32_t partial_cnt = 1;
    add_i32(m, ACAMERA_REQUEST_PARTIAL_RESULT_COUNT, &partial_cnt, 1);

    int32_t sync_lat = ACAMERA_SYNC_MAX_LATENCY_UNKNOWN;
    add_i32(m, ACAMERA_SYNC_MAX_LATENCY, &sync_lat, 1);

    uint8_t flash_avail = (cam_id == 0) ? ACAMERA_FLASH_INFO_AVAILABLE_TRUE
                                        : ACAMERA_FLASH_INFO_AVAILABLE_FALSE;
    add_u8(m, ACAMERA_FLASH_INFO_AVAILABLE, &flash_avail, 1);

    float focal = prof->focal_len;
    add_f32(m, ACAMERA_LENS_INFO_AVAILABLE_FOCAL_LENGTHS, &focal, 1);
    float aperture = prof->aperture;
    add_f32(m, ACAMERA_LENS_INFO_AVAILABLE_APERTURES, &aperture, 1);
    float min_focus = (cam_id == 0) ? 10.0f : 0.0f;
    add_f32(m, ACAMERA_LENS_INFO_MINIMUM_FOCUS_DISTANCE, &min_focus, 1);
    float hyperfocal = (cam_id == 0) ? 0.5f : 0.0f;
    add_f32(m, ACAMERA_LENS_INFO_HYPERFOCAL_DISTANCE, &hyperfocal, 1);
    uint8_t ois_modes[] = { ACAMERA_LENS_OPTICAL_STABILIZATION_MODE_OFF };
    add_u8(m, ACAMERA_LENS_INFO_AVAILABLE_OPTICAL_STABILIZATION, ois_modes, 1);
    uint8_t focus_cal = ACAMERA_LENS_INFO_FOCUS_DISTANCE_CALIBRATION_UNCALIBRATED;
    add_u8(m, ACAMERA_LENS_INFO_FOCUS_DISTANCE_CALIBRATION, &focus_cal, 1);

    uint8_t ctrl_modes[] = { ACAMERA_CONTROL_MODE_OFF, ACAMERA_CONTROL_MODE_AUTO };
    add_u8(m, ACAMERA_CONTROL_AVAILABLE_MODES, ctrl_modes, 2);
    if (cam_id == 0) {
        uint8_t ae_modes[] = {
            ACAMERA_CONTROL_AE_MODE_OFF,
            ACAMERA_CONTROL_AE_MODE_ON,
            ACAMERA_CONTROL_AE_MODE_ON_AUTO_FLASH,
            ACAMERA_CONTROL_AE_MODE_ON_ALWAYS_FLASH,
        };
        add_u8(m, ACAMERA_CONTROL_AE_AVAILABLE_MODES, ae_modes, sizeof(ae_modes));
    } else {
        uint8_t ae_modes[] = { ACAMERA_CONTROL_AE_MODE_OFF, ACAMERA_CONTROL_AE_MODE_ON };
        add_u8(m, ACAMERA_CONTROL_AE_AVAILABLE_MODES, ae_modes, sizeof(ae_modes));
    }
    int32_t fps_ranges[] = { 15, 30, 30, 30 };
    add_i32(m, ACAMERA_CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES, fps_ranges, 4);
    int32_t ae_comp_range[2] = { -6, 6 };
    add_i32(m, ACAMERA_CONTROL_AE_COMPENSATION_RANGE, ae_comp_range, 2);
    int32_t ae_comp_step[2] = { 1, 3 }; // rational 1/3 EV
    fn_add_meta(m, ACAMERA_CONTROL_AE_COMPENSATION_STEP, ae_comp_step, 1);

    int64_t exp_range[2] = { 100000LL, 100000000LL }; // 0.1 ms .. 100 ms (prevents MIUI Camera div-by-zero)
    add_i64(m, ACAMERA_SENSOR_INFO_EXPOSURE_TIME_RANGE, exp_range, 2);
    int32_t iso_range[2] = { 100, 3200 };
    add_i32(m, ACAMERA_SENSOR_INFO_SENSITIVITY_RANGE, iso_range, 2);
    int64_t max_frame_dur = 100000000LL;
    add_i64(m, ACAMERA_SENSOR_INFO_MAX_FRAME_DURATION, &max_frame_dur, 1);
    int32_t max_analog_iso = 1600;
    add_i32(m, ACAMERA_SENSOR_MAX_ANALOG_SENSITIVITY, &max_analog_iso, 1);
    int32_t white_lvl = 1023;
    add_i32(m, ACAMERA_SENSOR_INFO_WHITE_LEVEL, &white_lvl, 1);
    uint8_t cfa = (prof->bayer == BAYER_BGGR) ? ACAMERA_SENSOR_INFO_COLOR_FILTER_ARRANGEMENT_BGGR :
                  (prof->bayer == BAYER_GRBG) ? ACAMERA_SENSOR_INFO_COLOR_FILTER_ARRANGEMENT_GRBG :
                                                ACAMERA_SENSOR_INFO_COLOR_FILTER_ARRANGEMENT_RGGB;
    add_u8(m, ACAMERA_SENSOR_INFO_COLOR_FILTER_ARRANGEMENT, &cfa, 1);
    uint8_t edge_modes[] = { ACAMERA_EDGE_MODE_OFF, ACAMERA_EDGE_MODE_FAST };
    add_u8(m, ACAMERA_EDGE_AVAILABLE_EDGE_MODES, edge_modes, 2);
    uint8_t hp_modes[] = { ACAMERA_HOT_PIXEL_MODE_OFF, ACAMERA_HOT_PIXEL_MODE_FAST };
    add_u8(m, ACAMERA_HOT_PIXEL_AVAILABLE_HOT_PIXEL_MODES, hp_modes, 2);
    uint8_t shade_modes[] = { ACAMERA_SHADING_MODE_FAST };
    add_u8(m, ACAMERA_SHADING_AVAILABLE_MODES, shade_modes, 1);
    uint8_t tone_modes[] = { ACAMERA_TONEMAP_MODE_FAST };
    add_u8(m, ACAMERA_TONEMAP_AVAILABLE_TONE_MAP_MODES, tone_modes, 1);
    uint8_t hp_map_modes[] = { 0 };
    add_u8(m, ACAMERA_STATISTICS_INFO_AVAILABLE_HOT_PIXEL_MAP_MODES, hp_map_modes, 1);
    uint8_t lsc_map_modes[] = { 0 };
    add_u8(m, ACAMERA_STATISTICS_INFO_AVAILABLE_LENS_SHADING_MAP_MODES, lsc_map_modes, 1);
    uint8_t ae_lock_avail = ACAMERA_CONTROL_AE_LOCK_AVAILABLE_FALSE;
    add_u8(m, ACAMERA_CONTROL_AE_LOCK_AVAILABLE, &ae_lock_avail, 1);
    uint8_t ab_modes[] = { ACAMERA_CONTROL_AE_ANTIBANDING_MODE_AUTO, ACAMERA_CONTROL_AE_ANTIBANDING_MODE_OFF };
    add_u8(m, ACAMERA_CONTROL_AE_AVAILABLE_ANTIBANDING_MODES, ab_modes, 2);
    if (cam_id == 0) {
        uint8_t af_modes[] = {
            ACAMERA_CONTROL_AF_MODE_OFF,
            ACAMERA_CONTROL_AF_MODE_AUTO,
            ACAMERA_CONTROL_AF_MODE_CONTINUOUS_PICTURE,
            ACAMERA_CONTROL_AF_MODE_CONTINUOUS_VIDEO,
        };
        add_u8(m, ACAMERA_CONTROL_AF_AVAILABLE_MODES, af_modes, sizeof(af_modes));
    } else {
        uint8_t af_modes[] = { ACAMERA_CONTROL_AF_MODE_OFF };
        add_u8(m, ACAMERA_CONTROL_AF_AVAILABLE_MODES, af_modes, 1);
    }
    uint8_t awb_modes[] = { ACAMERA_CONTROL_AWB_MODE_AUTO };
    add_u8(m, ACAMERA_CONTROL_AWB_AVAILABLE_MODES, awb_modes, 1);
    uint8_t awb_lock_avail = ACAMERA_CONTROL_AWB_LOCK_AVAILABLE_FALSE;
    add_u8(m, ACAMERA_CONTROL_AWB_LOCK_AVAILABLE, &awb_lock_avail, 1);
    uint8_t effects[] = { ACAMERA_CONTROL_EFFECT_MODE_OFF };
    add_u8(m, ACAMERA_CONTROL_AVAILABLE_EFFECTS, effects, 1);
    uint8_t scenes[] = { ACAMERA_CONTROL_SCENE_MODE_DISABLED };
    add_u8(m, ACAMERA_CONTROL_AVAILABLE_SCENE_MODES, scenes, 1);
    uint8_t vstab[] = { ACAMERA_CONTROL_VIDEO_STABILIZATION_MODE_OFF };
    add_u8(m, ACAMERA_CONTROL_AVAILABLE_VIDEO_STABILIZATION_MODES, vstab, 1);
    int32_t max_regions[3] = { (cam_id == 0) ? 1 : 0, 0, (cam_id == 0) ? 1 : 0 };
    add_i32(m, ACAMERA_CONTROL_MAX_REGIONS, max_regions, 3);

    int32_t thumb_sizes[] = { 0, 0, 160, 120 };
    add_i32(m, ACAMERA_JPEG_AVAILABLE_THUMBNAIL_SIZES, thumb_sizes, 4);
    int32_t jpeg_max = 2 * 1024 * 1024;
    add_i32(m, ANDROID_JPEG_MAX_SIZE, &jpeg_max, 1);

    uint8_t ab_corr[] = { ACAMERA_COLOR_CORRECTION_ABERRATION_MODE_OFF };
    add_u8(m, ACAMERA_COLOR_CORRECTION_AVAILABLE_ABERRATION_MODES, ab_corr, 1);
    uint8_t nr_modes[] = { ACAMERA_NOISE_REDUCTION_MODE_OFF };
    add_u8(m, ACAMERA_NOISE_REDUCTION_AVAILABLE_NOISE_REDUCTION_MODES, nr_modes, 1);
    uint8_t face_modes[] = { ACAMERA_STATISTICS_FACE_DETECT_MODE_OFF };
    add_u8(m, ACAMERA_STATISTICS_INFO_AVAILABLE_FACE_DETECT_MODES, face_modes, 1);
    int32_t max_faces = 0;
    add_i32(m, ACAMERA_STATISTICS_INFO_MAX_FACE_COUNT, &max_faces, 1);
    uint8_t test_pats[] = { ACAMERA_SENSOR_TEST_PATTERN_MODE_OFF };
    add_u8(m, ACAMERA_SENSOR_AVAILABLE_TEST_PATTERN_MODES, test_pats, 1);

    // Xiaomi / QCOM vendor characteristics tags
    int32_t role_id = (prof->gain == GAIN_OV64B40) ? 0 :
                      (prof->gain == GAIN_IMX596)  ? 1 :
                      (prof->gain == GAIN_OV8856)  ? 21 : 22;
    int vrc = fn_add_meta(m, VTAG_XIAOMI_ROLE_CAMERA_ID, &role_id, 1);
    uint8_t zero_u8 = 0;
    add_u8(m, VTAG_XIAOMI_FEAT_VIDEO_BOKEH, &zero_u8, 1);
    add_u8(m, VTAG_XIAOMI_FEAT_QCFA, &zero_u8, 1);
    add_u8(m, VTAG_XIAOMI_FEAT_SUPERNIGHT, &zero_u8, 1);
    add_u8(m, VTAG_QCOM_LOGICAL_CAM_TYPE, &zero_u8, 1);
    if (cam_id == 0) ALOGI("cam0 vendor tag roleId=%d add_rc=%d", role_id, vrc);

    int32_t req_keys[] = {
        ACAMERA_CONTROL_MODE, ACAMERA_CONTROL_CAPTURE_INTENT,
        ACAMERA_CONTROL_AE_MODE, ACAMERA_CONTROL_AE_TARGET_FPS_RANGE,
        ACAMERA_CONTROL_AE_EXPOSURE_COMPENSATION,
        ACAMERA_CONTROL_AE_ANTIBANDING_MODE, ACAMERA_CONTROL_AF_MODE,
        ACAMERA_CONTROL_AF_TRIGGER, ACAMERA_CONTROL_ZOOM_RATIO,
        ACAMERA_CONTROL_AE_REGIONS, ACAMERA_CONTROL_AF_REGIONS,
        ACAMERA_CONTROL_AWB_MODE, ACAMERA_CONTROL_EFFECT_MODE,
        ACAMERA_CONTROL_SCENE_MODE, ACAMERA_CONTROL_VIDEO_STABILIZATION_MODE,
        ACAMERA_FLASH_MODE, ACAMERA_LENS_FOCUS_DISTANCE,
        ACAMERA_JPEG_QUALITY, ACAMERA_JPEG_ORIENTATION,
        ACAMERA_JPEG_THUMBNAIL_SIZE, ACAMERA_SCALER_CROP_REGION,
        ACAMERA_SENSOR_EXPOSURE_TIME, ACAMERA_SENSOR_SENSITIVITY,
        ACAMERA_SENSOR_FRAME_DURATION,
        ACAMERA_STATISTICS_FACE_DETECT_MODE,
        (int32_t)VTAG_XIAOMI_SESS_CLIENT_NAME,
        (int32_t)VTAG_XIAOMI_SESS_OPERATION,
    };
    add_i32(m, ACAMERA_REQUEST_AVAILABLE_REQUEST_KEYS, req_keys, sizeof(req_keys) / sizeof(req_keys[0]));

    int32_t res_keys[] = {
        ACAMERA_CONTROL_MODE, ACAMERA_CONTROL_CAPTURE_INTENT,
        ACAMERA_CONTROL_AE_MODE, ACAMERA_CONTROL_AE_STATE,
        ACAMERA_CONTROL_AE_LOCK, ACAMERA_CONTROL_AE_ANTIBANDING_MODE,
        ACAMERA_CONTROL_AE_TARGET_FPS_RANGE,
        ACAMERA_CONTROL_AE_EXPOSURE_COMPENSATION,
        ACAMERA_CONTROL_AF_MODE, ACAMERA_CONTROL_AF_STATE,
        ACAMERA_CONTROL_ZOOM_RATIO,
        ACAMERA_CONTROL_AWB_MODE, ACAMERA_CONTROL_AWB_STATE, ACAMERA_CONTROL_AWB_LOCK,
        ACAMERA_CONTROL_EFFECT_MODE, ACAMERA_CONTROL_SCENE_MODE,
        ACAMERA_CONTROL_VIDEO_STABILIZATION_MODE,
        ACAMERA_FLASH_MODE, ACAMERA_FLASH_STATE,
        ACAMERA_LENS_FOCAL_LENGTH, ACAMERA_LENS_APERTURE,
        ACAMERA_LENS_FOCUS_DISTANCE, ACAMERA_LENS_STATE,
        ACAMERA_LENS_OPTICAL_STABILIZATION_MODE,
        ACAMERA_REQUEST_PIPELINE_DEPTH, ACAMERA_SENSOR_TIMESTAMP,
        ACAMERA_SENSOR_EXPOSURE_TIME, ACAMERA_SENSOR_SENSITIVITY,
        ACAMERA_SENSOR_FRAME_DURATION, ACAMERA_SENSOR_ROLLING_SHUTTER_SKEW,
        ACAMERA_SCALER_CROP_REGION,
        ACAMERA_STATISTICS_FACE_DETECT_MODE, ACAMERA_STATISTICS_SCENE_FLICKER,
        ACAMERA_STATISTICS_HOT_PIXEL_MAP_MODE, ACAMERA_STATISTICS_LENS_SHADING_MAP_MODE,
        ACAMERA_COLOR_CORRECTION_ABERRATION_MODE, ACAMERA_NOISE_REDUCTION_MODE,
        ACAMERA_EDGE_MODE, ACAMERA_HOT_PIXEL_MODE, ACAMERA_SHADING_MODE, ACAMERA_TONEMAP_MODE,
    };
    add_i32(m, ACAMERA_REQUEST_AVAILABLE_RESULT_KEYS, res_keys, sizeof(res_keys) / sizeof(res_keys[0]));

    int32_t char_keys[] = {
        ACAMERA_INFO_SUPPORTED_HARDWARE_LEVEL, ACAMERA_LENS_FACING,
        ACAMERA_SENSOR_ORIENTATION, ACAMERA_SENSOR_INFO_ACTIVE_ARRAY_SIZE,
        ACAMERA_SENSOR_INFO_PIXEL_ARRAY_SIZE, ACAMERA_SENSOR_INFO_PHYSICAL_SIZE,
        ACAMERA_SENSOR_INFO_TIMESTAMP_SOURCE, ACAMERA_SENSOR_INFO_EXPOSURE_TIME_RANGE,
        ACAMERA_SENSOR_INFO_SENSITIVITY_RANGE, ACAMERA_SENSOR_INFO_MAX_FRAME_DURATION,
        ACAMERA_SENSOR_MAX_ANALOG_SENSITIVITY, ACAMERA_SENSOR_INFO_WHITE_LEVEL,
        ACAMERA_SENSOR_INFO_COLOR_FILTER_ARRANGEMENT,
        ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS,
        ACAMERA_SCALER_AVAILABLE_MIN_FRAME_DURATIONS, ACAMERA_SCALER_AVAILABLE_STALL_DURATIONS,
        ACAMERA_SCALER_AVAILABLE_MAX_DIGITAL_ZOOM, ACAMERA_SCALER_CROPPING_TYPE,
        ACAMERA_CONTROL_ZOOM_RATIO_RANGE,
        ACAMERA_REQUEST_AVAILABLE_CAPABILITIES, ACAMERA_REQUEST_MAX_NUM_OUTPUT_STREAMS,
        ACAMERA_REQUEST_PIPELINE_MAX_DEPTH, ACAMERA_SYNC_MAX_LATENCY,
        ACAMERA_FLASH_INFO_AVAILABLE, ACAMERA_LENS_INFO_AVAILABLE_FOCAL_LENGTHS,
        ACAMERA_LENS_INFO_AVAILABLE_APERTURES, ACAMERA_LENS_INFO_MINIMUM_FOCUS_DISTANCE,
        ACAMERA_LENS_INFO_HYPERFOCAL_DISTANCE,
        ACAMERA_CONTROL_AVAILABLE_MODES, ACAMERA_CONTROL_AE_AVAILABLE_MODES,
        ACAMERA_CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES, ACAMERA_CONTROL_AE_COMPENSATION_RANGE,
        ACAMERA_CONTROL_AE_COMPENSATION_STEP, ACAMERA_CONTROL_AF_AVAILABLE_MODES,
        ACAMERA_CONTROL_MAX_REGIONS,
        ACAMERA_CONTROL_AWB_AVAILABLE_MODES, ACAMERA_JPEG_AVAILABLE_THUMBNAIL_SIZES,
        ANDROID_JPEG_MAX_SIZE, ACAMERA_STATISTICS_INFO_MAX_FACE_COUNT,
        (int32_t)VTAG_XIAOMI_ROLE_CAMERA_ID,
        (int32_t)VTAG_XIAOMI_SCALER_CFGS,
        (int32_t)VTAG_XIAOMI_SCALER_LIMIT_CFGS,
        (int32_t)VTAG_XIAOMI_FEAT_VIDEO_BOKEH,
        (int32_t)VTAG_XIAOMI_FEAT_QCFA,
        (int32_t)VTAG_XIAOMI_FEAT_SUPERNIGHT,
        (int32_t)VTAG_QCOM_LOGICAL_CAM_TYPE,
    };
    add_i32(m, ACAMERA_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS, char_keys, sizeof(char_keys) / sizeof(char_keys[0]));

    fn_sort_meta(m);
    g_static_meta[cam_id] = m;
    return m;
}

static const camera_metadata_t *build_template(int cam_id, int type) {
    if (cam_id < 0 || cam_id >= g_num_cameras || !g_cam_map[cam_id] || type < 1 || type > 6)
        return NULL;
    if (g_templates[cam_id][type]) return g_templates[cam_id][type];
    const struct cam_profile *prof = g_cam_map[cam_id];
    camera_metadata_t *m = fn_alloc_meta(64, 2048);
    if (!m) return NULL;

    uint8_t intent = ACAMERA_CONTROL_CAPTURE_INTENT_PREVIEW;
    if (type == 2) intent = ACAMERA_CONTROL_CAPTURE_INTENT_STILL_CAPTURE;
    else if (type == 3) intent = ACAMERA_CONTROL_CAPTURE_INTENT_VIDEO_RECORD;
    else if (type == 4) intent = ACAMERA_CONTROL_CAPTURE_INTENT_VIDEO_SNAPSHOT;
    else if (type == 5) intent = ACAMERA_CONTROL_CAPTURE_INTENT_ZERO_SHUTTER_LAG;
    else if (type == 6) intent = ACAMERA_CONTROL_CAPTURE_INTENT_MANUAL;

    uint8_t ctrl = ACAMERA_CONTROL_MODE_AUTO;
    uint8_t ae = ACAMERA_CONTROL_AE_MODE_ON;
    uint8_t ab = ACAMERA_CONTROL_AE_ANTIBANDING_MODE_AUTO;
    uint8_t af = (cam_id == 0)
        ? ((type == 3 || type == 4) ? ACAMERA_CONTROL_AF_MODE_CONTINUOUS_VIDEO
                                    : ACAMERA_CONTROL_AF_MODE_CONTINUOUS_PICTURE)
        : ACAMERA_CONTROL_AF_MODE_OFF;
    uint8_t af_trig = ACAMERA_CONTROL_AF_TRIGGER_IDLE;
    uint8_t awb = ACAMERA_CONTROL_AWB_MODE_AUTO;
    uint8_t eff = ACAMERA_CONTROL_EFFECT_MODE_OFF;
    uint8_t scn = ACAMERA_CONTROL_SCENE_MODE_DISABLED;
    uint8_t vst = ACAMERA_CONTROL_VIDEO_STABILIZATION_MODE_OFF;
    uint8_t fl = ACAMERA_FLASH_MODE_OFF;
    uint8_t fd = ACAMERA_STATISTICS_FACE_DETECT_MODE_OFF;
    uint8_t jq = 90;
    float zoom = 1.0f;
    float fdist = 0.0f;
    int32_t jori = prof->orientation;
    int32_t fps[2] = { 15, 30 };
    int32_t crop[4] = { 0, 0, prof->active_w, prof->active_h };
    int32_t thumb[2] = { 0, 0 };
    int32_t ae_comp = 0, iso = 200;
    int64_t exp_ns = 16666666LL, frame_dur = 33333333LL;

    add_u8(m, ACAMERA_CONTROL_CAPTURE_INTENT, &intent, 1);
    add_u8(m, ACAMERA_CONTROL_MODE, &ctrl, 1);
    add_u8(m, ACAMERA_CONTROL_AE_MODE, &ae, 1);
    add_i32(m, ACAMERA_CONTROL_AE_EXPOSURE_COMPENSATION, &ae_comp, 1);
    add_u8(m, ACAMERA_CONTROL_AE_ANTIBANDING_MODE, &ab, 1);
    add_i32(m, ACAMERA_CONTROL_AE_TARGET_FPS_RANGE, fps, 2);
    add_u8(m, ACAMERA_CONTROL_AF_MODE, &af, 1);
    add_u8(m, ACAMERA_CONTROL_AF_TRIGGER, &af_trig, 1);
    add_f32(m, ACAMERA_CONTROL_ZOOM_RATIO, &zoom, 1);
    add_u8(m, ACAMERA_CONTROL_AWB_MODE, &awb, 1);
    add_u8(m, ACAMERA_CONTROL_EFFECT_MODE, &eff, 1);
    add_u8(m, ACAMERA_CONTROL_SCENE_MODE, &scn, 1);
    add_u8(m, ACAMERA_CONTROL_VIDEO_STABILIZATION_MODE, &vst, 1);
    add_u8(m, ACAMERA_FLASH_MODE, &fl, 1);
    add_f32(m, ACAMERA_LENS_FOCUS_DISTANCE, &fdist, 1);
    add_u8(m, ACAMERA_STATISTICS_FACE_DETECT_MODE, &fd, 1);
    add_u8(m, ACAMERA_JPEG_QUALITY, &jq, 1);
    add_i32(m, ACAMERA_JPEG_ORIENTATION, &jori, 1);
    add_i32(m, ACAMERA_JPEG_THUMBNAIL_SIZE, thumb, 2);
    add_i32(m, ACAMERA_SCALER_CROP_REGION, crop, 4);
    add_i64(m, ACAMERA_SENSOR_EXPOSURE_TIME, &exp_ns, 1);
    add_i32(m, ACAMERA_SENSOR_SENSITIVITY, &iso, 1);
    add_i64(m, ACAMERA_SENSOR_FRAME_DURATION, &frame_dur, 1);

    fn_sort_meta(m);
    g_templates[cam_id][type] = m;
    return m;
}

// --- Camera3 device instance & async request worker ---

#define REQ_QUEUE_MAX 16
#define MAX_REQ_BUFS 4

struct queued_req {
    uint32_t frame_number;
    uint32_t num_buffers;
    bool want_flash_pulse;
    float zoom_ratio;
    uint8_t af_mode;
    uint8_t af_trigger;
    float focus_dist;
    const struct cam_profile *target_prof;
    camera3_stream_buffer_t buffers[MAX_REQ_BUFS];
    buffer_handle_t handles[MAX_REQ_BUFS];
};

struct munch_cam_dev {
    camera3_device_t dev;
    int cam_id;
    const camera3_callback_ops_t *cb;
    struct camss_pipe pipe;

    pthread_mutex_t lock;
    pthread_cond_t cond;
    pthread_t worker;
    bool worker_started;
    bool stop_worker;
    bool flushing;
    bool torch_active;
    bool using_ultra;
    uint8_t ae_mode;
    uint8_t flash_mode;
    uint8_t af_mode;
    float zoom_ratio;
    float focus_dist;

    struct queued_req queue[REQ_QUEUE_MAX];
    int q_head;
    int q_tail;
    int q_count;
};

static const camera_module_callbacks_t *g_mod_callbacks = NULL;
static pthread_mutex_t g_torch_lock = PTHREAD_MUTEX_INITIALIZER;
static bool g_torch_on = false;
static bool g_cam0_open = false;

static int torch_set_hw_level(int level) {
    static const char *const kPaths[] = {
        "/sys/class/leds/white:flash/brightness",
        "/sys/devices/platform/soc@0/c440000.spmi/spmi-0/0-05/c440000.spmi:pmic@5:led-controller@d300/leds/white:flash/brightness",
    };
    char val[16];
    snprintf(val, sizeof(val), "%d\n", level);
    int last_err = ENOENT;
    for (size_t i = 0; i < sizeof(kPaths) / sizeof(kPaths[0]); i++) {
        int fd = open(kPaths[i], O_WRONLY | O_CLOEXEC);
        if (fd < 0) {
            last_err = errno;
            continue;
        }
        ssize_t n = write(fd, val, strlen(val));
        int werr = errno;
        close(fd);
        if (n > 0) {
            ALOGI("torch level=%d via %s", level, kPaths[i]);
            return 0;
        }
        last_err = werr;
    }
    ALOGE("torch level=%d failed: %s (errno=%d)", level, strerror(last_err), last_err);
    return -last_err;
}

static int torch_set_hw(bool on) {
    return torch_set_hw_level(on ? 180 : 0);
}

static uint64_t now_boottime_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_BOOTTIME, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static camera_metadata_t *build_result_meta(const struct cam_profile *prof, int cam_id,
                                            uint8_t ae_mode, uint8_t af_mode, uint8_t af_state,
                                            float zoom_ratio, float focus_dist,
                                            bool flash_fired, uint64_t ts_ns) {
    camera_metadata_t *m = fn_alloc_meta(64, 1536);
    if (!m) return NULL;
    uint8_t ctrl = ACAMERA_CONTROL_MODE_AUTO;
    uint8_t intent = ACAMERA_CONTROL_CAPTURE_INTENT_PREVIEW;
    uint8_t ae = ae_mode ? ae_mode : ACAMERA_CONTROL_AE_MODE_ON;
    uint8_t ae_st = ACAMERA_CONTROL_AE_STATE_CONVERGED;
    uint8_t ae_lock = ACAMERA_CONTROL_AE_LOCK_OFF;
    uint8_t ab = ACAMERA_CONTROL_AE_ANTIBANDING_MODE_AUTO;
    uint8_t af = af_mode;
    uint8_t af_st = af_state;
    uint8_t awb = ACAMERA_CONTROL_AWB_MODE_AUTO;
    uint8_t awb_st = ACAMERA_CONTROL_AWB_STATE_CONVERGED;
    uint8_t awb_lock = ACAMERA_CONTROL_AWB_LOCK_OFF;
    uint8_t eff = ACAMERA_CONTROL_EFFECT_MODE_OFF;
    uint8_t scn = ACAMERA_CONTROL_SCENE_MODE_DISABLED;
    uint8_t vst = ACAMERA_CONTROL_VIDEO_STABILIZATION_MODE_OFF;
    uint8_t fl_mode = flash_fired ? ACAMERA_FLASH_MODE_SINGLE : ACAMERA_FLASH_MODE_OFF;
    uint8_t fl_st = (cam_id == 0)
        ? (flash_fired ? ACAMERA_FLASH_STATE_FIRED : ACAMERA_FLASH_STATE_READY)
        : ACAMERA_FLASH_STATE_UNAVAILABLE;
    uint8_t lens_st = (af_st == ACAMERA_CONTROL_AF_STATE_PASSIVE_SCAN ||
                       af_st == ACAMERA_CONTROL_AF_STATE_ACTIVE_SCAN)
        ? ACAMERA_LENS_STATE_MOVING : ACAMERA_LENS_STATE_STATIONARY;
    uint8_t ois = ACAMERA_LENS_OPTICAL_STABILIZATION_MODE_OFF;
    uint8_t depth = 1;
    uint8_t fd = ACAMERA_STATISTICS_FACE_DETECT_MODE_OFF;
    uint8_t flicker = ACAMERA_STATISTICS_SCENE_FLICKER_NONE;
    uint8_t zero = 0;
    uint8_t edge = ACAMERA_EDGE_MODE_FAST;
    uint8_t hp = ACAMERA_HOT_PIXEL_MODE_FAST;
    uint8_t shade = ACAMERA_SHADING_MODE_FAST;
    uint8_t tone = ACAMERA_TONEMAP_MODE_FAST;
    float focal = prof->focal_len, ap = prof->aperture, fdist = focus_dist;
    float zr = zoom_ratio;
    int32_t fps[2] = { 15, 30 };
    int32_t crop[4] = { 0, 0, prof->active_w, prof->active_h };
    int32_t ae_comp = 0, iso = 200;
    int64_t ts = (int64_t)ts_ns, exp_ns = 16666666LL, frame_dur = 33333333LL, skew = 16000000LL;

    add_u8(m, ACAMERA_CONTROL_MODE, &ctrl, 1);
    add_u8(m, ACAMERA_CONTROL_CAPTURE_INTENT, &intent, 1);
    add_u8(m, ACAMERA_CONTROL_AE_MODE, &ae, 1);
    add_u8(m, ACAMERA_CONTROL_AE_STATE, &ae_st, 1);
    add_u8(m, ACAMERA_CONTROL_AE_LOCK, &ae_lock, 1);
    add_u8(m, ACAMERA_CONTROL_AE_ANTIBANDING_MODE, &ab, 1);
    add_i32(m, ACAMERA_CONTROL_AE_TARGET_FPS_RANGE, fps, 2);
    add_i32(m, ACAMERA_CONTROL_AE_EXPOSURE_COMPENSATION, &ae_comp, 1);
    add_u8(m, ACAMERA_CONTROL_AF_MODE, &af, 1);
    add_u8(m, ACAMERA_CONTROL_AF_STATE, &af_st, 1);
    add_f32(m, ACAMERA_CONTROL_ZOOM_RATIO, &zr, 1);
    add_u8(m, ACAMERA_CONTROL_AWB_MODE, &awb, 1);
    add_u8(m, ACAMERA_CONTROL_AWB_STATE, &awb_st, 1);
    add_u8(m, ACAMERA_CONTROL_AWB_LOCK, &awb_lock, 1);
    add_u8(m, ACAMERA_CONTROL_EFFECT_MODE, &eff, 1);
    add_u8(m, ACAMERA_CONTROL_SCENE_MODE, &scn, 1);
    add_u8(m, ACAMERA_CONTROL_VIDEO_STABILIZATION_MODE, &vst, 1);
    add_u8(m, ACAMERA_FLASH_MODE, &fl_mode, 1);
    add_u8(m, ACAMERA_FLASH_STATE, &fl_st, 1);
    add_f32(m, ACAMERA_LENS_FOCAL_LENGTH, &focal, 1);
    add_f32(m, ACAMERA_LENS_APERTURE, &ap, 1);
    add_f32(m, ACAMERA_LENS_FOCUS_DISTANCE, &fdist, 1);
    add_u8(m, ACAMERA_LENS_STATE, &lens_st, 1);
    add_u8(m, ACAMERA_LENS_OPTICAL_STABILIZATION_MODE, &ois, 1);
    add_u8(m, ACAMERA_REQUEST_PIPELINE_DEPTH, &depth, 1);
    add_i64(m, ACAMERA_SENSOR_TIMESTAMP, &ts, 1);
    add_i64(m, ACAMERA_SENSOR_EXPOSURE_TIME, &exp_ns, 1);
    add_i32(m, ACAMERA_SENSOR_SENSITIVITY, &iso, 1);
    add_i64(m, ACAMERA_SENSOR_FRAME_DURATION, &frame_dur, 1);
    add_i64(m, ACAMERA_SENSOR_ROLLING_SHUTTER_SKEW, &skew, 1);
    add_i32(m, ACAMERA_SCALER_CROP_REGION, crop, 4);
    add_u8(m, ACAMERA_STATISTICS_FACE_DETECT_MODE, &fd, 1);
    add_u8(m, ACAMERA_STATISTICS_SCENE_FLICKER, &flicker, 1);
    add_u8(m, ACAMERA_STATISTICS_HOT_PIXEL_MAP_MODE, &zero, 1);
    add_u8(m, ACAMERA_STATISTICS_LENS_SHADING_MAP_MODE, &zero, 1);
    add_u8(m, ACAMERA_COLOR_CORRECTION_ABERRATION_MODE, &zero, 1);
    add_u8(m, ACAMERA_NOISE_REDUCTION_MODE, &zero, 1);
    add_u8(m, ACAMERA_EDGE_MODE, &edge, 1);
    add_u8(m, ACAMERA_HOT_PIXEL_MODE, &hp, 1);
    add_u8(m, ACAMERA_SHADING_MODE, &shade, 1);
    add_u8(m, ACAMERA_TONEMAP_MODE, &tone, 1);
    fn_sort_meta(m);
    return m;
}

static void *worker_thread(void *arg) {
    struct munch_cam_dev *d = (struct munch_cam_dev *)arg;
    for (;;) {
        pthread_mutex_lock(&d->lock);
        while (d->q_count == 0 && !d->stop_worker) {
            pthread_cond_wait(&d->cond, &d->lock);
        }
        if (d->stop_worker && d->q_count == 0) {
            pthread_mutex_unlock(&d->lock);
            break;
        }
        struct queued_req req = d->queue[d->q_head];
        d->q_head = (d->q_head + 1) % REQ_QUEUE_MAX;
        d->q_count--;
        bool flush = d->flushing;
        pthread_cond_broadcast(&d->cond);
        pthread_mutex_unlock(&d->lock);

        for (uint32_t i = 0; i < req.num_buffers; i++) {
            req.buffers[i].buffer = &req.handles[i];
            if (req.buffers[i].acquire_fence >= 0) {
                struct pollfd pfd = { .fd = req.buffers[i].acquire_fence, .events = POLLIN };
                poll(&pfd, 1, 500);
                close(req.buffers[i].acquire_fence);
                req.buffers[i].acquire_fence = -1;
            }
            req.buffers[i].release_fence = -1;
        }

        uint64_t ts = now_boottime_ns();
        int grab_rc = -1;
        bool pulsed_flash = false;
        if (!flush) {
            if (req.target_prof && req.target_prof != d->pipe.prof) {
                ALOGI("cam%d live lens switch: %s -> %s (zoom=%.2f)",
                      d->cam_id, d->pipe.prof->label, req.target_prof->label, req.zoom_ratio);
                camss_stop(&d->pipe);
                d->pipe.prof = req.target_prof;
            }
            if (!d->pipe.streaming && camss_start(&d->pipe) != 0) {
                usleep(200000);
            }
            if (req.want_flash_pulse && d->cam_id == 0 && !d->torch_active) {
                pthread_mutex_lock(&g_torch_lock);
                if (torch_set_hw_level(255) == 0) pulsed_flash = true;
                pthread_mutex_unlock(&g_torch_lock);
                if (pulsed_flash) {
                    // Wait ~120ms for flash illumination to expose a fresh sensor frame
                    usleep(120000);
                }
            }
            if (d->pipe.streaming) {
                grab_rc = camss_grab_rgb(&d->pipe, req.af_mode, req.af_trigger, req.focus_dist);
            }
            if (pulsed_flash) {
                pthread_mutex_lock(&g_torch_lock);
                torch_set_hw_level(0);
                pthread_mutex_unlock(&g_torch_lock);
            }
            if (grab_rc == 0 || d->pipe.has_valid_rgb) {
                float dz = req.zoom_ratio;
                if (d->cam_id == 0 && g_prof_ultra && d->pipe.prof == g_prof_ultra) {
                    dz = req.zoom_ratio / 0.6f;
                }
                if (dz < 1.0f) dz = 1.0f;
                ts = now_boottime_ns();
                for (uint32_t i = 0; i < req.num_buffers; i++) {
                    render_to_buffer(&d->pipe, &req.buffers[i], dz);
                    req.buffers[i].status = CAMERA3_BUFFER_STATUS_OK;
                }
                grab_rc = 0;
            }
        }
        if (flush || grab_rc != 0) {
            for (uint32_t i = 0; i < req.num_buffers; i++) {
                req.buffers[i].status = CAMERA3_BUFFER_STATUS_ERROR;
            }
        }

        camera3_notify_msg_t msg;
        memset(&msg, 0, sizeof(msg));
        msg.type = CAMERA3_MSG_SHUTTER;
        msg.message.shutter.frame_number = req.frame_number;
        msg.message.shutter.timestamp = ts;
        d->cb->notify(d->cb, &msg);

        float cur_fdist = (d->pipe.lens_fd >= 0)
            ? ((float)(d->pipe.focus_pos - 160) / 70.0f) : 0.0f;
        if (cur_fdist < 0.0f) cur_fdist = 0.0f;
        if (cur_fdist > 10.0f) cur_fdist = 10.0f;
        camera_metadata_t *res_meta = build_result_meta(d->pipe.prof, d->cam_id, d->ae_mode,
                                                        d->pipe.af_mode, d->pipe.af_state,
                                                        req.zoom_ratio, cur_fdist,
                                                        d->torch_active || pulsed_flash, ts);
        camera3_capture_result_t res;
        memset(&res, 0, sizeof(res));
        res.frame_number = req.frame_number;
        res.result = res_meta;
        res.num_output_buffers = req.num_buffers;
        res.output_buffers = req.buffers;
        res.partial_result = 1;
        d->cb->process_capture_result(d->cb, &res);
        if (res_meta) fn_free_meta(res_meta);
    }
    return NULL;
}

static int cam_initialize(const camera3_device_t *dev, const camera3_callback_ops_t *cb) {
    struct munch_cam_dev *d = (struct munch_cam_dev *)dev->priv;
    d->cb = cb;
    pthread_mutex_lock(&d->lock);
    d->stop_worker = false;
    d->flushing = false;
    if (!d->worker_started) {
        if (pthread_create(&d->worker, NULL, worker_thread, d) == 0) {
            d->worker_started = true;
        }
    }
    pthread_mutex_unlock(&d->lock);
    ALOGI("camera3 initialize ok");
    return 0;
}

static int cam_configure_streams(const camera3_device_t *dev,
                                 camera3_stream_configuration_t *cfg) {
    struct munch_cam_dev *d = (struct munch_cam_dev *)dev->priv;
    if (!cfg || cfg->num_streams == 0 || !cfg->streams) return -EINVAL;

    // Drain any in-flight requests and restart stream cleanly
    pthread_mutex_lock(&d->lock);
    d->flushing = true;
    pthread_cond_broadcast(&d->cond);
    while (d->q_count > 0) pthread_cond_wait(&d->cond, &d->lock);
    d->flushing = false;
    pthread_mutex_unlock(&d->lock);

    camss_stop(&d->pipe);

    for (uint32_t i = 0; i < cfg->num_streams; i++) {
        camera3_stream_t *s = cfg->streams[i];
        if (s->stream_type != CAMERA3_STREAM_OUTPUT) return -EINVAL;
        s->usage |= GRALLOC_USAGE_SW_WRITE_OFTEN;
        s->max_buffers = 4;
        ALOGI("configure_streams[%u]: %ux%u fmt=0x%x usage=0x%x",
              i, s->width, s->height, s->format, s->usage);
    }
    return 0;
}

static const camera_metadata_t *cam_construct_default_request(const camera3_device_t *dev,
                                                              int type) {
    struct munch_cam_dev *d = (struct munch_cam_dev *)dev->priv;
    return build_template(d->cam_id, type);
}

static int cam_process_capture_request(const camera3_device_t *dev,
                                       camera3_capture_request_t *request) {
    struct munch_cam_dev *d = (struct munch_cam_dev *)dev->priv;
    if (!request || request->num_output_buffers == 0 ||
        request->num_output_buffers > MAX_REQ_BUFS) return -EINVAL;

    uint8_t capture_intent = ACAMERA_CONTROL_CAPTURE_INTENT_PREVIEW;
    uint8_t af_trigger = ACAMERA_CONTROL_AF_TRIGGER_IDLE;
    if (request->settings && fn_find_meta_ro) {
        camera_metadata_ro_entry_t entry;
        bool got_zoom = false;
        if (fn_find_meta_ro(request->settings, ACAMERA_CONTROL_ZOOM_RATIO, &entry) == 0 && entry.count > 0) {
            float z = entry.data.f[0];
            float min_z = (d->cam_id == 0 && g_prof_ultra) ? 0.6f : 1.0f;
            if (z < min_z) z = min_z;
            if (z > 4.0f) z = 4.0f;
            d->zoom_ratio = z;
            got_zoom = true;
        }
        if (!got_zoom && fn_find_meta_ro(request->settings, ACAMERA_SCALER_CROP_REGION, &entry) == 0 && entry.count >= 4) {
            int cw = entry.data.i32[2];
            int aw = g_cam_map[d->cam_id]->active_w;
            if (cw > 0 && aw > 0 && cw <= aw) {
                float cz = (float)aw / (float)cw;
                if (cz < 1.0f) cz = 1.0f;
                if (cz > 4.0f) cz = 4.0f;
                d->zoom_ratio = cz;
            }
        }
        if (d->cam_id == 0) {
            if (fn_find_meta_ro(request->settings, ACAMERA_CONTROL_AE_MODE, &entry) == 0 && entry.count > 0) {
                d->ae_mode = entry.data.u8[0];
            }
            if (fn_find_meta_ro(request->settings, ACAMERA_CONTROL_CAPTURE_INTENT, &entry) == 0 && entry.count > 0) {
                capture_intent = entry.data.u8[0];
            }
            if (fn_find_meta_ro(request->settings, ACAMERA_CONTROL_AF_MODE, &entry) == 0 && entry.count > 0) {
                d->af_mode = entry.data.u8[0];
            }
            if (fn_find_meta_ro(request->settings, ACAMERA_CONTROL_AF_TRIGGER, &entry) == 0 && entry.count > 0) {
                af_trigger = entry.data.u8[0];
            }
            if (fn_find_meta_ro(request->settings, ACAMERA_LENS_FOCUS_DISTANCE, &entry) == 0 && entry.count > 0) {
                d->focus_dist = entry.data.f[0];
            }
            if (fn_find_meta_ro(request->settings, ACAMERA_FLASH_MODE, &entry) == 0 && entry.count > 0) {
                d->flash_mode = entry.data.u8[0];
                bool want_torch = (d->flash_mode == ACAMERA_FLASH_MODE_TORCH);
                if (want_torch != d->torch_active) {
                    pthread_mutex_lock(&g_torch_lock);
                    if (torch_set_hw(want_torch) == 0) d->torch_active = want_torch;
                    pthread_mutex_unlock(&g_torch_lock);
                }
            }
        }
    }

    const struct cam_profile *target_prof = g_cam_map[d->cam_id];
    if (d->cam_id == 0 && g_prof_ultra) {
        if (!d->using_ultra && d->zoom_ratio < 0.82f) d->using_ultra = true;
        else if (d->using_ultra && d->zoom_ratio > 0.88f) d->using_ultra = false;
        if (d->using_ultra) target_prof = g_prof_ultra;
    }

    bool has_blob = false;
    for (uint32_t i = 0; i < request->num_output_buffers; i++) {
        if (request->output_buffers[i].stream &&
            request->output_buffers[i].stream->format == HAL_PIXEL_FORMAT_BLOB) {
            has_blob = true;
        }
    }
    bool want_pulse = false;
    if (d->cam_id == 0 && !d->torch_active &&
        (has_blob || capture_intent == ACAMERA_CONTROL_CAPTURE_INTENT_STILL_CAPTURE)) {
        if (d->flash_mode == ACAMERA_FLASH_MODE_SINGLE ||
            d->ae_mode == ACAMERA_CONTROL_AE_MODE_ON_ALWAYS_FLASH ||
            (d->ae_mode == ACAMERA_CONTROL_AE_MODE_ON_AUTO_FLASH && d->pipe.cur_gain >= 2048)) {
            want_pulse = true;
        }
    }

    pthread_mutex_lock(&d->lock);
    while (d->q_count >= REQ_QUEUE_MAX && !d->stop_worker) {
        pthread_cond_wait(&d->cond, &d->lock);
    }
    if (d->stop_worker) {
        pthread_mutex_unlock(&d->lock);
        return -ENODEV;
    }
    struct queued_req *qr = &d->queue[d->q_tail];
    qr->frame_number = request->frame_number;
    qr->num_buffers = request->num_output_buffers;
    qr->want_flash_pulse = want_pulse;
    qr->zoom_ratio = d->zoom_ratio;
    qr->af_mode = d->af_mode;
    qr->af_trigger = af_trigger;
    qr->focus_dist = d->focus_dist;
    qr->target_prof = target_prof;
    for (uint32_t i = 0; i < request->num_output_buffers; i++) {
        qr->buffers[i] = request->output_buffers[i];
        qr->handles[i] = *request->output_buffers[i].buffer;
        qr->buffers[i].buffer = &qr->handles[i];
    }
    d->q_tail = (d->q_tail + 1) % REQ_QUEUE_MAX;
    d->q_count++;
    pthread_cond_broadcast(&d->cond);
    pthread_mutex_unlock(&d->lock);
    return 0;
}

static void cam_dump(const camera3_device_t *dev, int fd) {
    (void)dev; (void)fd;
}

static int cam_flush(const camera3_device_t *dev) {
    struct munch_cam_dev *d = (struct munch_cam_dev *)dev->priv;
    pthread_mutex_lock(&d->lock);
    d->flushing = true;
    pthread_cond_broadcast(&d->cond);
    while (d->q_count > 0) pthread_cond_wait(&d->cond, &d->lock);
    d->flushing = false;
    pthread_mutex_unlock(&d->lock);
    return 0;
}

static int cam_close(hw_device_t *device) {
    struct munch_cam_dev *d = (struct munch_cam_dev *)((camera3_device_t *)device)->priv;
    ALOGI("camera3 close");
    pthread_mutex_lock(&d->lock);
    d->stop_worker = true;
    d->flushing = true;
    pthread_cond_broadcast(&d->cond);
    pthread_mutex_unlock(&d->lock);
    if (d->worker_started) {
        pthread_join(d->worker, NULL);
        d->worker_started = false;
    }
    camss_stop(&d->pipe);
    if (d->cam_id == 0) {
        pthread_mutex_lock(&g_torch_lock);
        if (d->torch_active) {
            torch_set_hw(false);
            d->torch_active = false;
        }
        g_cam0_open = false;
        pthread_mutex_unlock(&g_torch_lock);
        if (g_mod_callbacks && g_mod_callbacks->torch_mode_status_change) {
            g_mod_callbacks->torch_mode_status_change(g_mod_callbacks, "0",
                                                      TORCH_MODE_STATUS_AVAILABLE_OFF);
        }
    }
    pthread_cond_destroy(&d->cond);
    pthread_mutex_destroy(&d->lock);
    free(d);
    return 0;
}

static camera3_device_ops_t g_cam3_ops = {
    .initialize = cam_initialize,
    .configure_streams = cam_configure_streams,
    .register_stream_buffers = NULL,
    .construct_default_request_settings = cam_construct_default_request,
    .process_capture_request = cam_process_capture_request,
    .get_metadata_vendor_tag_ops = NULL,
    .dump = cam_dump,
    .flush = cam_flush,
};

// --- camera_module_t entrypoints ---

static int mod_get_number_of_cameras(void) {
    if (!resolve_symbols()) return 0;
    discover_cameras();
    return g_num_cameras;
}

static int mod_get_camera_info(int camera_id, camera_info_t *info) {
    if (!resolve_symbols()) return -ENODEV;
    discover_cameras();
    if (camera_id < 0 || camera_id >= g_num_cameras || !g_cam_map[camera_id] || !info)
        return -EINVAL;
    const struct cam_profile *prof = g_cam_map[camera_id];
    memset(info, 0, sizeof(*info));
    info->facing = prof->facing_hal;
    info->orientation = prof->orientation;
    info->device_version = CAMERA_DEVICE_API_VERSION_3_2;
    info->static_camera_characteristics = build_static_metadata(camera_id);
    info->resource_cost = 50;
    static uint32_t logged_mask = 0;
    if (!(logged_mask & (1u << camera_id))) {
        logged_mask |= (1u << camera_id);
        ALOGI("get_camera_info(%d: %s facing=%d focal=%.2f)",
              camera_id, prof->label, prof->facing_hal, prof->focal_len);
    }
    return info->static_camera_characteristics ? 0 : -ENOMEM;
}

static int mod_set_callbacks(const camera_module_callbacks_t *callbacks) {
    g_mod_callbacks = callbacks;
    return 0;
}

static int mod_set_torch_mode(const char *camera_id, bool enabled) {
    if (!camera_id) return -EINVAL;
    char *endp = NULL;
    long cid = strtol(camera_id, &endp, 10);
    if (!endp || *endp != '\0' || cid < 0 || cid >= g_num_cameras)
        return -EINVAL;
    if (cid != 0)
        return -ENOSYS;

    pthread_mutex_lock(&g_torch_lock);
    if (g_cam0_open) {
        pthread_mutex_unlock(&g_torch_lock);
        return -EBUSY;
    }
    int rc = torch_set_hw(enabled);
    if (rc == 0) g_torch_on = enabled;
    pthread_mutex_unlock(&g_torch_lock);

    if (rc == 0 && g_mod_callbacks && g_mod_callbacks->torch_mode_status_change) {
        g_mod_callbacks->torch_mode_status_change(
            g_mod_callbacks, camera_id,
            enabled ? TORCH_MODE_STATUS_AVAILABLE_ON : TORCH_MODE_STATUS_AVAILABLE_OFF);
    }
    return rc == 0 ? 0 : -EIO;
}

static int mod_init(void) {
    init_tables();
    bool ok = resolve_symbols();
    if (ok) discover_cameras();
    ALOGI("camera_munch init (symbols=%d, cams=%d)", ok, g_num_cameras);
    return ok ? 0 : -ENODEV;
}

static int mod_open(const hw_module_t *module, const char *id, hw_device_t **device) {
    if (!id || !device || !resolve_symbols()) return -EINVAL;
    discover_cameras();
    char *endp = NULL;
    long cid = strtol(id, &endp, 10);
    if (!endp || *endp != '\0' || cid < 0 || cid >= g_num_cameras || !g_cam_map[cid])
        return -EINVAL;
    init_tables();
    struct munch_cam_dev *d = calloc(1, sizeof(*d));
    if (!d) return -ENOMEM;

    d->cam_id = (int)cid;
    d->pipe.prof = g_cam_map[cid];
    d->pipe.media_fd = -1;
    d->pipe.sensor_fd = -1;
    d->pipe.lens_fd = -1;
    d->pipe.video_fd = -1;
    d->zoom_ratio = 1.0f;
    d->af_mode = (cid == 0) ? ACAMERA_CONTROL_AF_MODE_CONTINUOUS_PICTURE : ACAMERA_CONTROL_AF_MODE_OFF;
    d->pipe.af_mode = d->af_mode;
    d->pipe.af_state = ACAMERA_CONTROL_AF_STATE_INACTIVE;
    pthread_mutex_init(&d->lock, NULL);
    pthread_cond_init(&d->cond, NULL);

    d->dev.common.tag = HARDWARE_DEVICE_TAG;
    d->dev.common.version = CAMERA_DEVICE_API_VERSION_3_2;
    d->dev.common.module = (hw_module_t *)module;
    d->dev.common.close = cam_close;
    d->dev.ops = &g_cam3_ops;
    d->dev.priv = d;

    if (cid == 0) {
        pthread_mutex_lock(&g_torch_lock);
        if (g_torch_on) {
            torch_set_hw(false);
            g_torch_on = false;
        }
        g_cam0_open = true;
        pthread_mutex_unlock(&g_torch_lock);
        if (g_mod_callbacks && g_mod_callbacks->torch_mode_status_change) {
            g_mod_callbacks->torch_mode_status_change(g_mod_callbacks, "0",
                                                      TORCH_MODE_STATUS_NOT_AVAILABLE);
        }
    }

    *device = &d->dev.common;
    ALOGI("camera3 open(%ld: %s) ok", cid, d->pipe.prof->label);
    return 0;
}

static hw_module_methods_t g_module_methods = {
    .open = mod_open,
};

__attribute__((visibility("default")))
camera_module_t HAL_MODULE_INFO_SYM = {
    .common = {
        .tag = HARDWARE_MODULE_TAG,
        .module_api_version = CAMERA_MODULE_API_VERSION_2_4,
        .hal_api_version = HARDWARE_HAL_API_VERSION,
        .id = "camera",
        .name = "Munch Mainline CAMSS 4-Lens Camera3 HAL",
        .author = "munch-kernel-6.6-rebase",
        .methods = &g_module_methods,
    },
    .get_number_of_cameras = mod_get_number_of_cameras,
    .get_camera_info = mod_get_camera_info,
    .set_callbacks = mod_set_callbacks,
    .get_vendor_tag_ops = mod_get_vendor_tag_ops,
    .open_legacy = NULL,
    .set_torch_mode = mod_set_torch_mode,
    .init = mod_init,
};
