// mapper.smt.so: Real Android 17 AIMapper 5.0 SP-HAL backed by memfd.
// Loaded in-process by SurfaceFlinger, HWUI, RenderEngine, SwiftShader, and apps.

#include "smt_gralloc.h"

#include <aidl/android/hardware/graphics/common/BlendMode.h>
#include <aidl/android/hardware/graphics/common/BufferUsage.h>
#include <aidl/android/hardware/graphics/common/ChromaSiting.h>
#include <aidl/android/hardware/graphics/common/Compression.h>
#include <aidl/android/hardware/graphics/common/Dataspace.h>
#include <aidl/android/hardware/graphics/common/ExtendableType.h>
#include <aidl/android/hardware/graphics/common/Interlaced.h>
#include <aidl/android/hardware/graphics/common/PixelFormat.h>
#include <aidl/android/hardware/graphics/common/PlaneLayout.h>
#include <aidl/android/hardware/graphics/common/PlaneLayoutComponent.h>
#include <aidl/android/hardware/graphics/common/PlaneLayoutComponentType.h>
#include <aidl/android/hardware/graphics/common/Rect.h>
#include <aidl/android/hardware/graphics/common/StandardMetadataType.h>
#include <android/hardware/graphics/mapper/IMapper.h>
#include <android/hardware/graphics/mapper/utils/IMapperMetadataTypes.h>
#include <android/log.h>
#include <cutils/native_handle.h>

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <string>
#include <sys/mman.h>
#include <unistd.h>
#include <unordered_map>
#include <vector>

