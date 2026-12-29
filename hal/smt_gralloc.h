#pragma once

#include <cstdint>
#include <cutils/native_handle.h>
#include <sys/types.h>

// Shared memfd-backed gralloc handle between:
//   - IAllocator/default (in smt-hald)
//   - mapper.smt.so (AIMapper 5.0 SP-HAL loaded by SurfaceFlinger, HWUI, apps, SwiftShader)
//   - IComposer/default (Composer3 in smt-hald)
//
// Layout matches native_handle_t:
//   data[0] = memfd (pixel + optional reserved region backing store)
//   data[1..12] = 12 uint32_t metadata words

namespace smt_gralloc {

constexpr uint32_t HANDLE_MAGIC = 0x534D5447u;  // "SMTG"
constexpr int HANDLE_NUM_FDS = 1;
constexpr int HANDLE_NUM_INTS = 12;

// Reserved metadata page at the end of the memfd for mutable global metadata
// (dataspace, blend_mode, crop, name) + optional client reserved region.
// 16 KiB alignment works cleanly on both 4 KiB and 16 KiB Android devices!
constexpr uint32_t META_PAGE_SIZE = 16384;

struct SmtSharedMeta {
    uint32_t magic;
    int32_t dataspace;
    int32_t blend_mode;
    uint32_t reserved_offset;
    uint32_t reserved_size;
    char name[128];
};

struct SmtHandleData {
    uint32_t magic;
    uint32_t width;
    uint32_t height;
    uint32_t stride;       // pixels (or bytes for BLOB)
    uint32_t format;       // aidl PixelFormat
    uint32_t bpp;          // bytes per pixel (0 for multi-planar YUV)
    uint32_t pixel_size;   // byte size of pixel data (aligned to 4096)
    uint32_t total_size;   // pixel_size + META_PAGE_SIZE + aligned reserved_size
    uint32_t usage_lo;
    uint32_t usage_hi;
    uint32_t id_lo;
    uint32_t id_hi;
};

static_assert(sizeof(SmtHandleData) == HANDLE_NUM_INTS * sizeof(int),
              "SmtHandleData must match HANDLE_NUM_INTS");

inline bool handle_is_valid(const native_handle_t* h) {
    if (!h) return false;
    if (h->numFds < HANDLE_NUM_FDS || h->numInts < HANDLE_NUM_INTS) return false;
    const auto* d = reinterpret_cast<const SmtHandleData*>(&h->data[h->numFds]);
    return d->magic == HANDLE_MAGIC && h->data[0] >= 0;
}

inline int handle_fd(const native_handle_t* h) {
    return h->data[0];
}

inline const SmtHandleData* handle_data(const native_handle_t* h) {
    return reinterpret_cast<const SmtHandleData*>(&h->data[h->numFds]);
}

inline SmtHandleData* handle_data_mut(native_handle_t* h) {
    return reinterpret_cast<SmtHandleData*>(&h->data[h->numFds]);
}

inline uint64_t handle_usage(const SmtHandleData* d) {
    return (static_cast<uint64_t>(d->usage_hi) << 32) | d->usage_lo;
}

inline uint64_t handle_id(const SmtHandleData* d) {
    return (static_cast<uint64_t>(d->id_hi) << 32) | d->id_lo;
}

inline uint32_t format_bpp(int32_t fmt) {
    switch (fmt) {
        case 1:   // RGBA_8888
        case 2:   // RGBX_8888
        case 5:   // BGRA_8888
        case 43:  // RGBA_1010102
            return 4;
        case 3:   // RGB_888
            return 3;
        case 4:   // RGB_565
        case 0x39:  // R_16_UINT
            return 2;
        case 22:  // RGBA_FP16
            return 8;
        case 33:  // BLOB
        case 0x38:  // R_8
            return 1;
        case 35:  // YCBCR_420_888
        case 17:  // YCRCB_420_SP
        case 0x32315659:  // YV12
            return 0;  // multi-planar
        default:
            return 4;
    }
}

inline uint32_t align_up(uint32_t v, uint32_t a) {
    return (v + a - 1u) & ~(a - 1u);
}

inline void compute_layout(uint32_t width, uint32_t height, int32_t format,
                           uint32_t& out_stride, uint32_t& out_bpp, uint32_t& out_pixel_size) {
    out_bpp = format_bpp(format);
    if (format == 33 /* BLOB */) {
        out_stride = width;
        out_pixel_size = align_up(width * (height ? height : 1), META_PAGE_SIZE);
    } else if (out_bpp == 0) {
        // YUV 420: Y plane (stride*height) + UV planes (stride*height/2)
        out_stride = align_up(width, 16);
        uint32_t h_even = align_up(height, 2);
        out_pixel_size = align_up(out_stride * h_even * 3 / 2, META_PAGE_SIZE);
    } else {
        out_stride = align_up(width, 16);
        out_pixel_size = align_up(out_stride * height * out_bpp, META_PAGE_SIZE);
    }
    if (out_pixel_size == 0) out_pixel_size = META_PAGE_SIZE;
}

}  // namespace smt_gralloc
