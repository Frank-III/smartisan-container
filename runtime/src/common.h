#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdarg>
#include <sys/types.h>

namespace smtrt {

// Raw host syscall trampoline (defined in raw_syscall.S).
// Its instruction pointer lies inside [smtrt_raw_syscall_begin, smtrt_raw_syscall_end],
// which the seccomp-BPF filter unconditionally ALLOWs so our SIGSYS handler can invoke
// real host kernel syscalls without recursively trapping.
extern "C" {
long smtrt_raw_syscall(long nr, long a0, long a1, long a2, long a3, long a4, long a5);
extern const char smtrt_raw_syscall_begin[];
extern const char smtrt_raw_syscall_end[];
}

inline long raw_sys0(long nr) { return smtrt_raw_syscall(nr, 0, 0, 0, 0, 0, 0); }
inline long raw_sys1(long nr, long a0) { return smtrt_raw_syscall(nr, a0, 0, 0, 0, 0, 0); }
inline long raw_sys2(long nr, long a0, long a1) { return smtrt_raw_syscall(nr, a0, a1, 0, 0, 0, 0); }
inline long raw_sys3(long nr, long a0, long a1, long a2) { return smtrt_raw_syscall(nr, a0, a1, a2, 0, 0, 0); }
inline long raw_sys4(long nr, long a0, long a1, long a2, long a3) { return smtrt_raw_syscall(nr, a0, a1, a2, a3, 0, 0); }
inline long raw_sys5(long nr, long a0, long a1, long a2, long a3, long a4) { return smtrt_raw_syscall(nr, a0, a1, a2, a3, a4, 0); }
inline long raw_sys6(long nr, long a0, long a1, long a2, long a3, long a4, long a5) {
    return smtrt_raw_syscall(nr, a0, a1, a2, a3, a4, a5);
}

// Async-signal-safe, allocation-free logging to stderr (and optional debug log fd).
void log_set_fd(int fd);
void log_set_verbose(bool verbose);
bool log_is_verbose();
void log_write(const char* msg, size_t len);
void log_fmt(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void dbg_fmt(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

// Synced breadcrumb trace written to SMT_TRACE_FILE with O_SYNC + fsync before every step
// so the exact last operation is preserved on disk for crash diagnostics.
void trace_init(const char* path);
void trace_sync(const char* msg);

// Simple async-signal-safe string helpers.
size_t s_strlen(const char* s);
int s_strcmp(const char* a, const char* b);
int s_strncmp(const char* a, const char* b, size_t n);
void s_memcpy(void* dst, const void* src, size_t n);
void s_memset(void* dst, int v, size_t n);
size_t s_strlcpy(char* dst, const char* src, size_t dst_size);
size_t s_strlcat(char* dst, const char* src, size_t dst_size);

// Environment variable names passed across execve.
constexpr const char* ENV_ROOTFS = "SMTRT_ROOTFS";
constexpr const char* ENV_ARENA_FD = "SMTRT_ARENA_FD";
constexpr const char* ENV_BPOOL_FD = "SMTRT_BPOOL_FD";
constexpr const char* ENV_FDRELAY = "SMTRT_FDRELAY";
constexpr const char* ENV_SELF_EXE = "SMTRT_SELF_EXE";
constexpr const char* ENV_CONTAINER_ID = "SMTRT_CID";
constexpr const char* ENV_VERBOSE = "SMTRT_VERBOSE";
constexpr const char* ENV_LOG_FD = "SMTRT_LOG_FD";

constexpr int RESERVED_FD_BASE = 900;
constexpr int FD_ARENA = 900;
constexpr int FD_BPOOL = 901;
constexpr int FD_LOG = 902;

}  // namespace smtrt
