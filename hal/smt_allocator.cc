#include "smt_allocator.h"
#include "smt_gralloc.h"

#include <aidl/android/hardware/graphics/allocator/AllocationError.h>
#include <android/log.h>
#include <atomic>
#include <cstring>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

#define LOG_TAG "smt-allocator"
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace smt_hal {

using ::aidl::android::hardware::common::NativeHandle;
using ::aidl::android::hardware::graphics::allocator::AllocationError;
using ::aidl::android::hardware::graphics::allocator::AllocationResult;
using ::aidl::android::hardware::graphics::allocator::BufferDescriptorInfo;
using ::ndk::ScopedAStatus;
using namespace smt_gralloc;

static std::atomic<uint64_t> g_next_buf_id{1};

static int create_memfd(const char* name) {
    return static_cast<int>(syscall(SYS_memfd_create, name, MFD_CLOEXEC));
}

ScopedAStatus SmtAllocator::allocate(const std::vector<uint8_t>&, int32_t, AllocationResult*) {
    return ScopedAStatus::fromServiceSpecificError(
        static_cast<int32_t>(AllocationError::UNSUPPORTED));
}

ScopedAStatus SmtAllocator::allocate2(const BufferDescriptorInfo& desc, int32_t count,
                                      AllocationResult* ret) {
    if (!ret || count <= 0 || desc.width <= 0 || desc.height <= 0 || desc.layerCount < 1) {
        return ScopedAStatus::fromServiceSpecificError(
            static_cast<int32_t>(AllocationError::BAD_DESCRIPTOR));
    }

    uint32_t stride = 0, bpp = 0, pixel_size = 0;
    compute_layout(static_cast<uint32_t>(desc.width), static_cast<uint32_t>(desc.height),
                   static_cast<int32_t>(desc.format), stride, bpp, pixel_size);
    ALOGI("allocate2 %dx%d fmt=%d usage=0x%llx count=%d stride=%u size=%u",
          desc.width, desc.height, static_cast<int>(desc.format),
          static_cast<unsigned long long>(desc.usage), count, stride, pixel_size);

    uint32_t reserved_sz = desc.reservedSize > 0
                               ? align_up(static_cast<uint32_t>(desc.reservedSize), META_PAGE_SIZE)
                               : 0;
    uint32_t total_size = pixel_size + META_PAGE_SIZE + reserved_sz;

    ret->stride = static_cast<int32_t>(stride);
    ret->buffers.clear();
    ret->buffers.reserve(static_cast<size_t>(count));

    for (int32_t i = 0; i < count; ++i) {
        int fd = create_memfd("smt_gralloc");
        if (fd < 0 || ftruncate(fd, total_size) != 0) {
            if (fd >= 0) close(fd);
            ALOGE("memfd alloc failed size=%u", total_size);
            return ScopedAStatus::fromServiceSpecificError(
                static_cast<int32_t>(AllocationError::NO_RESOURCES));
        }

        // Initialize shared metadata page.
        void* m = mmap(nullptr, META_PAGE_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd,
                       pixel_size);
        if (m != MAP_FAILED) {
            auto* meta = static_cast<SmtSharedMeta*>(m);
            memset(meta, 0, sizeof(*meta));
            meta->magic = HANDLE_MAGIC;
            meta->reserved_offset = pixel_size + META_PAGE_SIZE;
            meta->reserved_size = reserved_sz;
            size_t ncopy = sizeof(meta->name) - 1;
            if (desc.name.size() < ncopy) ncopy = desc.name.size();
            memcpy(meta->name, desc.name.data(), ncopy);
            meta->name[ncopy] = '\0';
            munmap(m, META_PAGE_SIZE);
        }

        uint64_t bid = g_next_buf_id.fetch_add(1, std::memory_order_relaxed);
        uint64_t usage = static_cast<uint64_t>(desc.usage);

        SmtHandleData hd{};
        hd.magic = HANDLE_MAGIC;
        hd.width = static_cast<uint32_t>(desc.width);
        hd.height = static_cast<uint32_t>(desc.height);
        hd.stride = stride;
        hd.format = static_cast<uint32_t>(desc.format);
        hd.bpp = bpp;
        hd.pixel_size = pixel_size;
        hd.total_size = total_size;
        hd.usage_lo = static_cast<uint32_t>(usage & 0xffffffffu);
        hd.usage_hi = static_cast<uint32_t>(usage >> 32);
        hd.id_lo = static_cast<uint32_t>(bid & 0xffffffffu);
        hd.id_hi = static_cast<uint32_t>(bid >> 32);

        ::aidl::android::hardware::common::NativeHandle nh;
        nh.fds.emplace_back(fd);  // ScopedFileDescriptor takes ownership
        nh.ints.resize(HANDLE_NUM_INTS);
        memcpy(nh.ints.data(), &hd, sizeof(hd));
        ret->buffers.push_back(std::move(nh));
    }

    return ScopedAStatus::ok();
}

ScopedAStatus SmtAllocator::isSupported(const BufferDescriptorInfo& desc, bool* ret) {
    if (ret) {
        *ret = (desc.width > 0 && desc.height > 0 && desc.layerCount >= 1);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus SmtAllocator::getIMapperLibrarySuffix(std::string* ret) {
    if (ret) *ret = "smt";
    return ScopedAStatus::ok();
}

ScopedAStatus SmtAllocator::isMultiViewSupported(const std::vector<BufferDescriptorInfo>&, int32_t,
                                                 bool* ret) {
    if (ret) *ret = false;
    return ScopedAStatus::ok();
}

ScopedAStatus SmtAllocator::allocateMultiView(const std::vector<BufferDescriptorInfo>&, int32_t,
                                              AllocationResult*) {
    return ScopedAStatus::fromServiceSpecificError(
        static_cast<int32_t>(AllocationError::UNSUPPORTED));
}

}  // namespace smt_hal
