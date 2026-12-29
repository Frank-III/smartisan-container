#pragma once

#include <atomic>
#include <cstdint>
#include <sys/types.h>

namespace smtrt {

constexpr uint32_t ARENA_MAGIC = 0x534D5452;  // "SMTR"

// Independently switchable runtime controls (recorded in SharedArena::runtime_flags
// and logged via trace_sync() before every step begins).
constexpr uint32_t SMT_FLAG_NOOP_PR_SET_VMA    = 1u << 0;  // virtualize PR_SET_VMA -> 0
constexpr uint32_t SMT_FLAG_NOOP_TAGGED_ADDR   = 1u << 1;  // virtualize PR_SET_TAGGED_ADDR_CTRL -> 0
constexpr uint32_t SMT_FLAG_FASTPATH_ANON_MMAP = 1u << 2;  // BPF allow anon SYS_mmap (fd == -1)
constexpr uint32_t SMT_FLAG_THREAD_HELPERS     = 1u << 3;  // pthread helpers vs forked helpers
constexpr uint32_t SMT_FLAG_MFD_NOEXEC_SEAL    = 1u << 4;  // pass MFD_NOEXEC_SEAL to memfd_create
constexpr uint32_t SMT_FLAG_GUARD_MADVISE      = 1u << 5;  // skip advisory MADV_DONTNEED on file-backed VMAs
constexpr uint32_t SMT_FLAG_ANON_EXEC_LOADER   = 1u << 6;  // map guest PROT_EXEC segments via anonymous RW+RX (W^X / SELinux compatibility)
constexpr uint32_t SMT_FLAGS_DEFAULT_ALL_ON    =
    SMT_FLAG_NOOP_PR_SET_VMA | SMT_FLAG_NOOP_TAGGED_ADDR |
    SMT_FLAG_FASTPATH_ANON_MMAP | SMT_FLAG_THREAD_HELPERS | SMT_FLAG_MFD_NOEXEC_SEAL |
    SMT_FLAG_GUARD_MADVISE | SMT_FLAG_ANON_EXEC_LOADER;
constexpr uint32_t MAX_PROCS = 256;
constexpr uint32_t MAX_BINDER_DOMAINS = 3;    // 0: binder, 1: hwbinder, 2: vndbinder
constexpr uint32_t MAX_BINDER_PROCS = 96;
constexpr uint32_t MAX_BINDER_NODES = 16384;
constexpr uint32_t MAX_BINDER_REFS = 4096;    // per binder proc
constexpr uint32_t MAX_BINDER_QUEUE = 256;    // pending work items per binder proc
constexpr uint32_t MAX_BINDER_DEATHS = 2048;
constexpr size_t BINDER_SLICE_SIZE = 512 * 1024;   // 512 KiB per binder proc (144 MiB sparse pool)
constexpr size_t BINDER_POOL_SIZE = static_cast<size_t>(MAX_BINDER_DOMAINS) *
                                    MAX_BINDER_PROCS * BINDER_SLICE_SIZE;

// Futex-backed cross-process spin/sleep mutex with dead-owner recovery (async-signal-safe).
struct ShmMutex {
    std::atomic<uint32_t> state;  // 0 = unlocked, 1 = locked uncontended, 2 = locked contended
    std::atomic<int32_t> owner_pid;
    std::atomic<int32_t> owner_tid;
    void lock();
    void unlock();
};

struct ProcEntry {
    std::atomic<int32_t> host_pid;  // 0 = free
    int32_t vpid;
    uint32_t uid;
    uint32_t euid;
    uint32_t suid;
    uint32_t gid;
    uint32_t egid;
    uint32_t sgid;
    uint32_t ngroups;
    uint32_t groups[16];
    char selinux_ctx[128];
    char comm[32];
    uint64_t birth_seq;
    uint64_t birth_bt_ms;
    uint64_t cached_since_ms;       // CLOCK_BOOTTIME ms when oom_adj first became >= 900
    uint64_t last_fg_ms;            // CLOCK_BOOTTIME ms when oom_adj was last <= 250
    int32_t oom_adj;                // Guest ActivityManager oom_score_adj (default 0 = protected)
    uint8_t oom_adj_set;            // 1 once LMK_PROCPRIO has classified this pid
    uint8_t is_core;
    uint8_t reserved_pad[2];
};

// Binder node (represents a BBinder object owned by a BinderProc).
struct BinderNode {
    uint32_t in_use;
    int32_t owner_proc;     // index into BinderDomain::procs
    uint64_t ptr;           // binder_uintptr_t (weak ref / BBinder*)
    uint64_t cookie;        // binder_uintptr_t
    uint8_t has_weak_ref;
    uint8_t has_strong_ref;
    uint8_t pending_weak_ref;
    uint8_t pending_strong_ref;
    uint32_t flags;
    uint32_t has_async_txn; // 1 while a TF_ONE_WAY txn on this node is in-flight
    uint32_t active_txns;   // count of queued/in-flight BR_TRANSACTIONs targeting this node
};

// Reference handle inside a BinderProc pointing to a BinderNode.
struct BinderRef {
    uint32_t in_use;
    uint32_t handle;          // 0 = context manager, 1+ = normal handles
    int32_t node_idx;         // index into BinderDomain::nodes
    int32_t strong_refs;
    int32_t weak_refs;
    uint32_t pending_strong;  // temp strong refs held by in-flight parcels until BC_FREE_BUFFER
    uint32_t pending_weak;    // temp weak refs held by in-flight parcels until BC_FREE_BUFFER
};

enum BinderWorkKind : uint32_t {
    BW_NONE = 0,
    BW_TRANSACTION = 1,
    BW_REPLY = 2,
    BW_TRANSACTION_COMPLETE = 3,
    BW_DEAD_BINDER = 4,
    BW_CLEAR_DEATH_NOTIFICATION_DONE = 5,
    BW_DEAD_REPLY = 6,
    BW_FAILED_REPLY = 7,
    BW_INCREFS = 8,
    BW_ACQUIRE = 9,
    BW_RELEASE = 10,
    BW_DECREFS = 11,
};

struct BinderWork {
    uint32_t kind;
    int32_t target_tid;     // 0 = any looper thread, >0 = specific reply waiter tid
    int32_t target_node;    // BinderDomain::nodes index for TF_ONE_WAY serialization (-1 if none)
    int32_t sender_proc;
    int32_t sender_tid;
    int32_t sender_pid;
    uint32_t sender_euid;
    uint64_t target_ptr;    // node ptr (for BR_TRANSACTION) or death cookie
    uint64_t cookie;
    uint32_t code;
    uint32_t flags;
    uint32_t data_offset;   // offset inside target proc's slice
    uint32_t data_size;
    uint32_t offsets_offset;
    uint32_t offsets_size;
    uint32_t secctx_offset; // non-zero if target node has FLAT_BINDER_FLAG_TXN_SECURITY_CTX
    uint32_t fd_count;
    uint32_t fd_tokens[8];  // relay tokens for BINDER_TYPE_FD objects
};

// Simple bump/free-list allocator over a proc's 1 MiB slice in the shared binder pool.
constexpr uint32_t MAX_SLICE_BLOCKS = 256;
struct SliceBlock {
    uint32_t offset;
    uint32_t size;
    uint32_t in_use;
    uint32_t async_node_plus1;  // 0 = none, else (node_idx + 1) whose has_async_txn to clear on free
    uint32_t data_size;
    uint32_t offsets_offset;
    uint32_t offsets_size;
    uint32_t target_node_plus1; // 0 = none, else (node_idx + 1) whose active_txns to dec on free
};

struct BinderDeath {
    uint32_t in_use;
    int32_t target_proc;
    int32_t node_idx;
    uint64_t cookie;
};

struct BinderProc {
    std::atomic<int32_t> host_pid;  // 0 = free
    int32_t domain;
    uint64_t mmap_base;             // virtual address in THIS process where its slice is mapped
    uint64_t mmap_size;
    std::atomic<uint32_t> queue_seq;  // futex word incremented on enqueue
    uint32_t q_head;
    uint32_t q_tail;
    uint32_t q_count;
    BinderWork queue[MAX_BINDER_QUEUE];
    BinderRef refs[MAX_BINDER_REFS];
    uint32_t next_handle;
    SliceBlock blocks[MAX_SLICE_BLOCKS];
    uint32_t next_offset;
    BinderDeath deaths[MAX_BINDER_DEATHS];
};

struct BinderDomain {
    ShmMutex lock;
    int32_t context_mgr_proc;  // -1 if unset
    int32_t context_mgr_node;  // -1 if unset
    BinderProc procs[MAX_BINDER_PROCS];
    BinderNode nodes[MAX_BINDER_NODES];
};

struct SharedArena {
    uint32_t magic;
    uint32_t version;
    uint32_t container_id;
    uint32_t screen_width;
    uint32_t screen_height;
    uint32_t screen_dpi;
    uint32_t max_guest_procs;  // Hard steady-state process cap enforced on SYS_clone (default 28)
    uint32_t boot_proc_cap;    // Hard boot-window cap from launch until 60s after Home (default 24)
    uint32_t max_rss_mb;       // Hard total RSS cap enforced by smt-init watchdog
    int32_t init_pgid;         // Process group ID of smt-init for clean teardown
    uint32_t runtime_flags;    // Active SMT_FLAG_* bitmask for independent A/B isolation
    std::atomic<uint64_t> next_birth_seq;
    std::atomic<uint64_t> home_ready_bt_ms;  // CLOCK_BOOTTIME ms when Home/boot_completed ready (0 = booting)
    std::atomic<uint32_t> true_peak_boot;    // Exact peak live procs from launch until home_ready + 60s
    std::atomic<uint32_t> true_peak_all;     // Exact peak live procs across entire session
    std::atomic<uint32_t> guard_evictions;   // Pre-fork guard evictions performed
    int32_t fork_res_pids[16];               // In-flight fork reservations (auto-pruned if parent dies)
    char peak_boot_snapshot[768];            // Live pid:comm list at true_peak_boot
    char peak_all_snapshot[768];             // Live pid:comm list at true_peak_all
    char rootfs[512];
    char lower_rootfs[512];    // Optional read-only lower rootfs (overlay for dev/testing)
    char self_exe[512];
    char fd_relay_sock[128];   // abstract socket name (without leading NUL)
    char display_sock[128];    // abstract socket name for host display/input bridge

