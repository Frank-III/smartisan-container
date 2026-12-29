#include "binder.h"
#include "arena.h"
#include "common.h"
#include "vfs.h"

#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <linux/futex.h>
#include <poll.h>
#include <pthread.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <signal.h>
#include <unistd.h>

// Standard 64-bit Linux Android Binder UAPI definitions (matching uapi/linux/android/binder.h).
namespace {

using binder_size_t = uint64_t;
using binder_uintptr_t = uint64_t;

constexpr uint32_t BINDER_CURRENT_PROTOCOL_VERSION = 8;

constexpr uint32_t B_PACK_CHARS(uint32_t c1, uint32_t c2, uint32_t c3, uint32_t c4) {
    return (c1 << 24) | (c2 << 16) | (c3 << 8) | c4;
}

constexpr uint32_t B_TYPE_LARGE = 0x85;
constexpr uint32_t BINDER_TYPE_BINDER = B_PACK_CHARS('s', 'b', '*', B_TYPE_LARGE);
constexpr uint32_t BINDER_TYPE_WEAK_BINDER = B_PACK_CHARS('w', 'b', '*', B_TYPE_LARGE);
constexpr uint32_t BINDER_TYPE_HANDLE = B_PACK_CHARS('s', 'h', '*', B_TYPE_LARGE);
constexpr uint32_t BINDER_TYPE_WEAK_HANDLE = B_PACK_CHARS('w', 'h', '*', B_TYPE_LARGE);
constexpr uint32_t BINDER_TYPE_FD = B_PACK_CHARS('f', 'd', '*', B_TYPE_LARGE);
constexpr uint32_t BINDER_TYPE_FDA = B_PACK_CHARS('f', 'd', 'a', B_TYPE_LARGE);
constexpr uint32_t BINDER_TYPE_PTR = B_PACK_CHARS('p', 't', '*', B_TYPE_LARGE);

constexpr uint32_t TF_ONE_WAY = 0x01;
constexpr uint32_t TF_ROOT_OBJECT = 0x04;
constexpr uint32_t TF_STATUS_CODE = 0x08;
constexpr uint32_t TF_ACCEPT_FDS = 0x10;
constexpr uint32_t TF_CLEAR_BUF = 0x20;
constexpr uint32_t FLAT_BINDER_FLAG_TXN_SECURITY_CTX = 0x1000;

struct binder_object_header {
    uint32_t type;
};

struct flat_binder_object {
    struct binder_object_header hdr;
    uint32_t flags;
    union {
        binder_uintptr_t binder;
        uint32_t handle;
    };
    binder_uintptr_t cookie;
};

struct binder_fd_object {
    struct binder_object_header hdr;
    uint32_t pad_flags;
    union {
        binder_uintptr_t pad_binder;
        uint32_t fd;
    };
    binder_uintptr_t cookie;
};

struct binder_buffer_object {
    struct binder_object_header hdr;
    uint32_t flags;
    binder_uintptr_t buffer;
    binder_size_t length;
    binder_size_t parent;
    binder_size_t parent_offset;
};

struct binder_fd_array_object {
    struct binder_object_header hdr;
    uint32_t pad;
    binder_size_t num_fds;
    binder_size_t parent;
    binder_size_t parent_offset;
};

struct binder_write_read {
    binder_size_t write_size;
    binder_size_t write_consumed;
    binder_uintptr_t write_buffer;
    binder_size_t read_size;
    binder_size_t read_consumed;
    binder_uintptr_t read_buffer;
};

struct binder_version {
    int32_t protocol_version;
};

struct binder_node_info_for_ref {
    uint32_t handle;
    uint32_t strong_count;
    uint32_t weak_count;
    uint32_t reserved1;
    uint32_t reserved2;
    uint32_t reserved3;
};

struct binder_extended_error {
    uint32_t id;
    uint32_t command;
    int32_t param;
};

struct binder_transaction_data {
    union {
        uint32_t handle;
        binder_uintptr_t ptr;
    } target;
    binder_uintptr_t cookie;
    uint32_t code;
    uint32_t flags;
    pid_t sender_pid;
    uid_t sender_euid;
    binder_size_t data_size;
    binder_size_t offsets_size;
    union {
        struct {
            binder_uintptr_t buffer;
            binder_uintptr_t offsets;
        } ptr;
        uint8_t buf[8];
    } data;
};

struct binder_transaction_data_sg {
    struct binder_transaction_data transaction_data;
    binder_size_t buffers_size;
};

struct binder_transaction_data_secctx {
    struct binder_transaction_data transaction_data;
    binder_uintptr_t secctx;
};

struct binder_ptr_cookie {
    binder_uintptr_t ptr;
    binder_uintptr_t cookie;
};

struct binder_handle_cookie {
    uint32_t handle;
    binder_uintptr_t cookie;
} __attribute__((packed));

// IOCTL request codes
#define BINDER_WRITE_READ _IOWR('b', 1, struct binder_write_read)
#define BINDER_SET_IDLE_TIMEOUT _IOW('b', 3, int64_t)
#define BINDER_SET_MAX_THREADS _IOW('b', 5, uint32_t)
#define BINDER_SET_IDLE_PRIORITY _IOW('b', 6, int32_t)
#define BINDER_SET_CONTEXT_MGR _IOW('b', 7, int32_t)
#define BINDER_THREAD_EXIT _IOW('b', 8, int32_t)
#define BINDER_VERSION _IOWR('b', 9, struct binder_version)
#define BINDER_GET_NODE_DEBUG_INFO _IOWR('b', 11, uint64_t[4])
#define BINDER_GET_NODE_INFO_FOR_REF _IOWR('b', 12, struct binder_node_info_for_ref)
#define BINDER_SET_CONTEXT_MGR_EXT _IOW('b', 13, struct flat_binder_object)
#define BINDER_FREEZE _IOW('b', 14, uint32_t[3])
#define BINDER_GET_FROZEN_INFO _IOWR('b', 15, uint32_t[3])
#define BINDER_ENABLE_ONEWAY_SPAM_DETECTION _IOW('b', 16, uint32_t)
#define BINDER_GET_EXTENDED_ERROR _IOWR('b', 17, struct binder_extended_error)

// Driver return codes (BR_*)
#define BR_ERROR _IOR('r', 0, int32_t)
#define BR_OK _IO('r', 1)
#define BR_TRANSACTION_SEC_CTX _IOR('r', 2, struct binder_transaction_data_secctx)
#define BR_TRANSACTION _IOR('r', 2, struct binder_transaction_data)
#define BR_REPLY _IOR('r', 3, struct binder_transaction_data)
#define BR_ACQUIRE_RESULT _IOR('r', 4, int32_t)
#define BR_DEAD_REPLY _IO('r', 5)
#define BR_TRANSACTION_COMPLETE _IO('r', 6)
#define BR_INCREFS _IOR('r', 7, struct binder_ptr_cookie)
#define BR_ACQUIRE _IOR('r', 8, struct binder_ptr_cookie)
#define BR_RELEASE _IOR('r', 9, struct binder_ptr_cookie)
#define BR_DECREFS _IOR('r', 10, struct binder_ptr_cookie)
#define BR_NOOP _IO('r', 12)
#define BR_SPAWN_LOOPER _IO('r', 13)
#define BR_FINISHED _IO('r', 14)
#define BR_DEAD_BINDER _IOR('r', 15, binder_uintptr_t)
#define BR_CLEAR_DEATH_NOTIFICATION_DONE _IOR('r', 16, binder_uintptr_t)
#define BR_FAILED_REPLY _IO('r', 17)

// Command codes (BC_*)
#define BC_TRANSACTION _IOW('c', 0, struct binder_transaction_data)
#define BC_REPLY _IOW('c', 1, struct binder_transaction_data)
#define BC_ACQUIRE_RESULT _IOW('c', 2, int32_t)
#define BC_FREE_BUFFER _IOW('c', 3, binder_uintptr_t)
#define BC_INCREFS _IOW('c', 4, uint32_t)
#define BC_ACQUIRE _IOW('c', 5, uint32_t)
#define BC_RELEASE _IOW('c', 6, uint32_t)
#define BC_DECREFS _IOW('c', 7, uint32_t)
#define BC_INCREFS_DONE _IOW('c', 8, struct binder_ptr_cookie)
#define BC_ACQUIRE_DONE _IOW('c', 9, struct binder_ptr_cookie)
#define BC_ATTEMPT_ACQUIRE _IOW('c', 10, uint64_t)
#define BC_REGISTER_LOOPER _IO('c', 11)
#define BC_ENTER_LOOPER _IO('c', 12)
#define BC_EXIT_LOOPER _IO('c', 13)
#define BC_REQUEST_DEATH_NOTIFICATION _IOW('c', 14, struct binder_handle_cookie)
#define BC_CLEAR_DEATH_NOTIFICATION _IOW('c', 15, struct binder_handle_cookie)
#define BC_DEAD_BINDER_DONE _IOW('c', 16, binder_uintptr_t)
#define BC_TRANSACTION_SG _IOW('c', 17, struct binder_transaction_data_sg)
#define BC_REPLY_SG _IOW('c', 18, struct binder_transaction_data_sg)

}  // namespace

