#pragma once

#include <cstddef>
#include <cstdint>
#include <sys/types.h>

namespace smtrt {

// Open a virtual /dev/binder, /dev/hwbinder, or /dev/vndbinder fd.
long binder_open(uint8_t domain, int flags);

// Close a virtual binder fd and release its BinderProc slot / send death notifications.
void binder_close(int fd);

// Handle mmap() on a virtual binder fd: maps this proc's 1 MiB slice of the shared pool.
long binder_mmap(int fd, void* addr, size_t length, int prot, int flags, off_t offset);

// Handle ioctl() on a virtual binder fd.
long binder_ioctl(int fd, unsigned long req, unsigned long arg);

// Start the container-wide SCM_RIGHTS fd-relay daemon (for BINDER_TYPE_FD).
bool binder_start_fd_relay();

// Immediately clean up BinderProc state and deliver BR_DEAD_BINDER for a killed/exited PID.
void binder_cleanup_dead_pid(int32_t pid);

// Sentinel indicating a BinderWork has no attached SELinux security context string.
// Must NOT be 0 because offset 0 is a valid slice offset for zero-payload transactions.
constexpr uint32_t BINDER_SECCTX_NONE = UINT32_MAX;

inline uint32_t binder_compute_secctx_offset(bool want_secctx, uint32_t buf_off,
                                             uint32_t aligned_data, uint32_t off_sz,
                                             uint32_t extra_sz) {
    return want_secctx ? (buf_off + aligned_data + off_sz + extra_sz) : BINDER_SECCTX_NONE;
}

inline bool binder_work_uses_secctx(uint32_t work_kind, uint32_t bw_transaction_kind,
                                    uint32_t secctx_offset) {
    return work_kind == bw_transaction_kind && secctx_offset != BINDER_SECCTX_NONE;
}

}  // namespace smtrt
