#pragma once

#include <cstdint>

namespace smtrt {

// Initialize Android system property files inside <rootfs>/dev/__properties__
// by reading build.prop files from system/vendor/product/system_ext so that
// guest Bionic's __system_property_get() works out of the box.
bool props_init_rootfs(const char* rootfs, const char* lower_rootfs,
                       uint32_t width, uint32_t height, uint32_t dpi);

// Start a lightweight in-container property_service thread/daemon listening on
// abstract socket /dev/socket/property_service so guest services can call
// __system_property_set() (e.g. ctl.start, sys.boot_completed, service.bootanim.exit).
bool props_start_service();

}  // namespace smtrt
