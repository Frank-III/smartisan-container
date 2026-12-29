#pragma once

#include <aidl/android/hardware/graphics/composer3/BnComposer.h>
#include <cstdint>

namespace smt_hal {

class SmtComposer : public ::aidl::android::hardware::graphics::composer3::BnComposer {
  public:
    SmtComposer(uint32_t width, uint32_t height, uint32_t dpi);
    ~SmtComposer() override = default;

    ::ndk::ScopedAStatus createClient(
        std::shared_ptr<::aidl::android::hardware::graphics::composer3::IComposerClient>* ret)
        override;

    ::ndk::ScopedAStatus getCapabilities(
        std::vector<::aidl::android::hardware::graphics::composer3::Capability>* ret) override;

  private:
    uint32_t width_;
    uint32_t height_;
    uint32_t dpi_;
};

}  // namespace smt_hal
