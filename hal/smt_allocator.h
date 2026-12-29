#pragma once

#include <aidl/android/hardware/graphics/allocator/BnAllocator.h>

namespace smt_hal {

class SmtAllocator : public ::aidl::android::hardware::graphics::allocator::BnAllocator {
  public:
    ::ndk::ScopedAStatus allocate(
        const std::vector<uint8_t>& descriptor, int32_t count,
        ::aidl::android::hardware::graphics::allocator::AllocationResult* ret) override;

    ::ndk::ScopedAStatus allocate2(
        const ::aidl::android::hardware::graphics::allocator::BufferDescriptorInfo& desc,
        int32_t count,
        ::aidl::android::hardware::graphics::allocator::AllocationResult* ret) override;

    ::ndk::ScopedAStatus isSupported(
        const ::aidl::android::hardware::graphics::allocator::BufferDescriptorInfo& desc,
        bool* ret) override;

    ::ndk::ScopedAStatus getIMapperLibrarySuffix(std::string* ret) override;

    ::ndk::ScopedAStatus isMultiViewSupported(
        const std::vector<::aidl::android::hardware::graphics::allocator::BufferDescriptorInfo>&
            descs,
        int32_t baseViewIndex, bool* ret) override;

    ::ndk::ScopedAStatus allocateMultiView(
        const std::vector<::aidl::android::hardware::graphics::allocator::BufferDescriptorInfo>&
            descs,
        int32_t baseViewIndex,
        ::aidl::android::hardware::graphics::allocator::AllocationResult* ret) override;
};

}  // namespace smt_hal