    ShmMutex proc_lock;
    std::atomic<int32_t> next_vpid;
    std::atomic<uint32_t> next_fd_token;
    ProcEntry procs[MAX_PROCS];

    struct EvictBackoff {
        char comm[32];
        uint64_t last_evict_ms;
        uint64_t backoff_until_ms;
        uint32_t evict_count;
        uint32_t pad;
    };
    static constexpr uint32_t MAX_EVICT_BACKOFF = 64;
    EvictBackoff evict_backoff[MAX_EVICT_BACKOFF];
    uint64_t last_no_evict_log_ms;

    ShmMutex chown_lock;
    struct ChownEntry {
        uint64_t hash;
        uint32_t uid;
        uint32_t gid;
    };
    static constexpr uint32_t MAX_CHOWN_ENTRIES = 8192;
    static constexpr uint32_t VCHOWN_FILE_MAGIC = 0x5643484Eu;  // "VCHN"
    ChownEntry chown_entries[MAX_CHOWN_ENTRIES];

    BinderDomain binder[MAX_BINDER_DOMAINS];
};

// Global runtime state for the current process.
struct RuntimeState {
    SharedArena* arena = nullptr;
    uint8_t* binder_pool = nullptr;
    int arena_fd = -1;
    int bpool_fd = -1;
    int proc_slot = -1;
    int host_pid = 0;
    bool initialized = false;
};

RuntimeState& rt();
uint32_t runtime_flags();
void format_runtime_flags(uint32_t flags, char* buf, size_t cap);

// Create a brand new shared arena (for container init) or attach to an existing one (after execve).
bool arena_create(const char* rootfs, const char* lower_rootfs, const char* self_exe,
                  uint32_t width, uint32_t height, uint32_t dpi,
                  uint32_t flags = SMT_FLAGS_DEFAULT_ALL_ON);
bool arena_attach(int arena_fd, int bpool_fd);
uint64_t boottime_ms();
bool proc_name_is_core(const char* name);
ProcEntry* proc_current();
ProcEntry* proc_register_current(uint32_t uid = 0, uint32_t gid = 0,
                                 const char* comm = nullptr, bool force_core = false);
ProcEntry* proc_register_child(int32_t child_pid, uint32_t uid, uint32_t gid,
                               const char* comm, bool force_core = false);
void proc_set_current_comm(const char* name);
void proc_update_oom_adj(int32_t pid, int32_t oom_adj);
void proc_unregister_pid(int32_t pid);
void proc_unregister_current();
void proc_mark_home_ready();
uint32_t proc_active_cap();
bool proc_enforce_cap_before_fork(int32_t caller_pid,
                                  void (*on_evict_pid)(int32_t) = nullptr,
                                  uint32_t* out_live_after = nullptr,
                                  bool reserve_slot = false);
ProcEntry* proc_finish_fork(int32_t caller_pid, int32_t child_pid,
                            uint32_t uid, uint32_t gid,
                            const char* comm, bool force_core = false);
bool proc_evict_oldest_non_core(int32_t caller_pid, uint64_t min_age_ms,
                                void (*on_evict_pid)(int32_t) = nullptr);
uint32_t proc_count_live();
void proc_log_peak_summary(const char* tag);
bool proc_is_container_pid(pid_t pid);

}  // namespace smtrt
