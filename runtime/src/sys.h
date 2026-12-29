#pragma once

#include <cstdint>

namespace smtrt {

struct ExecRedirect {
    bool active = false;
    uintptr_t pc = 0;
    uintptr_t sp = 0;
};

// Dispatch a trapped guest syscall. Always returns Linux kernel convention:
// non-negative value on success, or -errno on error.
// If execve succeeds in-place, sets redirect.active = true with the new entry PC/SP.
// uctx_void is the signal handler's ucontext_t* so rt_sigprocmask can update uc_sigmask.
long sys_dispatch(long nr, long a0, long a1, long a2, long a3, long a4, long a5,
                  ExecRedirect& redirect, void* uctx_void);

void record_virtual_chown(const char* gp, uint32_t uid, uint32_t gid);

}  // namespace smtrt
