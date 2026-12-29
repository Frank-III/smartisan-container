#pragma once

namespace smtrt {

// Install the SIGSYS handler and seccomp-BPF filter trapping guest syscalls
// outside [smtrt_raw_syscall_begin, smtrt_raw_syscall_end].
bool seccomp_install();
bool seccomp_debug_crash_enabled();

}  // namespace smtrt