#define LOG_TAG "mapper.smt"
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace {

using namespace smt_gralloc;
using namespace ::aidl::android::hardware::graphics::common;
using ::android::hardware::graphics::mapper::applyStandardMetadata;
using ::android::hardware::graphics::mapper::provideStandardMetadata;

struct ImportedEntry {
    native_handle_t* handle = nullptr;
    void* mapped = nullptr;
    size_t mapped_size = 0;
};

static std::mutex g_mtx;
static std::unordered_map<const native_handle_t*, ImportedEntry> g_buffers;

static ImportedEntry* find_entry_locked(buffer_handle_t buf) {
    auto it = g_buffers.find(buf);
    return (it != g_buffers.end()) ? &it->second : nullptr;
}

static void* ensure_mapped_locked(ImportedEntry* e) {
    if (e->mapped) return e->mapped;
    const SmtHandleData* d = handle_data(e->handle);
    int fd = handle_fd(e->handle);
    void* ptr = mmap(nullptr, d->total_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (ptr == MAP_FAILED) {
        ALOGE("mmap failed fd=%d size=%u errno=%d", fd, d->total_size, errno);
        return nullptr;
    }
    e->mapped = ptr;
    e->mapped_size = d->total_size;
    return ptr;
}

static SmtSharedMeta* get_shared_meta_locked(ImportedEntry* e) {
    void* base = ensure_mapped_locked(e);
    if (!base) return nullptr;
    const SmtHandleData* d = handle_data(e->handle);
    return reinterpret_cast<SmtSharedMeta*>(static_cast<uint8_t*>(base) + d->pixel_size);
}

static uint32_t fourcc_for_format(PixelFormat fmt) {
    // Standard DRM fourcc codes (little-endian 4-char codes)
    auto fourcc = [](char a, char b, char c, char d) -> uint32_t {
        return static_cast<uint32_t>(a) | (static_cast<uint32_t>(b) << 8) |
               (static_cast<uint32_t>(c) << 16) | (static_cast<uint32_t>(d) << 24);
    };
    switch (fmt) {
        case PixelFormat::RGBA_8888: return fourcc('A', 'B', '2', '4');  // DRM_FORMAT_ABGR8888
        case PixelFormat::RGBX_8888: return fourcc('X', 'B', '2', '4');  // DRM_FORMAT_XBGR8888
        case PixelFormat::BGRA_8888: return fourcc('A', 'R', '2', '4');  // DRM_FORMAT_ARGB8888
        case PixelFormat::RGB_888:   return fourcc('B', 'G', '2', '4');  // DRM_FORMAT_BGR888
        case PixelFormat::RGB_565:   return fourcc('R', 'G', '1', '6');  // DRM_FORMAT_RGB565
        case PixelFormat::RGBA_FP16: return fourcc('A', 'B', '4', 'H');
        case PixelFormat::RGBA_1010102: return fourcc('A', 'B', '3', '0');
        case PixelFormat::YCBCR_420_888:
        case PixelFormat::YCRCB_420_SP: return fourcc('N', 'V', '1', '2');
        case PixelFormat::YV12:      return fourcc('Y', 'V', '1', '2');
        case PixelFormat::BLOB:      return fourcc('R', '8', ' ', ' ');
        default:                     return fourcc('A', 'B', '2', '4');
    }
}

static ExtendableType make_comp_type(PlaneLayoutComponentType t) {
    ExtendableType et;
    et.name = "android.hardware.graphics.common.PlaneLayoutComponentType";
    et.value = static_cast<int64_t>(t);
    return et;
}

static std::vector<PlaneLayout> build_plane_layouts(const SmtHandleData* d) {
    std::vector<PlaneLayout> planes;
    auto fmt = static_cast<PixelFormat>(d->format);

    if (fmt == PixelFormat::YCBCR_420_888 || fmt == PixelFormat::YCRCB_420_SP ||
        fmt == PixelFormat::YV12) {
        uint32_t h_even = align_up(d->height, 2);
        PlaneLayout y{};
        y.offsetInBytes = 0;
        y.sampleIncrementInBits = 8;
        y.strideInBytes = d->stride;
        y.widthInSamples = d->width;
        y.heightInSamples = d->height;
        y.totalSizeInBytes = d->stride * h_even;
        y.horizontalSubsampling = 1;
        y.verticalSubsampling = 1;
        y.components.push_back({make_comp_type(PlaneLayoutComponentType::Y), 0, 8});
        planes.push_back(std::move(y));

        PlaneLayout cb{};
        cb.offsetInBytes = d->stride * h_even;
        cb.sampleIncrementInBits = 16;
        cb.strideInBytes = d->stride;
        cb.widthInSamples = d->width / 2;
        cb.heightInSamples = d->height / 2;
        cb.totalSizeInBytes = d->stride * h_even / 2;
        cb.horizontalSubsampling = 2;
        cb.verticalSubsampling = 2;
        cb.components.push_back({make_comp_type(PlaneLayoutComponentType::CB), 0, 8});
        cb.components.push_back({make_comp_type(PlaneLayoutComponentType::CR), 8, 8});
        planes.push_back(std::move(cb));
        return planes;
    }

    PlaneLayout p{};
    p.offsetInBytes = 0;
    p.sampleIncrementInBits = d->bpp * 8;
    p.strideInBytes = d->stride * d->bpp;
    p.widthInSamples = d->width;
    p.heightInSamples = d->height;
    p.totalSizeInBytes = d->pixel_size;
    p.horizontalSubsampling = 1;
    p.verticalSubsampling = 1;

    switch (fmt) {
        case PixelFormat::RGBA_8888:
            p.components.push_back({make_comp_type(PlaneLayoutComponentType::R), 0, 8});
            p.components.push_back({make_comp_type(PlaneLayoutComponentType::G), 8, 8});
            p.components.push_back({make_comp_type(PlaneLayoutComponentType::B), 16, 8});
            p.components.push_back({make_comp_type(PlaneLayoutComponentType::A), 24, 8});
            break;
        case PixelFormat::RGBX_8888:
            p.components.push_back({make_comp_type(PlaneLayoutComponentType::R), 0, 8});
            p.components.push_back({make_comp_type(PlaneLayoutComponentType::G), 8, 8});
            p.components.push_back({make_comp_type(PlaneLayoutComponentType::B), 16, 8});
            break;
        case PixelFormat::BGRA_8888:
            p.components.push_back({make_comp_type(PlaneLayoutComponentType::B), 0, 8});
            p.components.push_back({make_comp_type(PlaneLayoutComponentType::G), 8, 8});
            p.components.push_back({make_comp_type(PlaneLayoutComponentType::R), 16, 8});
            p.components.push_back({make_comp_type(PlaneLayoutComponentType::A), 24, 8});
            break;
        case PixelFormat::RGB_888:
            p.components.push_back({make_comp_type(PlaneLayoutComponentType::R), 0, 8});
            p.components.push_back({make_comp_type(PlaneLayoutComponentType::G), 8, 8});
            p.components.push_back({make_comp_type(PlaneLayoutComponentType::B), 16, 8});
            break;
        case PixelFormat::RGB_565:
            p.components.push_back({make_comp_type(PlaneLayoutComponentType::B), 0, 5});
            p.components.push_back({make_comp_type(PlaneLayoutComponentType::G), 5, 6});
            p.components.push_back({make_comp_type(PlaneLayoutComponentType::R), 11, 5});
            break;
        case PixelFormat::RGBA_FP16:
            p.components.push_back({make_comp_type(PlaneLayoutComponentType::R), 0, 16});
            p.components.push_back({make_comp_type(PlaneLayoutComponentType::G), 16, 16});
            p.components.push_back({make_comp_type(PlaneLayoutComponentType::B), 32, 16});
            p.components.push_back({make_comp_type(PlaneLayoutComponentType::A), 48, 16});
            break;
        case PixelFormat::RGBA_1010102:
            p.components.push_back({make_comp_type(PlaneLayoutComponentType::R), 0, 10});
            p.components.push_back({make_comp_type(PlaneLayoutComponentType::G), 10, 10});
            p.components.push_back({make_comp_type(PlaneLayoutComponentType::B), 20, 10});
            p.components.push_back({make_comp_type(PlaneLayoutComponentType::A), 30, 2});
            break;
        default:
            p.components.push_back({make_comp_type(PlaneLayoutComponentType::RAW), 0, 8});
            break;
    }
    planes.push_back(std::move(p));
    return planes;
}

static AIMapper_Error smt_importBuffer(const native_handle_t* raw,
                                       buffer_handle_t* outBufferHandle) {
    if (!handle_is_valid(raw) || !outBufferHandle) {
        return AIMAPPER_ERROR_BAD_BUFFER;
    }
    int dup_fd = fcntl(handle_fd(raw), F_DUPFD_CLOEXEC, 0);
    if (dup_fd < 0) {
        ALOGE("importBuffer dup fd=%d failed: %d", handle_fd(raw), errno);
        return AIMAPPER_ERROR_NO_RESOURCES;
    }
    native_handle_t* clone = native_handle_create(HANDLE_NUM_FDS, HANDLE_NUM_INTS);
    if (!clone) {
        close(dup_fd);
        return AIMAPPER_ERROR_NO_RESOURCES;
    }
    clone->data[0] = dup_fd;
    memcpy(&clone->data[HANDLE_NUM_FDS], handle_data(raw), sizeof(SmtHandleData));

    std::lock_guard<std::mutex> lk(g_mtx);
    ImportedEntry e{};
    e.handle = clone;
    g_buffers[clone] = e;
    *outBufferHandle = clone;
    return AIMAPPER_ERROR_NONE;
}

static AIMapper_Error smt_freeBuffer(buffer_handle_t buffer) {
    std::lock_guard<std::mutex> lk(g_mtx);
    auto it = g_buffers.find(buffer);
    if (it == g_buffers.end()) return AIMAPPER_ERROR_BAD_BUFFER;
    if (it->second.mapped) {
        munmap(it->second.mapped, it->second.mapped_size);
    }
    native_handle_t* h = it->second.handle;
    g_buffers.erase(it);
    native_handle_close(h);
    native_handle_delete(h);
    return AIMAPPER_ERROR_NONE;
}

static AIMapper_Error smt_getTransportSize(buffer_handle_t buffer,
                                           uint32_t* outNumFds, uint32_t* outNumInts) {
    std::lock_guard<std::mutex> lk(g_mtx);
    if (!find_entry_locked(buffer)) return AIMAPPER_ERROR_BAD_BUFFER;
    *outNumFds = HANDLE_NUM_FDS;
    *outNumInts = HANDLE_NUM_INTS;
    return AIMAPPER_ERROR_NONE;
}

static AIMapper_Error smt_lock(buffer_handle_t buffer, uint64_t /*cpuUsage*/,
                               ARect /*accessRegion*/, int acquireFence, void** outData) {
    if (acquireFence >= 0) close(acquireFence);
    if (!outData) return AIMAPPER_ERROR_BAD_VALUE;
    std::lock_guard<std::mutex> lk(g_mtx);
    ImportedEntry* e = find_entry_locked(buffer);
    if (!e) return AIMAPPER_ERROR_BAD_BUFFER;
    void* ptr = ensure_mapped_locked(e);
    if (!ptr) return AIMAPPER_ERROR_NO_RESOURCES;
    *outData = ptr;
    return AIMAPPER_ERROR_NONE;
}

static AIMapper_Error smt_unlock(buffer_handle_t buffer, int* releaseFence) {
    std::lock_guard<std::mutex> lk(g_mtx);
    if (!find_entry_locked(buffer)) return AIMAPPER_ERROR_BAD_BUFFER;
    if (releaseFence) *releaseFence = -1;
    return AIMAPPER_ERROR_NONE;
}

static AIMapper_Error smt_flushLockedBuffer(buffer_handle_t buffer) {
    std::lock_guard<std::mutex> lk(g_mtx);
    return find_entry_locked(buffer) ? AIMAPPER_ERROR_NONE : AIMAPPER_ERROR_BAD_BUFFER;
}

static AIMapper_Error smt_rereadLockedBuffer(buffer_handle_t buffer) {
    std::lock_guard<std::mutex> lk(g_mtx);
    return find_entry_locked(buffer) ? AIMAPPER_ERROR_NONE : AIMAPPER_ERROR_BAD_BUFFER;
}

static int32_t smt_getStandardMetadata(buffer_handle_t buffer, int64_t standardMetadataType,
                                       void* destBuffer, size_t destBufferSize) {
    std::lock_guard<std::mutex> lk(g_mtx);
    ImportedEntry* e = find_entry_locked(buffer);
    if (!e) return -AIMAPPER_ERROR_BAD_BUFFER;
    const SmtHandleData* d = handle_data(e->handle);
    SmtSharedMeta* meta = get_shared_meta_locked(e);

    auto mtype = static_cast<StandardMetadataType>(standardMetadataType);
    return provideStandardMetadata(
        mtype, destBuffer, destBufferSize,
        [&]<StandardMetadataType T>(auto&& provide) -> int32_t {
            if constexpr (T == StandardMetadataType::BUFFER_ID) {
                return provide(handle_id(d));
            } else if constexpr (T == StandardMetadataType::NAME) {
                return provide(std::string(meta ? meta->name : "smt"));
            } else if constexpr (T == StandardMetadataType::WIDTH) {
                return provide(static_cast<uint64_t>(d->width));
            } else if constexpr (T == StandardMetadataType::HEIGHT) {
                return provide(static_cast<uint64_t>(d->height));
            } else if constexpr (T == StandardMetadataType::LAYER_COUNT) {
                return provide(static_cast<uint64_t>(1));
            } else if constexpr (T == StandardMetadataType::PIXEL_FORMAT_REQUESTED) {
                return provide(static_cast<PixelFormat>(d->format));
            } else if constexpr (T == StandardMetadataType::PIXEL_FORMAT_FOURCC) {
                return provide(fourcc_for_format(static_cast<PixelFormat>(d->format)));
            } else if constexpr (T == StandardMetadataType::PIXEL_FORMAT_MODIFIER) {
                return provide(static_cast<uint64_t>(0));  // DRM_FORMAT_MOD_LINEAR
            } else if constexpr (T == StandardMetadataType::USAGE) {
                return provide(static_cast<BufferUsage>(handle_usage(d)));
            } else if constexpr (T == StandardMetadataType::ALLOCATION_SIZE) {
                return provide(static_cast<uint64_t>(d->pixel_size));
            } else if constexpr (T == StandardMetadataType::PROTECTED_CONTENT) {
                return provide(static_cast<uint64_t>(0));
            } else if constexpr (T == StandardMetadataType::COMPRESSION) {
                ExtendableType et;
                et.name = "android.hardware.graphics.common.Compression";
                et.value = static_cast<int64_t>(Compression::NONE);
                return provide(et);
            } else if constexpr (T == StandardMetadataType::INTERLACED) {
                ExtendableType et;
                et.name = "android.hardware.graphics.common.Interlaced";
                et.value = static_cast<int64_t>(Interlaced::NONE);
                return provide(et);
            } else if constexpr (T == StandardMetadataType::CHROMA_SITING) {
                ExtendableType et;
                et.name = "android.hardware.graphics.common.ChromaSiting";
                et.value = static_cast<int64_t>(ChromaSiting::NONE);
                return provide(et);
            } else if constexpr (T == StandardMetadataType::PLANE_LAYOUTS) {
                return provide(build_plane_layouts(d));
            } else if constexpr (T == StandardMetadataType::CROP) {
                std::vector<Rect> crops;
                Rect r{0, 0, static_cast<int32_t>(d->width), static_cast<int32_t>(d->height)};
                crops.push_back(r);
                return provide(crops);
            } else if constexpr (T == StandardMetadataType::DATASPACE) {
                return provide(meta ? static_cast<Dataspace>(meta->dataspace) : Dataspace::UNKNOWN);
            } else if constexpr (T == StandardMetadataType::BLEND_MODE) {
                return provide(meta ? static_cast<BlendMode>(meta->blend_mode)
                                    : BlendMode::INVALID);
            } else if constexpr (T == StandardMetadataType::SMPTE2086) {
                return provide(std::nullopt);
            } else if constexpr (T == StandardMetadataType::CTA861_3) {
                return provide(std::nullopt);
            } else if constexpr (T == StandardMetadataType::SMPTE2094_10) {
                return provide(std::nullopt);
            } else if constexpr (T == StandardMetadataType::SMPTE2094_40) {
                return provide(std::nullopt);
            } else if constexpr (T == StandardMetadataType::SMPTE2094_50) {
                return provide(std::nullopt);
            } else if constexpr (T == StandardMetadataType::STRIDE) {
                return provide(d->stride);
            } else {
                return -AIMAPPER_ERROR_UNSUPPORTED;
            }
        });
}

static int32_t smt_getMetadata(buffer_handle_t buffer, AIMapper_MetadataType metadataType,
                               void* destBuffer, size_t destBufferSize) {
    if (metadataType.name &&
        strcmp(metadataType.name, "android.hardware.graphics.common.StandardMetadataType") == 0) {
        return smt_getStandardMetadata(buffer, metadataType.value, destBuffer, destBufferSize);
    }
    return -AIMAPPER_ERROR_UNSUPPORTED;
}

static AIMapper_Error smt_setStandardMetadata(buffer_handle_t buffer, int64_t standardMetadataType,
                                              const void* metadata, size_t metadataSize) {
    std::lock_guard<std::mutex> lk(g_mtx);
    ImportedEntry* e = find_entry_locked(buffer);
    if (!e) return AIMAPPER_ERROR_BAD_BUFFER;
    SmtSharedMeta* meta = get_shared_meta_locked(e);
    if (!meta) return AIMAPPER_ERROR_NO_RESOURCES;

    auto mtype = static_cast<StandardMetadataType>(standardMetadataType);
    return applyStandardMetadata(
        mtype, metadata, metadataSize, [&]<StandardMetadataType T>(auto&& value) -> AIMapper_Error {
            if constexpr (T == StandardMetadataType::DATASPACE) {
                meta->dataspace = static_cast<int32_t>(value);
                return AIMAPPER_ERROR_NONE;
            } else if constexpr (T == StandardMetadataType::BLEND_MODE) {
                meta->blend_mode = static_cast<int32_t>(value);
                return AIMAPPER_ERROR_NONE;
            } else if constexpr (T == StandardMetadataType::SMPTE2086 ||
                                 T == StandardMetadataType::CTA861_3 ||
                                 T == StandardMetadataType::SMPTE2094_10 ||
                                 T == StandardMetadataType::SMPTE2094_40 ||
                                 T == StandardMetadataType::SMPTE2094_50) {
                return AIMAPPER_ERROR_NONE;
            } else {
                return AIMAPPER_ERROR_BAD_VALUE;
            }
        });
}

static AIMapper_Error smt_setMetadata(buffer_handle_t buffer, AIMapper_MetadataType metadataType,
                                      const void* metadata, size_t metadataSize) {
    if (metadataType.name &&
        strcmp(metadataType.name, "android.hardware.graphics.common.StandardMetadataType") == 0) {
        return smt_setStandardMetadata(buffer, metadataType.value, metadata, metadataSize);
    }
    return AIMAPPER_ERROR_UNSUPPORTED;
}

static const char* kStdMetaName = "android.hardware.graphics.common.StandardMetadataType";
static const AIMapper_MetadataTypeDescription kSupportedMeta[] = {
    {{kStdMetaName, static_cast<int64_t>(StandardMetadataType::BUFFER_ID)}, "", true, false, {}},
    {{kStdMetaName, static_cast<int64_t>(StandardMetadataType::NAME)}, "", true, false, {}},
    {{kStdMetaName, static_cast<int64_t>(StandardMetadataType::WIDTH)}, "", true, false, {}},
    {{kStdMetaName, static_cast<int64_t>(StandardMetadataType::HEIGHT)}, "", true, false, {}},
    {{kStdMetaName, static_cast<int64_t>(StandardMetadataType::LAYER_COUNT)}, "", true, false, {}},
    {{kStdMetaName, static_cast<int64_t>(StandardMetadataType::PIXEL_FORMAT_REQUESTED)}, "", true, false, {}},
    {{kStdMetaName, static_cast<int64_t>(StandardMetadataType::PIXEL_FORMAT_FOURCC)}, "", true, false, {}},
    {{kStdMetaName, static_cast<int64_t>(StandardMetadataType::PIXEL_FORMAT_MODIFIER)}, "", true, false, {}},
    {{kStdMetaName, static_cast<int64_t>(StandardMetadataType::USAGE)}, "", true, false, {}},
    {{kStdMetaName, static_cast<int64_t>(StandardMetadataType::ALLOCATION_SIZE)}, "", true, false, {}},
    {{kStdMetaName, static_cast<int64_t>(StandardMetadataType::PROTECTED_CONTENT)}, "", true, false, {}},
    {{kStdMetaName, static_cast<int64_t>(StandardMetadataType::COMPRESSION)}, "", true, false, {}},
    {{kStdMetaName, static_cast<int64_t>(StandardMetadataType::INTERLACED)}, "", true, false, {}},
    {{kStdMetaName, static_cast<int64_t>(StandardMetadataType::CHROMA_SITING)}, "", true, false, {}},
    {{kStdMetaName, static_cast<int64_t>(StandardMetadataType::PLANE_LAYOUTS)}, "", true, false, {}},
    {{kStdMetaName, static_cast<int64_t>(StandardMetadataType::CROP)}, "", true, false, {}},
    {{kStdMetaName, static_cast<int64_t>(StandardMetadataType::DATASPACE)}, "", true, true, {}},
    {{kStdMetaName, static_cast<int64_t>(StandardMetadataType::BLEND_MODE)}, "", true, true, {}},
    {{kStdMetaName, static_cast<int64_t>(StandardMetadataType::STRIDE)}, "", true, false, {}},
};

static AIMapper_Error smt_listSupportedMetadataTypes(
    const AIMapper_MetadataTypeDescription** outList, size_t* outCount) {
    *outList = kSupportedMeta;
    *outCount = sizeof(kSupportedMeta) / sizeof(kSupportedMeta[0]);
    return AIMAPPER_ERROR_NONE;
}

static AIMapper_Error smt_dumpBuffer(buffer_handle_t buffer, AIMapper_DumpBufferCallback, void*) {
    std::lock_guard<std::mutex> lk(g_mtx);
    return find_entry_locked(buffer) ? AIMAPPER_ERROR_NONE : AIMAPPER_ERROR_BAD_BUFFER;
}

static AIMapper_Error smt_dumpAllBuffers(AIMapper_BeginDumpBufferCallback,
                                         AIMapper_DumpBufferCallback, void*) {
    return AIMAPPER_ERROR_NONE;
}

static AIMapper_Error smt_getReservedRegion(buffer_handle_t buffer, void** outRegion,
                                            uint64_t* outSize) {
    std::lock_guard<std::mutex> lk(g_mtx);
    ImportedEntry* e = find_entry_locked(buffer);
    if (!e) return AIMAPPER_ERROR_BAD_BUFFER;
    SmtSharedMeta* meta = get_shared_meta_locked(e);
    if (!meta || meta->reserved_size == 0) {
        *outRegion = nullptr;
        *outSize = 0;
        return AIMAPPER_ERROR_NONE;
    }
    *outRegion = static_cast<uint8_t*>(e->mapped) + meta->reserved_offset;
    *outSize = meta->reserved_size;
    return AIMAPPER_ERROR_NONE;
}

static AIMapper g_mapper = {
    .version = AIMAPPER_VERSION_5,
    .v5 = {
        .importBuffer = smt_importBuffer,
        .freeBuffer = smt_freeBuffer,
        .getTransportSize = smt_getTransportSize,
        .lock = smt_lock,
        .unlock = smt_unlock,
        .flushLockedBuffer = smt_flushLockedBuffer,
        .rereadLockedBuffer = smt_rereadLockedBuffer,
        .getMetadata = smt_getMetadata,
        .getStandardMetadata = smt_getStandardMetadata,
        .setMetadata = smt_setMetadata,
        .setStandardMetadata = smt_setStandardMetadata,
        .listSupportedMetadataTypes = smt_listSupportedMetadataTypes,
        .dumpBuffer = smt_dumpBuffer,
        .dumpAllBuffers = smt_dumpAllBuffers,
        .getReservedRegion = smt_getReservedRegion,
    },
    .v6 = {},
};

}  // namespace

extern "C" __attribute__((visibility("default")))
uint32_t ANDROID_HAL_MAPPER_VERSION = AIMAPPER_VERSION_5;

extern "C" __attribute__((visibility("default")))
AIMapper_Error AIMapper_loadIMapper(AIMapper** outImplementation) {
    if (!outImplementation) return AIMAPPER_ERROR_BAD_VALUE;
    *outImplementation = &g_mapper;
    return AIMAPPER_ERROR_NONE;
}