namespace smtrt {

// Per-thread state: strict LIFO pending reply stacks + looper thread registry.
// Protected by an async-signal-safe atomic spinlock because system_server runs 32+ Binder threads.
struct ThreadReplyStack {
    int32_t tid;
    int32_t depth;
    int32_t to_proc[16];
    int32_t to_tid[16];
};
static std::atomic<uint32_t> g_thread_lock{0};
static int32_t g_thread_state_pid = 0;
static ThreadReplyStack g_reply_stacks[256];
static int32_t g_looper_tids[256];
struct ThreadSyncState {
    int32_t tid;
    int32_t waiting;
};
static ThreadSyncState g_sync_wait[256];
static uint32_t g_max_threads = 8;
static uint32_t g_looper_count = 0;
static uint32_t g_spawn_requested = 0;

static void tlock_acquire() {
    while (g_thread_lock.exchange(1, std::memory_order_acquire) != 0) {}
}
static void tlock_release() {
    g_thread_lock.store(0, std::memory_order_release);
}

static void thread_state_check_pid_locked() {
    int32_t pid = static_cast<int32_t>(raw_sys0(SYS_getpid));
    if (g_thread_state_pid != pid) {
        s_memset(g_reply_stacks, 0, sizeof(g_reply_stacks));
        s_memset(g_looper_tids, 0, sizeof(g_looper_tids));
        s_memset(g_sync_wait, 0, sizeof(g_sync_wait));
        g_max_threads = 8;
        g_looper_count = 0;
        g_spawn_requested = 0;
        g_thread_state_pid = pid;
    }
}

static void mark_looper(int32_t tid, bool active, bool from_register = false) {
    tlock_acquire();
    thread_state_check_pid_locked();
    if (from_register && g_spawn_requested > 0) g_spawn_requested--;
    int free_idx = -1;
    for (int i = 0; i < 256; ++i) {
        if (g_looper_tids[i] == tid) {
            if (!active) {
                g_looper_tids[i] = 0;
                if (g_looper_count > 0) g_looper_count--;
            }
            tlock_release();
            return;
        }
        if (g_looper_tids[i] == 0 && free_idx < 0) free_idx = i;
    }
    if (active && free_idx >= 0) {
        g_looper_tids[free_idx] = tid;
        g_looper_count++;
    }
    tlock_release();
}

static bool maybe_request_spawn_looper() {
    tlock_acquire();
    thread_state_check_pid_locked();
    uint32_t target = g_max_threads;
    if (target > 16) target = 16;
    bool should = (target > 0) && (g_looper_count + g_spawn_requested < target);
    if (should) g_spawn_requested++;
    tlock_release();
    return should;
}

static void sync_wait_adjust(int32_t tid, int delta) {
    tlock_acquire();
    thread_state_check_pid_locked();
    int free_idx = -1;
    for (int i = 0; i < 256; ++i) {
        if (g_sync_wait[i].tid == tid) {
            g_sync_wait[i].waiting += delta;
            if (g_sync_wait[i].waiting <= 0) {
                g_sync_wait[i].waiting = 0;
                g_sync_wait[i].tid = 0;
            }
            tlock_release();
            return;
        }
        if (g_sync_wait[i].tid == 0 && free_idx < 0) free_idx = i;
    }
    if (delta > 0 && free_idx >= 0) {
        g_sync_wait[free_idx].tid = tid;
        g_sync_wait[free_idx].waiting = delta;
    }
    tlock_release();
}

static bool is_sync_waiting(int32_t tid) {
    tlock_acquire();
    thread_state_check_pid_locked();
    bool w = false;
    for (int i = 0; i < 256; ++i) {
        if (g_sync_wait[i].tid == tid && g_sync_wait[i].waiting > 0) {
            w = true;
            break;
        }
    }
    tlock_release();
    return w;
}

static uint32_t get_looper_count() {
    tlock_acquire();
    thread_state_check_pid_locked();
    uint32_t c = g_looper_count;
    tlock_release();
    return c;
}

static bool is_looper_tid(int32_t tid) {
    tlock_acquire();
    thread_state_check_pid_locked();
    bool found = false;
    for (int i = 0; i < 256; ++i) {
        if (g_looper_tids[i] == tid) {
            found = true;
            break;
        }
    }
    tlock_release();
    return found;
}

static void reply_push(int32_t tid, int32_t to_proc, int32_t to_tid) {
    tlock_acquire();
    thread_state_check_pid_locked();
    int idx = -1;
    int free_idx = -1;
    for (int i = 0; i < 256; ++i) {
        if (g_reply_stacks[i].tid == tid) {
            idx = i;
            break;
        }
        if (g_reply_stacks[i].tid == 0 && free_idx < 0) free_idx = i;
    }
    if (idx < 0) idx = free_idx;
    if (idx >= 0) {
        auto& st = g_reply_stacks[idx];
        st.tid = tid;
        if (st.depth < 16) {
            st.to_proc[st.depth] = to_proc;
            st.to_tid[st.depth] = to_tid;
            st.depth++;
        } else {
            log_fmt("[binder-err] reply_push depth overflow tid=%d\n", tid);
        }
    } else {
        log_fmt("[binder-err] reply_push table full tid=%d\n", tid);
    }
    tlock_release();
}

static bool reply_pop(int32_t tid, int32_t& to_proc, int32_t& to_tid) {
    tlock_acquire();
    thread_state_check_pid_locked();
    for (int i = 0; i < 256; ++i) {
        if (g_reply_stacks[i].tid == tid && g_reply_stacks[i].depth > 0) {
            auto& st = g_reply_stacks[i];
            st.depth--;
            to_proc = st.to_proc[st.depth];
            to_tid = st.to_tid[st.depth];
            if (st.depth == 0) st.tid = 0;
            tlock_release();
            return true;
        }
    }
    tlock_release();
    return false;
}

static uint8_t* slice_ptr(uint8_t domain, int32_t proc_idx) {
    size_t idx = static_cast<size_t>(domain) * MAX_BINDER_PROCS + static_cast<size_t>(proc_idx);
    return rt().binder_pool + idx * BINDER_SLICE_SIZE;
}

static size_t slice_file_offset(uint8_t domain, int32_t proc_idx) {
    size_t idx = static_cast<size_t>(domain) * MAX_BINDER_PROCS + static_cast<size_t>(proc_idx);
    return idx * BINDER_SLICE_SIZE;
}

static uint32_t slice_alloc(BinderProc& proc, uint32_t size) {
    if (size == 0) size = 8;
    size = (size + 7u) & ~7u;
    // Try to reuse a best-fit freed block of adequate size.
    int best_reuse = -1;
    uint32_t best_reuse_sz = UINT32_MAX;
    int free_zero = -1;
    int free_any = -1;
    bool any_used = false;
    for (uint32_t i = 0; i < MAX_SLICE_BLOCKS; ++i) {
        if (proc.blocks[i].in_use) {
            any_used = true;
        } else {
            if (proc.blocks[i].size >= size && proc.blocks[i].size < best_reuse_sz) {
                best_reuse = static_cast<int>(i);
                best_reuse_sz = proc.blocks[i].size;
            }
            if (proc.blocks[i].size == 0 && free_zero < 0) free_zero = static_cast<int>(i);
            if (free_any < 0) free_any = static_cast<int>(i);
        }
    }
    if (best_reuse >= 0) {
        SliceBlock& b = proc.blocks[best_reuse];
        b.in_use = 1;
        b.async_node_plus1 = 0;
        b.data_size = 0;
        b.offsets_offset = 0;
        b.offsets_size = 0;
        b.target_node_plus1 = 0;
        return b.offset;
    }
    if (proc.next_offset + size > BINDER_SLICE_SIZE) {
        if (!any_used) {
            proc.next_offset = 0;
            s_memset(proc.blocks, 0, sizeof(proc.blocks));
            free_zero = 0;
            free_any = 0;
        } else {
            return UINT32_MAX;
        }
    }
    // NEVER allocate an untracked buffer! Always record a SliceBlock (reclaiming a freed
    // smaller block slot if all 256 slots previously had size > 0) so async_node_plus1,
    // target_node_plus1, and offsets_size are ALWAYS tracked and freed on BC_FREE_BUFFER.
    int slot = (free_zero >= 0) ? free_zero : free_any;
    if (slot < 0) {
        return UINT32_MAX;  // all MAX_SLICE_BLOCKS genuinely in_use
    }
    uint32_t off = proc.next_offset;
    proc.next_offset += size;
    SliceBlock& b = proc.blocks[slot];
    b.offset = off;
    b.size = size;
    b.in_use = 1;
    b.async_node_plus1 = 0;
    b.data_size = 0;
    b.offsets_offset = 0;
    b.offsets_size = 0;
    b.target_node_plus1 = 0;
    return off;
}

static void slice_set_objects(BinderProc& proc, uint32_t off, uint32_t data_size,
                              uint32_t offsets_offset, uint32_t offsets_size,
                              int32_t target_node_idx = -1) {
    for (uint32_t i = 0; i < MAX_SLICE_BLOCKS; ++i) {
        if (proc.blocks[i].in_use && proc.blocks[i].offset == off) {
            proc.blocks[i].data_size = data_size;
            proc.blocks[i].offsets_offset = offsets_offset;
            proc.blocks[i].offsets_size = offsets_size;
            proc.blocks[i].target_node_plus1 =
                (target_node_idx >= 0) ? (static_cast<uint32_t>(target_node_idx) + 1u) : 0u;
            return;
        }
    }
}

static void notify_binder_proc(uint8_t domain, int32_t slot);
static void maybe_release_node_locked(BinderDomain& dom, int32_t node_idx);
static void release_slice_refs_locked(BinderDomain& dom, BinderProc& proc, int32_t slot,
                                      const SliceBlock& blk);

static void slice_free_offset(BinderDomain& dom, BinderProc& proc, int32_t slot, uint32_t off) {
    bool any_used = false;
    bool released_async = false;
    bool matched = false;
    for (uint32_t i = 0; i < MAX_SLICE_BLOCKS; ++i) {
        if (proc.blocks[i].in_use && proc.blocks[i].offset == off) {
            matched = true;
            SliceBlock copy = proc.blocks[i];
            proc.blocks[i].in_use = 0;
            proc.blocks[i].data_size = 0;
            proc.blocks[i].offsets_offset = 0;
            proc.blocks[i].offsets_size = 0;
            proc.blocks[i].target_node_plus1 = 0;
            if (proc.blocks[i].async_node_plus1 > 0) {
                uint32_t ni = proc.blocks[i].async_node_plus1 - 1;
                proc.blocks[i].async_node_plus1 = 0;
                if (ni < MAX_BINDER_NODES) {
                    dom.nodes[ni].has_async_txn = 0;
                    released_async = true;
                }
            }
            if (copy.offsets_size > 0) {
                release_slice_refs_locked(dom, proc, slot, copy);
            }
            if (copy.target_node_plus1 > 0) {
                uint32_t tn = copy.target_node_plus1 - 1;
                if (tn < MAX_BINDER_NODES && dom.nodes[tn].in_use) {
                    if (dom.nodes[tn].active_txns > 0) dom.nodes[tn].active_txns--;
                    if (dom.nodes[tn].active_txns == 0) {
                        maybe_release_node_locked(dom, static_cast<int32_t>(tn));
                    }
                }
            }
        }
        if (proc.blocks[i].in_use) any_used = true;
    }
    if (!matched) {
        log_fmt("[binder-err] slice_free unmatched slot=%d off=%u next_off=%u\n",
                slot, off, proc.next_offset);
    }
    if (!any_used) {
        proc.next_offset = 0;
        s_memset(proc.blocks, 0, sizeof(proc.blocks));
    }
    if (released_async) {
        proc.queue_seq.fetch_add(1, std::memory_order_release);
        raw_sys6(SYS_futex, reinterpret_cast<long>(&proc.queue_seq), FUTEX_WAKE, 0x7fffffff, 0, 0, 0);
        notify_binder_proc(static_cast<uint8_t>(proc.domain), slot);
    }
}

static void slice_free(BinderDomain& dom, BinderProc& proc, int32_t slot, uint64_t user_addr) {
    if (user_addr < proc.mmap_base || user_addr >= proc.mmap_base + BINDER_SLICE_SIZE) return;
    slice_free_offset(dom, proc, slot, static_cast<uint32_t>(user_addr - proc.mmap_base));
}

static void notify_binder_proc(uint8_t domain, int32_t slot) {
    if (!rt().arena) return;
    long sfd = raw_sys3(SYS_socket, AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (sfd < 0) return;
    struct sockaddr_un addr;
    s_memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    addr.sun_path[0] = '\0';
    int n = snprintf(addr.sun_path + 1, sizeof(addr.sun_path) - 1,
                     "smtrt_%u_bp_%u_%d", rt().arena->container_id, domain, slot);
    if (n > 0) {
        socklen_t slen = static_cast<socklen_t>(offsetof(struct sockaddr_un, sun_path) + 1 + n);
        uint8_t one = 1;
        raw_sys6(SYS_sendto, sfd, reinterpret_cast<long>(&one), 1, MSG_DONTWAIT,
                 reinterpret_cast<long>(&addr), slen);
    }
    raw_sys1(SYS_close, sfd);
}

static bool enqueue_work(BinderProc& proc, int32_t slot, const BinderWork& w) {
    if (proc.q_count >= MAX_BINDER_QUEUE) return false;
    proc.queue[proc.q_tail] = w;
    proc.q_tail = (proc.q_tail + 1) % MAX_BINDER_QUEUE;
    proc.q_count++;
    proc.queue_seq.fetch_add(1, std::memory_order_release);
    raw_sys6(SYS_futex, reinterpret_cast<long>(&proc.queue_seq), FUTEX_WAKE, 0x7fffffff, 0, 0, 0);
    notify_binder_proc(static_cast<uint8_t>(proc.domain), slot);
    return true;
}

static bool dequeue_work_for(BinderDomain& dom, BinderProc& proc, int32_t tid,
                             bool allow_general, BinderWork& out) {
    if (proc.q_count == 0) return false;
    int match = -1;
    // Pass 0: immediate per-thread responses (BR_TRANSACTION_COMPLETE, BR_INCREFS/ACQUIRE,
    // BR_DEAD_REPLY, etc.) MUST always be delivered BEFORE any queued BW_REPLY from an outer call!
    for (uint32_t i = 0; i < proc.q_count; ++i) {
        uint32_t idx = (proc.q_head + i) % MAX_BINDER_QUEUE;
        if (proc.queue[idx].target_tid == tid && proc.queue[idx].kind != BW_REPLY) {
            match = static_cast<int>(i);
            break;
        }
    }
    // Pass 1: BW_REPLY explicitly addressed to this tid.
    if (match < 0) {
        for (uint32_t i = 0; i < proc.q_count; ++i) {
            uint32_t idx = (proc.q_head + i) % MAX_BINDER_QUEUE;
            if (proc.queue[idx].target_tid == tid) {
                match = static_cast<int>(i);
                break;
            }
        }
    }
    // Pass 2: only idle looper threads (or context manager) pull general incoming transactions (target_tid == 0).
    // Serialize TF_ONE_WAY transactions strictly FIFO per target BinderNode (matching Linux kernel binder.c).
    if (match < 0 && allow_general) {
        for (uint32_t i = 0; i < proc.q_count; ++i) {
            uint32_t idx = (proc.q_head + i) % MAX_BINDER_QUEUE;
            const BinderWork& cand = proc.queue[idx];
            if (cand.target_tid == 0) {
                if (cand.kind == BW_TRANSACTION && (cand.flags & TF_ONE_WAY) &&
                    cand.target_node >= 0 &&
                    cand.target_node < static_cast<int32_t>(MAX_BINDER_NODES) &&
                    dom.nodes[cand.target_node].has_async_txn) {
                    continue;
                }
                match = static_cast<int>(i);
                break;
            }
        }
    }
    if (match < 0) return false;

    uint32_t mi = static_cast<uint32_t>(match);
    uint32_t midx = (proc.q_head + mi) % MAX_BINDER_QUEUE;
    out = proc.queue[midx];
    for (uint32_t j = mi; j > 0; --j) {
        uint32_t dst = (proc.q_head + j) % MAX_BINDER_QUEUE;
        uint32_t src = (proc.q_head + j - 1) % MAX_BINDER_QUEUE;
        proc.queue[dst] = proc.queue[src];
    }
    proc.q_head = (proc.q_head + 1) % MAX_BINDER_QUEUE;
    proc.q_count--;

    if (out.kind == BW_TRANSACTION && (out.flags & TF_ONE_WAY) &&
        out.target_node >= 0 && out.target_node < static_cast<int32_t>(MAX_BINDER_NODES)) {
        dom.nodes[out.target_node].has_async_txn = 1;
        for (uint32_t bi = 0; bi < MAX_SLICE_BLOCKS; ++bi) {
            if (proc.blocks[bi].in_use && proc.blocks[bi].offset == out.data_offset) {
                proc.blocks[bi].async_node_plus1 = static_cast<uint32_t>(out.target_node) + 1;
                break;
            }
        }
    }
    return true;
}

// Find or create a BinderNode in domain for (owner_proc, ptr, cookie).
static int32_t get_or_create_node(BinderDomain& dom, int32_t owner_proc,
                                  uint64_t ptr, uint64_t cookie, uint32_t flags,
                                  bool* created = nullptr) {
    if (created) *created = false;
    int32_t free_idx = -1;
    for (uint32_t i = 0; i < MAX_BINDER_NODES; ++i) {
        if (dom.nodes[i].in_use) {
            if (dom.nodes[i].owner_proc == owner_proc && dom.nodes[i].ptr == ptr) {
                return static_cast<int32_t>(i);
            }
        } else if (free_idx < 0) {
            free_idx = static_cast<int32_t>(i);
        }
    }
    if (free_idx < 0) return -1;
    BinderNode& n = dom.nodes[free_idx];
    s_memset(&n, 0, sizeof(n));
    n.in_use = 1;
    n.owner_proc = owner_proc;
    n.ptr = ptr;
    n.cookie = cookie;
    n.flags = flags;
    n.has_weak_ref = 0;
    n.has_strong_ref = 0;
    n.pending_weak_ref = 0;
    n.pending_strong_ref = 0;
    n.active_txns = 0;
    if (created) *created = true;
    return free_idx;
}

static void ensure_node_refs_locked(BinderDomain& dom, int32_t nidx, bool want_strong,
                                    int32_t preferred_tid) {
    if (nidx < 0 || nidx >= static_cast<int32_t>(MAX_BINDER_NODES)) return;
    BinderNode& node = dom.nodes[nidx];
    if (!node.in_use || node.ptr == 0) return;
    int32_t owner = node.owner_proc;
    if (owner < 0 || owner >= static_cast<int32_t>(MAX_BINDER_PROCS)) return;
    if (dom.procs[owner].host_pid.load(std::memory_order_relaxed) == 0) return;

    if (!node.has_weak_ref) {
        node.has_weak_ref = 1;
        node.pending_weak_ref = 1;
        BinderWork iw{};
        iw.kind = BW_INCREFS;
        iw.target_tid = preferred_tid;
        iw.target_ptr = node.ptr;
        iw.cookie = node.cookie;
        enqueue_work(dom.procs[owner], owner, iw);
    }
    if (want_strong && !node.has_strong_ref) {
        node.has_strong_ref = 1;
        node.pending_strong_ref = 1;
        BinderWork aw{};
        aw.kind = BW_ACQUIRE;
        aw.target_tid = preferred_tid;
        aw.target_ptr = node.ptr;
        aw.cookie = node.cookie;
        enqueue_work(dom.procs[owner], owner, aw);
    }
}

// Find or create a BinderRef handle in proc pointing to node_idx and add an in-flight parcel ref.
static uint32_t get_or_create_ref(BinderDomain& dom, BinderProc& proc, int32_t node_idx,
                                  bool is_strong) {
    if (node_idx == dom.context_mgr_node) return 0;
    int32_t free_idx = -1;
    for (uint32_t i = 0; i < MAX_BINDER_REFS; ++i) {
        if (proc.refs[i].in_use) {
            if (proc.refs[i].node_idx == node_idx) {
                if (is_strong) proc.refs[i].pending_strong++;
                else proc.refs[i].pending_weak++;
                return proc.refs[i].handle;
            }
        } else if (free_idx < 0) {
            free_idx = static_cast<int32_t>(i);
        }
    }
    if (free_idx < 0) return 0;
    uint32_t h = ++proc.next_handle;
    proc.refs[free_idx].in_use = 1;
    proc.refs[free_idx].handle = h;
    proc.refs[free_idx].node_idx = node_idx;
    proc.refs[free_idx].strong_refs = 0;
    proc.refs[free_idx].weak_refs = 0;
    proc.refs[free_idx].pending_strong = is_strong ? 1u : 0u;
    proc.refs[free_idx].pending_weak = is_strong ? 0u : 1u;
    return h;
}

static BinderRef* find_ref_by_handle(BinderProc& proc, uint32_t handle) {
    if (handle == 0) return nullptr;
    for (uint32_t i = 0; i < MAX_BINDER_REFS; ++i) {
        if (proc.refs[i].in_use && proc.refs[i].handle == handle) {
            return &proc.refs[i];
        }
    }
    return nullptr;
}

// Recompute whether any live BinderProc still holds strong/any references to node_idx;
// deliver BR_RELEASE / BR_DECREFS to owner_proc only AFTER BC_ACQUIRE_DONE / BC_INCREFS_DONE
// so BR_RELEASE can never race ahead of BR_ACQUIRE on a multi-threaded server like SurfaceFlinger.
static void maybe_release_node_locked(BinderDomain& dom, int32_t node_idx) {
    if (node_idx < 0 || node_idx >= static_cast<int32_t>(MAX_BINDER_NODES)) return;
    if (node_idx == dom.context_mgr_node) return;
    BinderNode& node = dom.nodes[node_idx];
    if (!node.in_use) return;

    bool any_strong = false;
    bool any_ref = false;
    for (uint32_t pi = 0; pi < MAX_BINDER_PROCS; ++pi) {
        if (dom.procs[pi].host_pid.load(std::memory_order_relaxed) == 0) continue;
        for (uint32_t ri = 0; ri < MAX_BINDER_REFS; ++ri) {
            const BinderRef& r = dom.procs[pi].refs[ri];
            if (r.in_use && r.node_idx == node_idx) {
                any_ref = true;
                if (r.strong_refs > 0 || r.pending_strong > 0) {
                    any_strong = true;
                    break;
                }
            }
        }
        if (any_strong) break;
    }

    int32_t owner = node.owner_proc;
    bool owner_alive = (owner >= 0 && owner < static_cast<int32_t>(MAX_BINDER_PROCS) &&
                        dom.procs[owner].host_pid.load(std::memory_order_relaxed) != 0);
    if (!owner_alive) {
        // Dead node (matching Linux kernel binder.c node->proc == NULL): keep node.in_use=1
        // while any live BinderProc still holds a BinderRef to it so forwarding the dead
        // handle keeps BINDER_TYPE_HANDLE (preserving parcel stability) and returns DEAD_OBJECT.
        // Reclaim once the last BinderRef is released.
        if (!any_ref) {
            node.in_use = 0;
            node.owner_proc = -1;
            node.has_async_txn = 0;
            node.active_txns = 0;
        }
        return;
    }

    if (node.ptr == 0) return;
    // Never deliver BR_RELEASE / BR_DECREFS while any BR_TRANSACTION targeting this node
    // is still queued or executing in owner_proc (matches Linux kernel internal_strong_refs).
    if (node.active_txns > 0) return;

    if (!any_strong && node.has_strong_ref && !node.pending_strong_ref) {
        node.has_strong_ref = 0;
        BinderWork rw{};
        rw.kind = BW_RELEASE;
        rw.target_tid = 0;
        rw.target_ptr = node.ptr;
        rw.cookie = node.cookie;
        enqueue_work(dom.procs[owner], owner, rw);
    }
    if (!any_ref && !node.has_strong_ref && !node.pending_strong_ref &&
        node.has_weak_ref && !node.pending_weak_ref) {
        node.has_weak_ref = 0;
        BinderWork dw{};
        dw.kind = BW_DECREFS;
        dw.target_tid = 0;
        dw.target_ptr = node.ptr;
        dw.cookie = node.cookie;
        enqueue_work(dom.procs[owner], owner, dw);
        node.in_use = 0;
        node.owner_proc = -1;
        node.has_async_txn = 0;
    }
}

static void release_slice_refs_locked(BinderDomain& dom, BinderProc& proc, int32_t slot,
                                      const SliceBlock& blk) {
    if (blk.offsets_size == 0 || !rt().binder_pool) return;
    uint8_t* base = slice_ptr(static_cast<uint8_t>(proc.domain), slot);
    uint32_t num_offs = blk.offsets_size / sizeof(binder_size_t);
    const auto* offsets = reinterpret_cast<const binder_size_t*>(base + blk.offsets_offset);
    for (uint32_t i = 0; i < num_offs; ++i) {
        binder_size_t o = offsets[i];
        if (o + sizeof(flat_binder_object) > blk.data_size) continue;
        const auto* fp = reinterpret_cast<const flat_binder_object*>(base + blk.offset + o);
        if (fp->hdr.type != BINDER_TYPE_HANDLE && fp->hdr.type != BINDER_TYPE_WEAK_HANDLE) continue;
        BinderRef* ref = find_ref_by_handle(proc, fp->handle);
        if (!ref) continue;
        int32_t nidx = ref->node_idx;
        if (fp->hdr.type == BINDER_TYPE_HANDLE) {
            if (ref->pending_strong > 0) ref->pending_strong--;
        } else {
            if (ref->pending_weak > 0) ref->pending_weak--;
        }
        if (ref->strong_refs == 0 && ref->weak_refs == 0 &&
            ref->pending_strong == 0 && ref->pending_weak == 0) {
            ref->in_use = 0;
        }
        maybe_release_node_locked(dom, nidx);
    }
}

static int32_t lookup_ref_node(BinderDomain& dom, BinderProc& proc, uint32_t handle) {
    if (handle == 0) return dom.context_mgr_node;
    for (uint32_t i = 0; i < MAX_BINDER_REFS; ++i) {
        if (proc.refs[i].in_use && proc.refs[i].handle == handle) {
            return proc.refs[i].node_idx;
        }
    }
    return -1;
}

// --- SCM_RIGHTS FD Relay for BINDER_TYPE_FD ---
// Protocol:
//   PUT: client connects, sends {cmd=1, token} + SCM_RIGHTS(fd), receives 1-byte ack.
//   GET: client connects, sends {cmd=2, token}, receives 1-byte ack + SCM_RIGHTS(fd).
static int fd_relay_connect() {
    if (!rt().arena) return -1;
    long sfd = raw_sys3(SYS_socket, AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (sfd < 0) return -1;
    struct sockaddr_un addr;
    s_memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    size_t nlen = s_strlen(rt().arena->fd_relay_sock);
    if (nlen + 1 >= sizeof(addr.sun_path)) {
        raw_sys1(SYS_close, sfd);
        return -1;
    }
    addr.sun_path[0] = '\0';
    s_memcpy(addr.sun_path + 1, rt().arena->fd_relay_sock, nlen);
    socklen_t slen = static_cast<socklen_t>(offsetof(struct sockaddr_un, sun_path) + 1 + nlen);
    long cr = -1;
    for (int attempt = 0; attempt < 5; ++attempt) {
        cr = raw_sys3(SYS_connect, sfd, reinterpret_cast<long>(&addr), slen);
        if (cr == 0) break;
        if (cr != -EAGAIN && cr != -ECONNREFUSED && cr != -EINTR) break;
        struct timespec ts{0, 10000000L};  // 10 ms
        raw_sys2(SYS_nanosleep, reinterpret_cast<long>(&ts), 0);
    }
    if (cr < 0) {
        raw_sys1(SYS_close, sfd);
        return -1;
    }
    struct timeval tv{5, 0};
    raw_sys5(SYS_setsockopt, sfd, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<long>(&tv), sizeof(tv));
    raw_sys5(SYS_setsockopt, sfd, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<long>(&tv), sizeof(tv));
    return static_cast<int>(sfd);
}

struct FdRelayMsg {
    uint32_t cmd;
    uint32_t token;
};

static uint32_t fd_relay_put(int fd) {
    int sfd = fd_relay_connect();
    if (sfd < 0) return 0;
    uint32_t token = rt().arena->next_fd_token.fetch_add(1, std::memory_order_relaxed);
    FdRelayMsg msg{1, token};
    struct iovec iov{&msg, sizeof(msg)};
    union {
        struct cmsghdr align;
        char buf[CMSG_SPACE(sizeof(int))];
    } u;
    s_memset(&u, 0, sizeof(u));
    struct msghdr mh;
    s_memset(&mh, 0, sizeof(mh));
    mh.msg_iov = &iov;
    mh.msg_iovlen = 1;
    mh.msg_control = u.buf;
    mh.msg_controllen = sizeof(u.buf);
    struct cmsghdr* cm = CMSG_FIRSTHDR(&mh);
    cm->cmsg_level = SOL_SOCKET;
    cm->cmsg_type = SCM_RIGHTS;
    cm->cmsg_len = CMSG_LEN(sizeof(int));
    s_memcpy(CMSG_DATA(cm), &fd, sizeof(int));

    long r = raw_sys3(SYS_sendmsg, sfd, reinterpret_cast<long>(&mh), MSG_NOSIGNAL);
    uint8_t ack = 0;
    if (r > 0) raw_sys3(SYS_read, sfd, reinterpret_cast<long>(&ack), 1);
    raw_sys1(SYS_close, sfd);
    return (r > 0 && ack == 1) ? token : 0;
}

static int fd_relay_get(uint32_t token) {
    if (token == 0) return -1;
    int sfd = fd_relay_connect();
    if (sfd < 0) return -1;
    FdRelayMsg msg{2, token};
    if (raw_sys3(SYS_write, sfd, reinterpret_cast<long>(&msg), sizeof(msg)) != sizeof(msg)) {
        raw_sys1(SYS_close, sfd);
        return -1;
    }
    uint8_t ack = 0;
    struct iovec iov{&ack, 1};
    union {
        struct cmsghdr align;
        char buf[CMSG_SPACE(sizeof(int))];
    } u;
    s_memset(&u, 0, sizeof(u));
    struct msghdr mh;
    s_memset(&mh, 0, sizeof(mh));
    mh.msg_iov = &iov;
    mh.msg_iovlen = 1;
    mh.msg_control = u.buf;
    mh.msg_controllen = sizeof(u.buf);

    int out_fd = -1;
    long r = raw_sys3(SYS_recvmsg, sfd, reinterpret_cast<long>(&mh), 0);
    if (r > 0 && ack == 1) {
        struct cmsghdr* cm = CMSG_FIRSTHDR(&mh);
        if (cm && cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS) {
            s_memcpy(&out_fd, CMSG_DATA(cm), sizeof(int));
        }
    }
    raw_sys1(SYS_close, sfd);
    return out_fd;
}

static void cleanup_dead_proc_locked(BinderDomain& dom, int32_t slot);

static void reap_dead_binder_procs() {
    if (!rt().arena) return;
    for (uint32_t d = 0; d < MAX_BINDER_DOMAINS; ++d) {
        BinderDomain& dom = rt().arena->binder[d];
        dom.lock.lock();
        for (uint32_t i = 0; i < MAX_BINDER_PROCS; ++i) {
            int32_t p = dom.procs[i].host_pid.load(std::memory_order_relaxed);
            if (p > 0 && raw_sys2(SYS_kill, p, 0) == -ESRCH) {
                cleanup_dead_proc_locked(dom, static_cast<int32_t>(i));
            }
        }
        dom.lock.unlock();
    }
}

void binder_cleanup_dead_pid(int32_t pid) {
    if (!rt().arena || pid <= 0) return;
    for (uint32_t d = 0; d < MAX_BINDER_DOMAINS; ++d) {
        BinderDomain& dom = rt().arena->binder[d];
        dom.lock.lock();
        for (uint32_t i = 0; i < MAX_BINDER_PROCS; ++i) {
            if (dom.procs[i].host_pid.load(std::memory_order_relaxed) == pid) {
                cleanup_dead_proc_locked(dom, static_cast<int32_t>(i));
            }
        }
        dom.lock.unlock();
    }
}

static void* fd_relay_thread_main(void* arg) {
    int sfd = static_cast<int>(reinterpret_cast<intptr_t>(arg));
    struct Slot { uint32_t token; int fd; uint64_t created_ms; };
    constexpr size_t kRelaySlots = 1024;
    Slot slots[kRelaySlots];
    s_memset(slots, 0, sizeof(slots));
    for (auto& s : slots) s.fd = -1;
    size_t evict_cursor = 0;

    while (true) {
        struct pollfd pfd{sfd, POLLIN, 0};
        int pr = poll(&pfd, 1, 500);
        if (pr == 0) {
            // Reclaim any unclaimed relayed FDs (e.g. from evicted/crashed receivers) after 15s
            // so 5 MB gralloc memfds can never accumulate in smt-init!
            uint64_t now = boottime_ms();
            for (auto& s : slots) {
                if (s.fd >= 0 && now > s.created_ms + 15000ULL) {
                    close(s.fd);
                    s.fd = -1;
                    s.token = 0;
                    s.created_ms = 0;
                }
            }
            continue;
        }
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        int cfd = accept4(sfd, nullptr, nullptr, SOCK_CLOEXEC);
        if (cfd < 0) {
            if (errno == EINTR) continue;
            break;
        }
        struct timeval ctv{5, 0};
        setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &ctv, sizeof(ctv));
        setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &ctv, sizeof(ctv));
        FdRelayMsg msg{};
        struct iovec iov{&msg, sizeof(msg)};
        union {
            struct cmsghdr align;
            char buf[CMSG_SPACE(sizeof(int))];
        } u;
        s_memset(&u, 0, sizeof(u));
        struct msghdr mh;
        s_memset(&mh, 0, sizeof(mh));
        mh.msg_iov = &iov;
        mh.msg_iovlen = 1;
        mh.msg_control = u.buf;
        mh.msg_controllen = sizeof(u.buf);
        ssize_t n = recvmsg(cfd, &mh, MSG_CMSG_CLOEXEC);
        if (n == sizeof(msg)) {
            if (msg.cmd == 1) {
                int rfd = -1;
                struct cmsghdr* cm = CMSG_FIRSTHDR(&mh);
                if (cm && cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS) {
                    s_memcpy(&rfd, CMSG_DATA(cm), sizeof(int));
                }
                uint8_t ack = 0;
                if (rfd >= 0) {
                    uint64_t now = boottime_ms();
                    for (auto& s : slots) {
                        if (s.fd < 0) {
                            s.token = msg.token;
                            s.fd = rfd;
                            s.created_ms = now;
                            ack = 1;
                            break;
                        }
                    }
                    if (!ack) {
                        // Evict oldest unclaimed FD slot instead of leaking or rejecting new FDs.
                        if (slots[evict_cursor].fd >= 0) close(slots[evict_cursor].fd);
                        slots[evict_cursor].token = msg.token;
                        slots[evict_cursor].fd = rfd;
                        slots[evict_cursor].created_ms = now;
                        evict_cursor = (evict_cursor + 1) % kRelaySlots;
                        ack = 1;
                    }
                }
                (void)send(cfd, &ack, 1, MSG_NOSIGNAL);
            } else if (msg.cmd == 2) {
                int found_fd = -1;
                for (auto& s : slots) {
                    if (s.fd >= 0 && s.token == msg.token) {
                        found_fd = s.fd;
                        s.fd = -1;
                        s.token = 0;
                        break;
                    }
                }
                uint8_t ack = (found_fd >= 0) ? 1 : 0;
                struct iovec oiov{&ack, 1};
                struct msghdr omh;
                s_memset(&omh, 0, sizeof(omh));
                omh.msg_iov = &oiov;
                omh.msg_iovlen = 1;
                if (found_fd >= 0) {
                    s_memset(&u, 0, sizeof(u));
                    omh.msg_control = u.buf;
                    omh.msg_controllen = sizeof(u.buf);
                    struct cmsghdr* cm = CMSG_FIRSTHDR(&omh);
                    cm->cmsg_level = SOL_SOCKET;
                    cm->cmsg_type = SCM_RIGHTS;
                    cm->cmsg_len = CMSG_LEN(sizeof(int));
                    s_memcpy(CMSG_DATA(cm), &found_fd, sizeof(int));
                }
                (void)sendmsg(cfd, &omh, MSG_NOSIGNAL);
                if (found_fd >= 0) close(found_fd);
            }
        }
        close(cfd);
    }
    close(sfd);
    return nullptr;
}

bool binder_start_fd_relay() {
    int sfd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (sfd < 0) return false;

    struct sockaddr_un addr;
    s_memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    size_t nlen = s_strlen(rt().arena->fd_relay_sock);
    addr.sun_path[0] = '\0';
    s_memcpy(addr.sun_path + 1, rt().arena->fd_relay_sock, nlen);
    socklen_t slen = static_cast<socklen_t>(offsetof(struct sockaddr_un, sun_path) + 1 + nlen);
    if (bind(sfd, reinterpret_cast<struct sockaddr*>(&addr), slen) < 0 || listen(sfd, 128) < 0) {
        log_fmt("[smtrt] fd_relay bind failed: %d\n", errno);
        close(sfd);
        return false;
    }

    if (runtime_flags() & SMT_FLAG_THREAD_HELPERS) {
        pthread_t rth{};
        if (pthread_create(&rth, nullptr, [](void*) -> void* {
                while (true) {
                    usleep(200000);
                    reap_dead_binder_procs();
                }
                return nullptr;
            }, nullptr) == 0) {
            pthread_detach(rth);
        }
        pthread_t th{};
        if (pthread_create(&th, nullptr, fd_relay_thread_main,
                           reinterpret_cast<void*>(static_cast<intptr_t>(sfd))) != 0) {
            close(sfd);
            return false;
        }
        pthread_detach(th);
        return true;
    }

    pid_t ppid = getpid();
    pid_t pid = fork();
    if (pid < 0) {
        close(sfd);
        return false;
    }
    if (pid == 0) {
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        if (getppid() != ppid) _exit(0);
        fd_relay_thread_main(reinterpret_cast<void*>(static_cast<intptr_t>(sfd)));
        _exit(0);
    }
    close(sfd);
    return true;
}

static void cleanup_dead_proc_locked(BinderDomain& dom, int32_t slot) {
    if (slot < 0 || slot >= static_cast<int32_t>(MAX_BINDER_PROCS)) return;
    // Mark slot dead FIRST so maybe_release_node_locked() ignores this dying proc!
    dom.procs[slot].host_pid.store(0, std::memory_order_release);

    // Release all BinderRefs held by this dying process so owners (especially SurfaceFlinger!)
    // receive BR_RELEASE / BR_DECREFS and destroy old Layers & GraphicBuffers immediately.
    for (auto& r : dom.procs[slot].refs) {
        if (r.in_use) {
            int32_t nidx = r.node_idx;
            r.in_use = 0;
            r.strong_refs = 0;
            r.weak_refs = 0;
            r.pending_strong = 0;
            r.pending_weak = 0;
            maybe_release_node_locked(dom, nidx);
        }
    }

    // Notify death subscribers and detach all nodes owned by this slot (matching Linux
    // kernel binder_deferred_release: set node->proc = NULL / owner_proc = -1 and keep
    // live procs' BinderRefs intact until they release them, so forwarding a dead handle
    // in a Parcel such as WindowInfosUpdate keeps BINDER_TYPE_HANDLE with valid stability).
    for (uint32_t ni = 0; ni < MAX_BINDER_NODES; ++ni) {
        if (dom.nodes[ni].in_use && dom.nodes[ni].owner_proc == slot) {
            for (uint32_t pi = 0; pi < MAX_BINDER_PROCS; ++pi) {
                if (static_cast<int32_t>(pi) == slot) continue;
                if (dom.procs[pi].host_pid.load(std::memory_order_relaxed) == 0) continue;
                for (auto& d : dom.procs[pi].deaths) {
                    if (d.in_use && d.node_idx == static_cast<int32_t>(ni)) {
                        BinderWork dw{};
                        dw.kind = BW_DEAD_BINDER;
                        dw.target_tid = 0;
                        dw.target_ptr = d.cookie;
                        enqueue_work(dom.procs[pi], static_cast<int32_t>(pi), dw);
                        d.in_use = 0;
                    }
                }
            }
            if (dom.context_mgr_node == static_cast<int32_t>(ni)) {
                dom.context_mgr_node = -1;
                dom.context_mgr_proc = -1;
            }
            dom.nodes[ni].owner_proc = -1;
            dom.nodes[ni].has_async_txn = 0;
            dom.nodes[ni].active_txns = 0;
            dom.nodes[ni].has_strong_ref = 0;
            dom.nodes[ni].has_weak_ref = 0;
            dom.nodes[ni].pending_strong_ref = 0;
            dom.nodes[ni].pending_weak_ref = 0;
            maybe_release_node_locked(dom, static_cast<int32_t>(ni));
        }
    }
}

long binder_open(uint8_t domain, int flags) {
    if (!rt().arena || domain >= MAX_BINDER_DOMAINS) return -ENODEV;
    int sflags = SOCK_DGRAM | SOCK_NONBLOCK | ((flags & O_CLOEXEC) ? SOCK_CLOEXEC : 0);
    long fd = raw_sys3(SYS_socket, AF_UNIX, sflags, 0);
    if (fd < 0) return fd;

    BinderDomain& dom = rt().arena->binder[domain];
    int pid = static_cast<int>(raw_sys0(SYS_getpid));

    dom.lock.lock();
    int32_t slot = -1;
    for (uint32_t i = 0; i < MAX_BINDER_PROCS; ++i) {
        int32_t p = dom.procs[i].host_pid.load(std::memory_order_relaxed);
        if (p != 0 && raw_sys2(SYS_kill, p, 0) == -ESRCH) {
            cleanup_dead_proc_locked(dom, static_cast<int32_t>(i));
            p = 0;
        }
        if (p == 0 && slot < 0) {
            slot = static_cast<int32_t>(i);
        }
    }
    if (slot < 0) {
        dom.lock.unlock();
        raw_sys1(SYS_close, fd);
        return -ENOMEM;
    }
    BinderProc& bp = dom.procs[slot];
    s_memset(&bp, 0, sizeof(bp));
    bp.domain = domain;
    bp.host_pid.store(pid, std::memory_order_release);
    dom.lock.unlock();

    // Bind abstract DGRAM socket so epoll_wait() on this binder fd wakes when work arrives!
    struct sockaddr_un addr;
    s_memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    addr.sun_path[0] = '\0';
    int n = snprintf(addr.sun_path + 1, sizeof(addr.sun_path) - 1,
                     "smtrt_%u_bp_%u_%d", rt().arena->container_id, domain, slot);
    if (n > 0) {
        socklen_t slen = static_cast<socklen_t>(offsetof(struct sockaddr_un, sun_path) + 1 + n);
        raw_sys3(SYS_bind, fd, reinterpret_cast<long>(&addr), slen);
    }

    if (auto* v = vfd_get(static_cast<int>(fd))) {
        s_memset(v, 0, sizeof(*v));
        v->kind = VFD_BINDER;
        v->domain = domain;
        v->nonblock = (flags & O_NONBLOCK) ? 1 : 0;
        v->binder_proc = slot;
    }
    dbg_fmt("[binder] open domain=%u fd=%ld slot=%d pid=%d\n", domain, fd, slot, pid);
    return fd;
}

void binder_close(int fd) {
    VfdEntry* v = vfd_get(fd);
    if (!v || v->kind != VFD_BINDER || !rt().arena) return;
    BinderDomain& dom = rt().arena->binder[v->domain];
    int32_t slot = v->binder_proc;

    dom.lock.lock();
    int32_t my_pid = static_cast<int32_t>(raw_sys0(SYS_getpid));
    if (slot >= 0 && slot < static_cast<int32_t>(MAX_BINDER_PROCS) &&
        dom.procs[slot].host_pid.load(std::memory_order_acquire) == my_pid) {
        cleanup_dead_proc_locked(dom, slot);
    }
    dom.lock.unlock();
}

long binder_mmap(int fd, void* addr, size_t length, int prot, int flags, off_t offset) {
    VfdEntry* v = vfd_get(fd);
    if (!v || v->kind != VFD_BINDER || !rt().arena) return -EBADF;
    size_t map_len = length;
    if (map_len == 0 || map_len > BINDER_SLICE_SIZE) map_len = BINDER_SLICE_SIZE;
    off_t foff = static_cast<off_t>(slice_file_offset(v->domain, v->binder_proc));

    long mapped = raw_sys6(SYS_mmap, reinterpret_cast<long>(addr), static_cast<long>(map_len),
                           prot, MAP_SHARED, rt().bpool_fd, foff);
    if (mapped < 0 && mapped > -4096) return mapped;

    BinderDomain& dom = rt().arena->binder[v->domain];
    dom.lock.lock();
    dom.procs[v->binder_proc].mmap_base = static_cast<uint64_t>(mapped);
    dom.procs[v->binder_proc].mmap_size = map_len;
    dom.lock.unlock();
    dbg_fmt("[binder] mmap fd=%d slot=%d base=%p len=%zu\n",
            fd, v->binder_proc, reinterpret_cast<void*>(mapped), map_len);
    return mapped;
}

static bool send_transaction(BinderDomain& dom, uint8_t domain, int32_t src_slot,
                             const binder_transaction_data& tr, bool is_reply,
                             size_t extra_buffers_size) {
    int32_t cur_tid = static_cast<int32_t>(raw_sys0(SYS_gettid));
    ProcEntry* pe = proc_current();
    // Always report the real host PID so Zygote-forked apps match ActivityManager's ProcessRecord!
    int32_t sender_pid = static_cast<int32_t>(raw_sys0(SYS_getpid));
    uint32_t sender_euid = pe ? pe->euid : 0;

    int32_t dst_slot = -1;
    int32_t target_node_idx = -1;
    uint64_t dst_ptr = 0;
    uint64_t dst_cookie = 0;
    uint32_t dst_node_flags = 0;
    int32_t dst_tid = 0;

    if (is_reply) {
        if (!reply_pop(cur_tid, dst_slot, dst_tid)) {
            log_fmt("[binder-err] reply_pop failed src=%d tid=%d\n", src_slot, cur_tid);
            return false;
        }
    } else {
        int32_t node_idx = lookup_ref_node(dom, dom.procs[src_slot], tr.target.handle);
        if (node_idx < 0 || !dom.nodes[node_idx].in_use) {
            log_fmt("[binder-err] bad handle=%u src=%d\n", tr.target.handle, src_slot);
            return false;
        }
        target_node_idx = node_idx;
        dst_slot = dom.nodes[node_idx].owner_proc;
        dst_ptr = dom.nodes[node_idx].ptr;
        dst_cookie = dom.nodes[node_idx].cookie;
        dst_node_flags = dom.nodes[node_idx].flags;
    }

    int32_t dst_pid = (dst_slot >= 0 && dst_slot < static_cast<int32_t>(MAX_BINDER_PROCS))
                          ? dom.procs[dst_slot].host_pid.load(std::memory_order_relaxed)
                          : 0;
    if (dst_pid == 0 || raw_sys2(SYS_kill, dst_pid, 0) == -ESRCH) {
        if (dst_slot >= 0 && dst_slot < static_cast<int32_t>(MAX_BINDER_PROCS)) {
            cleanup_dead_proc_locked(dom, dst_slot);
            dom.procs[dst_slot].host_pid.store(0, std::memory_order_release);
        }
        log_fmt("[binder-err] dead dst=%d is_reply=%d src=%d\n", dst_slot, is_reply ? 1 : 0, src_slot);
        return false;
    }

    BinderProc& dst = dom.procs[dst_slot];
    uint32_t data_sz = static_cast<uint32_t>(tr.data_size);
    uint32_t off_sz = static_cast<uint32_t>(tr.offsets_size);
    uint32_t aligned_data = (data_sz + 7u) & ~7u;
    uint32_t extra_sz = static_cast<uint32_t>((extra_buffers_size + 7u) & ~7u);
    const char* secctx_str = (pe && pe->selinux_ctx[0]) ? pe->selinux_ctx : "u:r:su:s0";
    bool want_secctx = !is_reply && ((dst_node_flags & FLAT_BINDER_FLAG_TXN_SECURITY_CTX) != 0);
    uint32_t secctx_sz = want_secctx ? static_cast<uint32_t>((s_strlen(secctx_str) + 1 + 7u) & ~7u) : 0;
    uint32_t total_sz = aligned_data + off_sz + extra_sz + secctx_sz;

    uint32_t buf_off = slice_alloc(dst, total_sz);
    if (buf_off == UINT32_MAX) {
        log_fmt("[binder-err] slice_alloc OOM dst=%d sz=%u\n", dst_slot, total_sz);
        return false;
    }

    uint8_t* dst_base = slice_ptr(domain, dst_slot);
    if (data_sz > 0) {
        s_memcpy(dst_base + buf_off, reinterpret_cast<const void*>(tr.data.ptr.buffer), data_sz);
    }
    if (off_sz > 0) {
        s_memcpy(dst_base + buf_off + aligned_data,
                 reinterpret_cast<const void*>(tr.data.ptr.offsets), off_sz);
    }
    uint32_t secctx_off = binder_compute_secctx_offset(want_secctx, buf_off, aligned_data, off_sz, extra_sz);
    if (want_secctx) {
        s_memcpy(dst_base + secctx_off, secctx_str, s_strlen(secctx_str) + 1);
    }

    BinderWork w{};
    w.kind = is_reply ? BW_REPLY : BW_TRANSACTION;
    w.target_tid = dst_tid;
    w.target_node = target_node_idx;
    w.sender_proc = src_slot;
    w.sender_tid = cur_tid;
    w.sender_pid = sender_pid;
    w.sender_euid = sender_euid;
    w.target_ptr = dst_ptr;
    w.cookie = dst_cookie;
    w.code = tr.code;
    w.flags = tr.flags;
    w.data_offset = buf_off;
    w.data_size = data_sz;
    w.offsets_offset = buf_off + aligned_data;
    w.offsets_size = off_sz;
    w.secctx_offset = secctx_off;

    // Translate binder objects inside the copied payload!
    uint32_t extra_cursor = buf_off + aligned_data + off_sz;
    uint32_t num_offs = off_sz / sizeof(binder_size_t);
    auto* offsets = reinterpret_cast<binder_size_t*>(dst_base + w.offsets_offset);
    for (uint32_t i = 0; i < num_offs; ++i) {
        binder_size_t o = offsets[i];
        if (o + sizeof(binder_object_header) > data_sz) continue;
        auto* hdr = reinterpret_cast<binder_object_header*>(dst_base + buf_off + o);
        switch (hdr->type) {
            case BINDER_TYPE_BINDER:
            case BINDER_TYPE_WEAK_BINDER: {
                auto* fp = reinterpret_cast<flat_binder_object*>(hdr);
                uint64_t orig_ptr = fp->binder;
                uint64_t orig_cookie = fp->cookie;
                if (orig_ptr == 0 && orig_cookie == 0) {
                    // Valid null binder written by Parcel::flattenBinder(nullptr); leave untouched.
                    break;
                }
                if (src_slot == dst_slot) {
                    // Same process: local pointer stays valid as BINDER_TYPE_BINDER.
                    break;
                }
                bool is_strong = (hdr->type == BINDER_TYPE_BINDER);
                bool is_new = false;
                int32_t nidx = get_or_create_node(dom, src_slot, orig_ptr, orig_cookie, fp->flags,
                                                  &is_new);
                if (nidx < 0) {
                    log_fmt("[binder-err] BinderNode table full src=%d dst=%d\n", src_slot, dst_slot);
                    slice_set_objects(dst, buf_off, data_sz, w.offsets_offset, i * sizeof(binder_size_t));
                    slice_free_offset(dom, dst, dst_slot, buf_off);
                    return false;
                }
                uint32_t h = get_or_create_ref(dom, dst, nidx, is_strong);
                if (h == 0 && nidx != dom.context_mgr_node) {
                    log_fmt("[binder-err] BinderRef table full dst=%d\n", dst_slot);
                    slice_set_objects(dst, buf_off, data_sz, w.offsets_offset, i * sizeof(binder_size_t));
                    slice_free_offset(dom, dst, dst_slot, buf_off);
                    return false;
                }
                ensure_node_refs_locked(dom, nidx, is_strong, cur_tid);
                fp->hdr.type = is_strong ? BINDER_TYPE_HANDLE : BINDER_TYPE_WEAK_HANDLE;
                fp->handle = h;
                fp->cookie = 0;
                break;
            }
            case BINDER_TYPE_HANDLE:
            case BINDER_TYPE_WEAK_HANDLE: {
                auto* fp = reinterpret_cast<flat_binder_object*>(hdr);
                bool is_strong = (hdr->type == BINDER_TYPE_HANDLE);
                int32_t nidx = lookup_ref_node(dom, dom.procs[src_slot], fp->handle);
                if (nidx >= 0 && dom.nodes[nidx].in_use) {
                    if (dom.nodes[nidx].owner_proc == dst_slot) {
                        fp->hdr.type = is_strong ? BINDER_TYPE_BINDER : BINDER_TYPE_WEAK_BINDER;
                        fp->binder = dom.nodes[nidx].ptr;
                        fp->cookie = dom.nodes[nidx].cookie;
                    } else {
                        uint32_t h = get_or_create_ref(dom, dst, nidx, is_strong);
                        if (h != 0 || nidx == dom.context_mgr_node) {
                            ensure_node_refs_locked(dom, nidx, is_strong, 0);
                            fp->handle = h;
                        } else {
                            fp->hdr.type = BINDER_TYPE_BINDER;
                            fp->binder = 0;
                            fp->cookie = 0;
                        }
                    }
                } else {
                    // Stale/dead node handle: translate to null binder instead of leaking src handle!
                    fp->hdr.type = BINDER_TYPE_BINDER;
                    fp->binder = 0;
                    fp->cookie = 0;
                }
                break;
            }
            case BINDER_TYPE_FD: {
                auto* fdobj = reinterpret_cast<binder_fd_object*>(hdr);
                if (w.fd_count < 8) {
                    // Release lock briefly? No — relay socket is separate process, fast non-blocking.
                    uint32_t tok = fd_relay_put(static_cast<int>(fdobj->fd));
                    w.fd_tokens[w.fd_count] = tok;
                    fdobj->fd = w.fd_count;  // index into fd_tokens, fixed up on receive
                    w.fd_count++;
                }
                break;
            }
            case BINDER_TYPE_PTR: {
                auto* bo = reinterpret_cast<binder_buffer_object*>(hdr);
                uint32_t blen = static_cast<uint32_t>(bo->length);
                uint32_t aligned_blen = (blen + 7u) & ~7u;
                if (extra_cursor + aligned_blen <= buf_off + total_sz && bo->buffer != 0) {
                    s_memcpy(dst_base + extra_cursor,
                             reinterpret_cast<const void*>(bo->buffer), blen);
                    uint64_t target_buf_addr = dst.mmap_base + extra_cursor;
                    bo->buffer = target_buf_addr;
                    // Fix up parent pointer if BINDER_BUFFER_FLAG_HAS_PARENT (0x01).
                    if ((bo->flags & 1u) && bo->parent < i) {
                        binder_size_t po = offsets[bo->parent];
                        auto* pbo = reinterpret_cast<binder_buffer_object*>(dst_base + buf_off + po);
                        if (pbo->hdr.type == BINDER_TYPE_PTR &&
                            pbo->buffer >= dst.mmap_base &&
                            pbo->buffer + bo->parent_offset + sizeof(uint64_t) <=
                                dst.mmap_base + BINDER_SLICE_SIZE) {
                            uint64_t p_local_off = pbo->buffer - dst.mmap_base + bo->parent_offset;
                            s_memcpy(dst_base + p_local_off, &target_buf_addr, sizeof(uint64_t));
                        }
                    }
                    extra_cursor += aligned_blen;
                }
                break;
            }
            default:
                break;
        }
    }

    if (!is_reply && target_node_idx >= 0 &&
        target_node_idx < static_cast<int32_t>(MAX_BINDER_NODES)) {
        dom.nodes[target_node_idx].active_txns++;
    }
    if (off_sz > 0 || (!is_reply && target_node_idx >= 0)) {
        slice_set_objects(dst, buf_off, data_sz, w.offsets_offset, off_sz,
                          is_reply ? -1 : target_node_idx);
    }

    dbg_fmt("[binder] send is_reply=%d src=%d dst=%d code=%u dsz=%u osz=%u\n",
            is_reply ? 1 : 0, src_slot, dst_slot, tr.code, data_sz, off_sz);
    if (!enqueue_work(dst, dst_slot, w)) {
        log_fmt("[binder-err] enqueue_work FULL dst=%d q=%u src=%d code=%u flags=0x%x\n",
                dst_slot, dst.q_count, src_slot, tr.code, tr.flags);
        slice_free_offset(dom, dst, dst_slot, buf_off);
        return false;
    }

    // Enqueue BR_TRANSACTION_COMPLETE to sender's own thread.
    BinderWork comp{};
    comp.kind = BW_TRANSACTION_COMPLETE;
    comp.target_tid = cur_tid;
    enqueue_work(dom.procs[src_slot], src_slot, comp);
    return true;
}

static long handle_write_read(int fd, BinderDomain& dom, uint8_t domain, int32_t slot,
                              binder_write_read& bwr) {
    // Drain pending DGRAM wakeup tokens from the binder fd so epoll doesn't busy-spin.
    {
        uint8_t drain[32];
        while (raw_sys6(SYS_recvfrom, fd, reinterpret_cast<long>(drain), sizeof(drain),
                        MSG_DONTWAIT, 0, 0) > 0) {}
    }
    int32_t cur_tid = static_cast<int32_t>(raw_sys0(SYS_gettid));

    dbg_fmt("[binder] wr slot=%d tid=%d wsize=%lu rsize=%lu\n",
            slot, cur_tid, static_cast<unsigned long>(bwr.write_size),
            static_cast<unsigned long>(bwr.read_size));

    // 1. Process write_buffer commands.
    if (bwr.write_size > bwr.write_consumed) {
        const uint8_t* ptr = reinterpret_cast<const uint8_t*>(bwr.write_buffer) + bwr.write_consumed;
        const uint8_t* end = reinterpret_cast<const uint8_t*>(bwr.write_buffer) + bwr.write_size;

        dom.lock.lock();
        while (ptr + sizeof(uint32_t) <= end) {
            uint32_t cmd = 0;
            s_memcpy(&cmd, ptr, sizeof(cmd));
            ptr += sizeof(uint32_t);

            switch (cmd) {
                case BC_TRANSACTION:
                case BC_REPLY: {
                    if (ptr + sizeof(binder_transaction_data) > end) break;
                    binder_transaction_data tr{};
                    s_memcpy(&tr, ptr, sizeof(tr));
                    ptr += sizeof(tr);
                    bool is_rep = (cmd == BC_REPLY);
                    bool ok = send_transaction(dom, domain, slot, tr, is_rep, 0);
                    if (ok) {
                        if (!is_rep && !(tr.flags & TF_ONE_WAY)) {
                            sync_wait_adjust(cur_tid, +1);
                        }
                    } else {
                        BinderWork err{};
                        err.kind = BW_DEAD_REPLY;
                        err.target_tid = cur_tid;
                        enqueue_work(dom.procs[slot], slot, err);
                    }
                    break;
                }
                case BC_TRANSACTION_SG:
                case BC_REPLY_SG: {
                    if (ptr + sizeof(binder_transaction_data_sg) > end) break;
                    binder_transaction_data_sg trsg{};
                    s_memcpy(&trsg, ptr, sizeof(trsg));
                    ptr += sizeof(trsg);
                    bool is_rep = (cmd == BC_REPLY_SG);
                    bool ok = send_transaction(dom, domain, slot, trsg.transaction_data,
                                               is_rep, trsg.buffers_size);
                    if (ok) {
                        if (!is_rep && !(trsg.transaction_data.flags & TF_ONE_WAY)) {
                            sync_wait_adjust(cur_tid, +1);
                        }
                    } else {
                        BinderWork err{};
                        err.kind = BW_DEAD_REPLY;
                        err.target_tid = cur_tid;
                        enqueue_work(dom.procs[slot], slot, err);
                    }
                    break;
                }
                case BC_FREE_BUFFER: {
                    if (ptr + sizeof(binder_uintptr_t) > end) break;
                    binder_uintptr_t buf = 0;
                    s_memcpy(&buf, ptr, sizeof(buf));
                    ptr += sizeof(buf);
                    slice_free(dom, dom.procs[slot], slot, buf);
                    break;
                }
                case BC_INCREFS:
                case BC_ACQUIRE:
                case BC_RELEASE:
                case BC_DECREFS: {
                    if (ptr + sizeof(uint32_t) > end) break;
                    uint32_t handle = 0;
                    s_memcpy(&handle, ptr, sizeof(uint32_t));
                    ptr += sizeof(uint32_t);
                    BinderRef* ref = find_ref_by_handle(dom.procs[slot], handle);
                    if (!ref) break;
                    int32_t nidx = ref->node_idx;
                    if (cmd == BC_INCREFS) {
                        ref->weak_refs++;
                    } else if (cmd == BC_ACQUIRE) {
                        ref->strong_refs++;
                        ensure_node_refs_locked(dom, nidx, true, 0);
                    } else if (cmd == BC_RELEASE) {
                        if (ref->strong_refs > 0) ref->strong_refs--;
                        if (ref->strong_refs == 0) {
                            maybe_release_node_locked(dom, nidx);
                        }
                    } else if (cmd == BC_DECREFS) {
                        if (ref->weak_refs > 0) ref->weak_refs--;
                        if (ref->strong_refs == 0 && ref->weak_refs == 0 &&
                            ref->pending_strong == 0 && ref->pending_weak == 0) {
                            ref->in_use = 0;
                            maybe_release_node_locked(dom, nidx);
                        }
                    }
                    break;
                }
                case BC_INCREFS_DONE:
                case BC_ACQUIRE_DONE: {
                    if (ptr + sizeof(binder_ptr_cookie) > end) break;
                    binder_ptr_cookie pc{};
                    s_memcpy(&pc, ptr, sizeof(pc));
                    ptr += sizeof(pc);
                    for (uint32_t ni = 0; ni < MAX_BINDER_NODES; ++ni) {
                        if (dom.nodes[ni].in_use && dom.nodes[ni].owner_proc == slot &&
                            dom.nodes[ni].ptr == pc.ptr) {
                            if (cmd == BC_INCREFS_DONE) dom.nodes[ni].pending_weak_ref = 0;
                            else dom.nodes[ni].pending_strong_ref = 0;
                            maybe_release_node_locked(dom, static_cast<int32_t>(ni));
                            break;
                        }
                    }
                    break;
                }
                case BC_ENTER_LOOPER:
                    mark_looper(cur_tid, true, false);
                    break;
                case BC_REGISTER_LOOPER:
                    mark_looper(cur_tid, true, true);
                    break;
                case BC_EXIT_LOOPER:
                    mark_looper(cur_tid, false, false);
                    break;
                case BC_REQUEST_DEATH_NOTIFICATION: {
                    if (ptr + sizeof(binder_handle_cookie) > end) break;
                    binder_handle_cookie hc{};
                    s_memcpy(&hc, ptr, sizeof(hc));
                    ptr += sizeof(hc);
                    int32_t nidx = lookup_ref_node(dom, dom.procs[slot], hc.handle);
                    bool owner_alive = false;
                    if (nidx >= 0 && nidx < static_cast<int32_t>(MAX_BINDER_NODES) &&
                        dom.nodes[nidx].in_use) {
                        int32_t op = dom.nodes[nidx].owner_proc;
                        if (op >= 0 && op < static_cast<int32_t>(MAX_BINDER_PROCS)) {
                            int32_t opid = dom.procs[op].host_pid.load(std::memory_order_relaxed);
                            if (opid > 0 && raw_sys2(SYS_kill, opid, 0) != -ESRCH) {
                                owner_alive = true;
                            }
                        }
                    }
                    if (owner_alive) {
                        bool added = false;
                        for (auto& d : dom.procs[slot].deaths) {
                            if (!d.in_use) {
                                d.in_use = 1;
                                d.target_proc = slot;
                                d.node_idx = nidx;
                                d.cookie = hc.cookie;
                                added = true;
                                break;
                            }
                        }
                        if (!added) {
                            log_fmt("[binder-err] deaths table full slot=%d\n", slot);
                        }
                    } else {
                        // Target is already dead (e.g. evicted before async linkToDeath ran):
                        // deliver BR_DEAD_BINDER to proc->todo (target_tid=0) so any binder
                        // looper thread picks it up (caller may be a non-looper thread like
                        // SurfaceFlinger's BackgroundExecutor!).
                        BinderWork dw{};
                        dw.kind = BW_DEAD_BINDER;
                        dw.target_tid = 0;
                        dw.target_ptr = hc.cookie;
                        enqueue_work(dom.procs[slot], slot, dw);
                    }
                    break;
                }
                case BC_CLEAR_DEATH_NOTIFICATION: {
                    if (ptr + sizeof(binder_handle_cookie) > end) break;
                    binder_handle_cookie hc{};
                    s_memcpy(&hc, ptr, sizeof(hc));
                    ptr += sizeof(hc);
                    for (auto& d : dom.procs[slot].deaths) {
                        if (d.in_use && d.cookie == hc.cookie) {
                            d.in_use = 0;
                            break;
                        }
                    }
                    BinderWork cw{};
                    cw.kind = BW_CLEAR_DEATH_NOTIFICATION_DONE;
                    cw.target_tid = 0;
                    cw.target_ptr = hc.cookie;
                    enqueue_work(dom.procs[slot], slot, cw);
                    break;
                }
                case BC_DEAD_BINDER_DONE: {
                    if (ptr + sizeof(binder_uintptr_t) > end) break;
                    ptr += sizeof(binder_uintptr_t);
                    break;
                }
                default:
                    log_fmt("[binder] unknown BC cmd 0x%x\n", cmd);
                    ptr = end;
                    break;
            }
        }
        dom.lock.unlock();
        bwr.write_consumed = static_cast<binder_size_t>(
            ptr - reinterpret_cast<const uint8_t*>(bwr.write_buffer));
    }

    // 2. Process read_buffer (blocking on futex if nothing ready yet).
    if (bwr.read_size > bwr.read_consumed) {
        uint8_t* out = reinterpret_cast<uint8_t*>(bwr.read_buffer) + bwr.read_consumed;
        uint8_t* out_end = reinterpret_cast<uint8_t*>(bwr.read_buffer) + bwr.read_size;

        // Always start with BR_NOOP if room.
        if (bwr.read_consumed == 0 && out + sizeof(uint32_t) <= out_end) {
            uint32_t noop = BR_NOOP;
            s_memcpy(out, &noop, sizeof(noop));
            out += sizeof(noop);
        }

        // If this process is a multi-threaded binder server and needs more looper threads,
        // emit BR_SPAWN_LOOPER right after BR_NOOP (like Linux kernel binder.c).
        if (is_looper_tid(cur_tid) && !is_sync_waiting(cur_tid) &&
            out + sizeof(uint32_t) <= out_end && maybe_request_spawn_looper()) {
            uint32_t spawn = BR_SPAWN_LOOPER;
            s_memcpy(out, &spawn, sizeof(spawn));
            out += sizeof(spawn);
        }

        while (true) {
            bool waiting_reply = is_sync_waiting(cur_tid);
            // Only idle looper threads pull general incoming transactions when multiple loopers exist;
            // avoids interleaving unrelated incoming transactions during synchronous waitForResponse().
            bool allow_general = (slot == dom.context_mgr_proc) ||
                                 (is_looper_tid(cur_tid) &&
                                  (!waiting_reply || get_looper_count() <= 1));
            dom.lock.lock();
            BinderWork w{};
            bool got = dequeue_work_for(dom, dom.procs[slot], cur_tid, allow_general, w);
            uint32_t seq = dom.procs[slot].queue_seq.load(std::memory_order_relaxed);
            dom.lock.unlock();

            if (!got) {
                if (out > reinterpret_cast<uint8_t*>(bwr.read_buffer) + bwr.read_consumed +
                              sizeof(uint32_t)) {
                    break;  // already wrote at least one real event
                }
                VfdEntry* ve = vfd_get(fd);
                if (ve && ve->nonblock) {
                    break;
                }
                long fr = raw_sys6(SYS_futex,
                                   reinterpret_cast<long>(&dom.procs[slot].queue_seq),
                                   FUTEX_WAIT, static_cast<long>(seq), 0, 0, 0);
                if (fr == -EINTR) {
                    bwr.read_consumed = static_cast<binder_size_t>(
                        out - reinterpret_cast<uint8_t*>(bwr.read_buffer));
                    return 0;
                }
                continue;
            }

            if (w.kind == BW_TRANSACTION || w.kind == BW_REPLY) {
                bool use_secctx = binder_work_uses_secctx(w.kind, BW_TRANSACTION, w.secctx_offset);
                size_t needed = sizeof(uint32_t) +
                                (use_secctx ? sizeof(binder_transaction_data_secctx)
                                            : sizeof(binder_transaction_data));
                if (out + needed > out_end) {
                    // Re-queue and return what we have.
                    dom.lock.lock();
                    if (w.kind == BW_TRANSACTION && (w.flags & TF_ONE_WAY) &&
                        w.target_node >= 0 && w.target_node < static_cast<int32_t>(MAX_BINDER_NODES)) {
                        dom.nodes[w.target_node].has_async_txn = 0;
                    }
                    enqueue_work(dom.procs[slot], slot, w);
                    dom.lock.unlock();
                    break;
                }

                // Fix up any BINDER_TYPE_FD objects by fetching real fds from fd_relay!
                if (w.fd_count > 0) {
                    uint8_t* base = slice_ptr(domain, slot);
                    uint32_t num_offs = w.offsets_size / sizeof(binder_size_t);
                    auto* offsets = reinterpret_cast<binder_size_t*>(base + w.offsets_offset);
                    for (uint32_t i = 0; i < num_offs; ++i) {
                        binder_size_t o = offsets[i];
                        if (o + sizeof(binder_fd_object) > w.data_size) continue;
                        auto* fdobj = reinterpret_cast<binder_fd_object*>(base + w.data_offset + o);
                        if (fdobj->hdr.type == BINDER_TYPE_FD && fdobj->fd < w.fd_count) {
                            int rfd = fd_relay_get(w.fd_tokens[fdobj->fd]);
                            fdobj->fd = (rfd >= 0) ? static_cast<uint32_t>(rfd) : 0xffffffffu;
                        }
                    }
                }

                binder_transaction_data tr{};
                tr.target.ptr = w.target_ptr;
                tr.cookie = w.cookie;
                tr.code = w.code;
                tr.flags = w.flags;
                tr.sender_pid = w.sender_pid;
                tr.sender_euid = w.sender_euid;
                tr.data_size = w.data_size;
                tr.offsets_size = w.offsets_size;
                uint64_t base = dom.procs[slot].mmap_base;
                tr.data.ptr.buffer = base + w.data_offset;
                tr.data.ptr.offsets = base + w.offsets_offset;

                if (w.kind == BW_TRANSACTION && !(w.flags & TF_ONE_WAY)) {
                    reply_push(cur_tid, w.sender_proc, w.sender_tid);
                } else if (w.kind == BW_REPLY) {
                    sync_wait_adjust(cur_tid, -1);
                }

                if (use_secctx) {
                    uint32_t br = BR_TRANSACTION_SEC_CTX;
                    binder_transaction_data_secctx trs{};
                    trs.transaction_data = tr;
                    trs.secctx = base + w.secctx_offset;
                    s_memcpy(out, &br, sizeof(br));
                    out += sizeof(br);
                    s_memcpy(out, &trs, sizeof(trs));
                    out += sizeof(trs);
                } else {
                    uint32_t br = (w.kind == BW_REPLY) ? BR_REPLY : BR_TRANSACTION;
                    s_memcpy(out, &br, sizeof(br));
                    out += sizeof(br);
                    s_memcpy(out, &tr, sizeof(tr));
                    out += sizeof(tr);
                }
                break;  // deliver one transaction/reply per BINDER_WRITE_READ for low latency
            } else if (w.kind == BW_INCREFS || w.kind == BW_ACQUIRE ||
                       w.kind == BW_RELEASE || w.kind == BW_DECREFS) {
                uint32_t br = (w.kind == BW_INCREFS)   ? BR_INCREFS
                              : (w.kind == BW_ACQUIRE) ? BR_ACQUIRE
                              : (w.kind == BW_RELEASE) ? BR_RELEASE
                                                       : BR_DECREFS;
                binder_ptr_cookie pc{w.target_ptr, w.cookie};
                if (out + sizeof(br) + sizeof(pc) > out_end) {
                    dom.lock.lock();
                    enqueue_work(dom.procs[slot], slot, w);
                    dom.lock.unlock();
                    break;
                }
                s_memcpy(out, &br, sizeof(br));
                out += sizeof(br);
                s_memcpy(out, &pc, sizeof(pc));
                out += sizeof(pc);
            } else if (w.kind == BW_TRANSACTION_COMPLETE) {
                uint32_t br = BR_TRANSACTION_COMPLETE;
                if (out + sizeof(br) <= out_end) {
                    s_memcpy(out, &br, sizeof(br));
                    out += sizeof(br);
                }
                // Always return immediately after BR_TRANSACTION_COMPLETE so waitForResponse(nullptr)
                // after BC_REPLY or TF_ONE_WAY never consumes a queued BR_REPLY from an outer call.
                break;
            } else if (w.kind == BW_DEAD_REPLY || w.kind == BW_FAILED_REPLY) {
                uint32_t br = (w.kind == BW_DEAD_REPLY) ? BR_DEAD_REPLY : BR_FAILED_REPLY;
                if (out + sizeof(br) <= out_end) {
                    s_memcpy(out, &br, sizeof(br));
                    out += sizeof(br);
                }
                break;
            } else if (w.kind == BW_DEAD_BINDER || w.kind == BW_CLEAR_DEATH_NOTIFICATION_DONE) {
                uint32_t br = (w.kind == BW_DEAD_BINDER)
                                  ? BR_DEAD_BINDER
                                  : BR_CLEAR_DEATH_NOTIFICATION_DONE;
                if (out + sizeof(br) + sizeof(uint64_t) <= out_end) {
                    s_memcpy(out, &br, sizeof(br));
                    out += sizeof(br);
                    s_memcpy(out, &w.target_ptr, sizeof(uint64_t));
                    out += sizeof(uint64_t);
                }
                break;
            }
        }

        bwr.read_consumed = static_cast<binder_size_t>(
            out - reinterpret_cast<uint8_t*>(bwr.read_buffer));
    }
    return 0;
}

long binder_ioctl(int fd, unsigned long req, unsigned long arg) {
    VfdEntry* v = vfd_get(fd);
    if (!v || v->kind != VFD_BINDER || !rt().arena) return -EBADF;
    BinderDomain& dom = rt().arena->binder[v->domain];
    int32_t slot = v->binder_proc;

    switch (req) {
        case BINDER_VERSION: {
            auto* ver = reinterpret_cast<binder_version*>(arg);
            if (!ver) return -EFAULT;
            ver->protocol_version = BINDER_CURRENT_PROTOCOL_VERSION;
            return 0;
        }
        case BINDER_SET_MAX_THREADS: {
            if (arg) {
                uint32_t mt = 0;
                s_memcpy(&mt, reinterpret_cast<const void*>(arg), sizeof(mt));
                tlock_acquire();
                thread_state_check_pid_locked();
                g_max_threads = mt;
                tlock_release();
            }
            return 0;
        }
        case BINDER_SET_IDLE_TIMEOUT:
        case BINDER_SET_IDLE_PRIORITY:
        case BINDER_THREAD_EXIT:
        case BINDER_ENABLE_ONEWAY_SPAM_DETECTION:
            return 0;
        case BINDER_SET_CONTEXT_MGR:
        case BINDER_SET_CONTEXT_MGR_EXT: {
            uint32_t flags = 0;
            if (req == BINDER_SET_CONTEXT_MGR_EXT && arg) {
                const auto* fbo = reinterpret_cast<const flat_binder_object*>(arg);
                flags = fbo->flags;
            }
            dom.lock.lock();
            int32_t nidx = get_or_create_node(dom, slot, 0, 0, flags);
            dom.context_mgr_proc = slot;
            dom.context_mgr_node = nidx;
            dom.lock.unlock();
            dbg_fmt("[binder] context_mgr registered domain=%u slot=%d node=%d flags=0x%x\n",
                    v->domain, slot, nidx, flags);
            return 0;
        }
        case BINDER_WRITE_READ: {
            auto* bwr = reinterpret_cast<binder_write_read*>(arg);
            if (!bwr) return -EFAULT;
            return handle_write_read(fd, dom, v->domain, slot, *bwr);
        }
        case BINDER_GET_NODE_INFO_FOR_REF: {
            auto* info = reinterpret_cast<binder_node_info_for_ref*>(arg);
            if (!info) return -EFAULT;
            dom.lock.lock();
            int32_t nidx = lookup_ref_node(dom, dom.procs[slot], info->handle);
            if (nidx >= 0) {
                uint32_t sc = 0, wc = 0;
                for (uint32_t pi = 0; pi < MAX_BINDER_PROCS; ++pi) {
                    if (dom.procs[pi].host_pid.load(std::memory_order_relaxed) == 0) continue;
                    for (uint32_t ri = 0; ri < MAX_BINDER_REFS; ++ri) {
                        const BinderRef& r = dom.procs[pi].refs[ri];
                        if (r.in_use && r.node_idx == nidx) {
                            sc += static_cast<uint32_t>(r.strong_refs) + r.pending_strong;
                            wc += static_cast<uint32_t>(r.weak_refs) + r.pending_weak;
                        }
                    }
                }
                info->strong_count = sc;
                info->weak_count = wc;
            }
            dom.lock.unlock();
            return (nidx >= 0) ? 0 : -EINVAL;
        }
        case BINDER_GET_EXTENDED_ERROR: {
            auto* ee = reinterpret_cast<binder_extended_error*>(arg);
            if (!ee) return -EFAULT;
            s_memset(ee, 0, sizeof(*ee));
            return 0;
        }
        default:
            dbg_fmt("[binder] unhandled ioctl 0x%lx on fd=%d\n", req, fd);
            return -ENOTTY;
    }
}

}  // namespace smtrt
