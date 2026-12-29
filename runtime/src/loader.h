#pragma once

#include <cstdint>

namespace smtrt {

struct ExecResult {
    bool ok = false;
    int err = 0;
    uintptr_t entry_pc = 0;
    uintptr_t entry_sp = 0;
};

// Load a guest ELF64 binary (+ its PT_INTERP guest linker64) and build a fresh 8 MiB
// guest stack with argc/argv/envp/auxv using raw host syscalls only (safe inside SIGSYS).
// Unmaps any previously loaded guest mappings before mapping the new guest.
ExecResult loader_exec_in_place(const char* guest_path, char* const argv[], char* const envp[]);

// Return the current guest binary's virtual path (for /proc/self/exe).
const char* loader_current_exe();

// Jump directly to a freshly loaded guest image (used only for initial startup outside SIGSYS).
[[noreturn]] void loader_jump(uintptr_t entry_pc, uintptr_t entry_sp);

// Mask out unsupported guest ARM64 MTE bits (HWCAP2_MTE, HWCAP2_MTE3) from host AT_HWCAP2.
constexpr uintptr_t LOADER_HWCAP2_MTE = static_cast<uintptr_t>(1) << 18;
constexpr uintptr_t LOADER_HWCAP2_MTE3 = static_cast<uintptr_t>(1) << 22;
inline uintptr_t loader_sanitize_hwcap2(uintptr_t host_hwcap2) {
#if defined(__aarch64__)
    return host_hwcap2 & ~(LOADER_HWCAP2_MTE | LOADER_HWCAP2_MTE3);
#else
    return host_hwcap2;
#endif
}

}  // namespace smtrt
