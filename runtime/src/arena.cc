#include "arena.h"
#include "common.h"

#include <cerrno>
#include <cstdio>
#include <ctime>
#include <fcntl.h>
#include <linux/futex.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace smtrt {

static RuntimeState g_rt;
static int g_log_fd = 2;
static bool g_verbose = false;
static char g_trace_path[512] = {};

RuntimeState& rt() { return g_rt; }

uint32_t runtime_flags() {
    return g_rt.arena ? g_rt.arena->runtime_flags : SMT_FLAGS_DEFAULT_ALL_ON;
}

void format_runtime_flags(uint32_t flags, char* buf, size_t cap) {
    if (!buf || cap == 0) return;
    snprintf(buf, cap,
             "vma_noop=%u tagged_noop=%u anon_mmap_fp=%u thread_helpers=%u mfd_noexec=%u madvise_guard=%u anon_exec=%u (0x%x)",
             (flags & SMT_FLAG_NOOP_PR_SET_VMA) ? 1u : 0u,
             (flags & SMT_FLAG_NOOP_TAGGED_ADDR) ? 1u : 0u,
             (flags & SMT_FLAG_FASTPATH_ANON_MMAP) ? 1u : 0u,
             (flags & SMT_FLAG_THREAD_HELPERS) ? 1u : 0u,
             (flags & SMT_FLAG_MFD_NOEXEC_SEAL) ? 1u : 0u,
             (flags & SMT_FLAG_GUARD_MADVISE) ? 1u : 0u,
             (flags & SMT_FLAG_ANON_EXEC_LOADER) ? 1u : 0u,
             flags);
}

void log_set_fd(int fd) { g_log_fd = fd; }
void log_set_verbose(bool verbose) { g_verbose = verbose; }
bool log_is_verbose() { return g_verbose; }

void trace_init(const char* path) {
    if (path && path[0]) {
        s_strlcpy(g_trace_path, path, sizeof(g_trace_path));
    }
}

static void push_dec(char* dst, size_t cap, size_t& pos, uint64_t v) {
    char rev[24];
    int rn = 0;
    if (v == 0) {
        rev[rn++] = '0';
    } else {
        while (v > 0 && rn < 22) { rev[rn++] = static_cast<char>('0' + (v % 10)); v /= 10; }
    }
    for (int i = rn - 1; i >= 0 && pos + 2 < cap; --i) dst[pos++] = rev[i];
}

void trace_sync(const char* msg) {
    if (!g_trace_path[0] || !msg) return;
    long fd = raw_sys4(SYS_openat, AT_FDCWD, reinterpret_cast<long>(g_trace_path),
                       O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC | O_SYNC, 0644);
    if (fd < 0) return;
    char line[512];
    size_t pos = 0;
    auto push_s = [&](const char* s) {
        while (s && *s && pos + 2 < sizeof(line)) line[pos++] = *s++;
    };
    struct timespec ts{};
    raw_sys2(SYS_clock_gettime, CLOCK_BOOTTIME, reinterpret_cast<long>(&ts));
    push_s("[bt=");
    push_dec(line, sizeof(line), pos, static_cast<uint64_t>(ts.tv_sec));
    push_s(".");
    uint64_t ms = static_cast<uint64_t>(ts.tv_nsec / 1000000L);
    if (ms < 100 && pos + 2 < sizeof(line)) line[pos++] = '0';
    if (ms < 10 && pos + 2 < sizeof(line)) line[pos++] = '0';
    push_dec(line, sizeof(line), pos, ms);
    push_s(" pid=");
    long pid = raw_sys0(SYS_getpid);
    push_dec(line, sizeof(line), pos, pid > 0 ? static_cast<uint64_t>(pid) : 0);
    push_s("] ");
    push_s(msg);
    line[pos++] = '\n';
    raw_sys3(SYS_write, fd, reinterpret_cast<long>(line), static_cast<long>(pos));
    raw_sys1(SYS_fsync, fd);
    raw_sys1(SYS_close, fd);
}

size_t s_strlen(const char* s) {
    if (!s) return 0;
    size_t n = 0;
    while (s[n]) ++n;
    return n;
}

int s_strcmp(const char* a, const char* b) {
    while (*a && *a == *b) { ++a; ++b; }
    return static_cast<unsigned char>(*a) - static_cast<unsigned char>(*b);
}

int s_strncmp(const char* a, const char* b, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        if (a[i] != b[i] || a[i] == '\0') {
            return static_cast<unsigned char>(a[i]) - static_cast<unsigned char>(b[i]);
        }
    }
    return 0;
}

void s_memcpy(void* dst, const void* src, size_t n) {
    auto* d = static_cast<uint8_t*>(dst);
    const auto* s = static_cast<const uint8_t*>(src);
    for (size_t i = 0; i < n; ++i) d[i] = s[i];
}

void s_memset(void* dst, int v, size_t n) {
    auto* d = static_cast<uint8_t*>(dst);
    for (size_t i = 0; i < n; ++i) d[i] = static_cast<uint8_t>(v);
}

size_t s_strlcpy(char* dst, const char* src, size_t dst_size) {
    if (dst_size == 0) return s_strlen(src);
    size_t i = 0;
    while (i + 1 < dst_size && src && src[i]) {
        dst[i] = src[i];
        ++i;
    }
    dst[i] = '\0';
    return s_strlen(src);
}

size_t s_strlcat(char* dst, const char* src, size_t dst_size) {
    size_t dlen = s_strlen(dst);
    if (dlen >= dst_size) return dlen + s_strlen(src);
    return dlen + s_strlcpy(dst + dlen, src, dst_size - dlen);
}

void log_write(const char* msg, size_t len) {
    if (g_log_fd >= 0 && len > 0) {
        raw_sys3(SYS_write, g_log_fd, reinterpret_cast<long>(msg), static_cast<long>(len));
    }
}

static size_t format_uint(char* buf, uint64_t val, int base, bool upper) {
    char tmp[32];
    const char* digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    int n = 0;
    if (val == 0) {
        tmp[n++] = '0';
    } else {
        while (val) {
            tmp[n++] = digits[val % base];
            val /= base;
        }
    }
    for (int i = 0; i < n; ++i) buf[i] = tmp[n - 1 - i];
    return static_cast<size_t>(n);
}

static void log_vfmt(const char* fmt, va_list ap) {
    char out[1024];
    size_t pos = 0;
    auto push = [&](char c) {
        if (pos + 1 < sizeof(out)) out[pos++] = c;
    };
    auto push_str = [&](const char* s) {
        if (!s) s = "(null)";
        while (*s && pos + 1 < sizeof(out)) out[pos++] = *s++;
    };
    for (const char* p = fmt; *p; ++p) {
        if (*p != '%') {
            push(*p);
            continue;
        }
        ++p;
        bool is_long = false;
        if (*p == 'l') {
            is_long = true;
            ++p;
            if (*p == 'l') ++p;
        } else if (*p == 'z') {
            is_long = true;
            ++p;
        }
        char num[32];
        switch (*p) {
            case 'c':
                push(static_cast<char>(va_arg(ap, int)));
                break;
            case 's':
                push_str(va_arg(ap, const char*));
                break;
            case 'd':
            case 'i': {
                int64_t v = is_long ? va_arg(ap, long) : va_arg(ap, int);
                if (v < 0) {
                    push('-');
                    v = -v;
                }
                size_t n = format_uint(num, static_cast<uint64_t>(v), 10, false);
                for (size_t i = 0; i < n; ++i) push(num[i]);
                break;
            }
            case 'u': {
                uint64_t v = is_long ? va_arg(ap, unsigned long) : va_arg(ap, unsigned int);
                size_t n = format_uint(num, v, 10, false);
                for (size_t i = 0; i < n; ++i) push(num[i]);
                break;
            }
            case 'x':
            case 'X': {
                uint64_t v = is_long ? va_arg(ap, unsigned long) : va_arg(ap, unsigned int);
                size_t n = format_uint(num, v, 16, *p == 'X');
                for (size_t i = 0; i < n; ++i) push(num[i]);
                break;
            }
            case 'p': {
                uint64_t v = reinterpret_cast<uint64_t>(va_arg(ap, void*));
                push('0');
                push('x');
                size_t n = format_uint(num, v, 16, false);
                for (size_t i = 0; i < n; ++i) push(num[i]);
                break;
            }
            case '%':
                push('%');
                break;
            default:
                push('%');
                if (*p) push(*p);
                break;
        }
    }
    log_write(out, pos);
}

void log_fmt(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    log_vfmt(fmt, ap);
    va_end(ap);
}

void dbg_fmt(const char* fmt, ...) {
    if (!g_verbose) return;
    va_list ap;
    va_start(ap, fmt);
    log_vfmt(fmt, ap);
    va_end(ap);
}

void ShmMutex::lock() {
    int32_t my_pid = static_cast<int32_t>(raw_sys0(SYS_getpid));
    int32_t my_tid = static_cast<int32_t>(raw_sys0(SYS_gettid));
    uint32_t expected = 0;
    if (state.compare_exchange_strong(expected, 1, std::memory_order_acquire)) {
        owner_pid.store(my_pid, std::memory_order_relaxed);
        owner_tid.store(my_tid, std::memory_order_relaxed);
        return;
    }
    int wait_rounds = 0;
    while (true) {
        if (expected == 2 || state.compare_exchange_strong(expected, 2, std::memory_order_acquire)) {
            struct timespec ts{0, 500000000L};  // 500 ms
            long fr = raw_sys6(SYS_futex, reinterpret_cast<long>(&state), FUTEX_WAIT, 2,
                               reinterpret_cast<long>(&ts), 0, 0);
            if (fr == -ETIMEDOUT) {
                ++wait_rounds;
                int32_t op = owner_pid.load(std::memory_order_relaxed);
                int32_t ot = owner_tid.load(std::memory_order_relaxed);
                if (op > 0 && raw_sys2(SYS_kill, op, 0) == -ESRCH) {
                    // Owner process died while holding lock — recover cleanly!
                    log_fmt("[shm-mutex] RECOVERED dead owner pid=%d tid=%d (waiter pid=%d tid=%d)\n",
                            op, ot, my_pid, my_tid);
                    owner_pid.store(0, std::memory_order_relaxed);
                    owner_tid.store(0, std::memory_order_relaxed);
                    state.store(0, std::memory_order_release);
                    raw_sys6(SYS_futex, reinterpret_cast<long>(&state), FUTEX_WAKE, 1, 0, 0, 0);
                } else if (wait_rounds == 4) {
                    log_fmt("[shm-mutex] CONTENDED >2s held by pid=%d tid=%d (waiter pid=%d tid=%d)\n",
                            op, ot, my_pid, my_tid);
                }
            }
        }
        expected = 0;
        if (state.compare_exchange_strong(expected, 2, std::memory_order_acquire)) {
            owner_pid.store(my_pid, std::memory_order_relaxed);
            owner_tid.store(my_tid, std::memory_order_relaxed);
            return;
        }
    }
}

void ShmMutex::unlock() {
    owner_pid.store(0, std::memory_order_relaxed);
    owner_tid.store(0, std::memory_order_relaxed);
    if (state.exchange(0, std::memory_order_release) == 2) {
        raw_sys6(SYS_futex, reinterpret_cast<long>(&state), FUTEX_WAKE, 1, 0, 0, 0);
    }
}

static int create_memfd(const char* name, size_t size, uint32_t flags) {
    constexpr unsigned int kMfdNoexecSeal = 0x0008u;
    unsigned int mfd_flags = (flags & SMT_FLAG_MFD_NOEXEC_SEAL) ? kMfdNoexecSeal : 0u;
    long fd = raw_sys2(SYS_memfd_create, reinterpret_cast<long>(name), mfd_flags);
    if (fd == -EINVAL && mfd_flags != 0u) {
        fd = raw_sys2(SYS_memfd_create, reinterpret_cast<long>(name), 0);
    }
    if (fd < 0) return static_cast<int>(fd);
    long r = raw_sys2(SYS_ftruncate, fd, static_cast<long>(size));
    if (r < 0) {
        raw_sys1(SYS_close, fd);
        return static_cast<int>(r);
    }
    return static_cast<int>(fd);
}

static int move_fd_to(int oldfd, int target_fd) {
    if (oldfd == target_fd) return target_fd;
    long r = raw_sys3(SYS_dup3, oldfd, target_fd, 0);
    if (r < 0) return oldfd;
    raw_sys1(SYS_close, oldfd);
    return target_fd;
}

bool arena_create(const char* rootfs, const char* lower_rootfs, const char* self_exe,
                  uint32_t width, uint32_t height, uint32_t dpi, uint32_t flags) {
    int afd = create_memfd("smtrt_arena", sizeof(SharedArena), flags);
    if (afd < 0) {
        log_fmt("[smtrt] failed to create arena memfd: %d\n", afd);
        return false;
    }
    int bfd = create_memfd("smtrt_bpool", BINDER_POOL_SIZE, flags);
    if (bfd < 0) {
        log_fmt("[smtrt] failed to create binder pool memfd: %d\n", bfd);
        raw_sys1(SYS_close, afd);
        return false;
    }

    afd = move_fd_to(afd, FD_ARENA);
    bfd = move_fd_to(bfd, FD_BPOOL);

    if (!arena_attach(afd, bfd)) return false;

    SharedArena* a = g_rt.arena;
    // memfd_create + ftruncate pages are already kernel zero-filled lazily; do not dirty all pages.
    a->magic = ARENA_MAGIC;
    a->version = 2;
    a->container_id = static_cast<uint32_t>(raw_sys0(SYS_getpid));
    a->screen_width = width;
    a->screen_height = height;
    a->screen_dpi = dpi;
    a->max_guest_procs = 28;
    a->boot_proc_cap = 24;
    a->max_rss_mb = 2048;
    a->init_pgid = static_cast<int32_t>(raw_sys0(SYS_getpid));
    a->runtime_flags = flags;
    a->next_birth_seq.store(1, std::memory_order_relaxed);
    a->home_ready_bt_ms.store(0, std::memory_order_relaxed);
    a->true_peak_boot.store(0, std::memory_order_relaxed);
    a->true_peak_all.store(0, std::memory_order_relaxed);
    a->guard_evictions.store(0, std::memory_order_relaxed);
    a->peak_boot_snapshot[0] = '\0';
    a->peak_all_snapshot[0] = '\0';
    s_strlcpy(a->rootfs, rootfs, sizeof(a->rootfs));
    if (lower_rootfs && lower_rootfs[0]) {
        s_strlcpy(a->lower_rootfs, lower_rootfs, sizeof(a->lower_rootfs));
    }
    s_strlcpy(a->self_exe, self_exe, sizeof(a->self_exe));
    a->next_vpid.store(1, std::memory_order_relaxed);
    a->next_fd_token.store(1, std::memory_order_relaxed);

    // Format abstract socket names.
    snprintf(a->fd_relay_sock, sizeof(a->fd_relay_sock), "smtrt_%u_fdrelay", a->container_id);
    snprintf(a->display_sock, sizeof(a->display_sock), "smtrt_%u_display", a->container_id);

    for (uint32_t d = 0; d < MAX_BINDER_DOMAINS; ++d) {
        a->binder[d].context_mgr_proc = -1;
        a->binder[d].context_mgr_node = -1;
    }

    // Load persisted virtual chown table (<rootfs>/data/system/smt_vchown.bin) so app data
    // directory UIDs/GIDs survive container Stop -> Start (prevents installd/PackageManager
    // reconcileAppsData from wiping /data/data/<pkg> on subsequent boots!).
    char vdir[640], vpath[640];
    snprintf(vdir, sizeof(vdir), "%s/data", rootfs);
    mkdir(vdir, 0775);
    snprintf(vdir, sizeof(vdir), "%s/data/system", rootfs);
    mkdir(vdir, 0775);
    snprintf(vpath, sizeof(vpath), "%s/data/system/smt_vchown.bin", rootfs);
    struct VChownHeader {
        uint32_t magic;
        uint32_t count;
        uint32_t reserved[2];
    };
    int vfd = open(vpath, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (vfd >= 0) {
        VChownHeader hdr{};
        ssize_t hr = pread(vfd, &hdr, sizeof(hdr), 0);
        if (hr == static_cast<ssize_t>(sizeof(hdr)) &&
            hdr.magic == SharedArena::VCHOWN_FILE_MAGIC &&
            hdr.count == SharedArena::MAX_CHOWN_ENTRIES) {
            ssize_t body_sz = static_cast<ssize_t>(sizeof(a->chown_entries));
            ssize_t br = pread(vfd, a->chown_entries, static_cast<size_t>(body_sz),
                               static_cast<off_t>(sizeof(hdr)));
            if (br == body_sz) {
                uint32_t loaded = 0;
                for (uint32_t i = 0; i < SharedArena::MAX_CHOWN_ENTRIES; ++i) {
                    if (a->chown_entries[i].hash != 0) ++loaded;
                }
                log_fmt("[smtrt] loaded %u persisted virtual chown entries from %s\n", loaded, vpath);
            } else {
                s_memset(a->chown_entries, 0, sizeof(a->chown_entries));
            }
        } else {
            hdr.magic = SharedArena::VCHOWN_FILE_MAGIC;
            hdr.count = SharedArena::MAX_CHOWN_ENTRIES;
            hdr.reserved[0] = 0;
            hdr.reserved[1] = 0;
            (void)ftruncate(vfd, 0);
            (void)pwrite(vfd, &hdr, sizeof(hdr), 0);
            (void)ftruncate(vfd, static_cast<off_t>(sizeof(hdr) + sizeof(a->chown_entries)));
        }
        close(vfd);
    }
    return true;
}

bool arena_attach(int arena_fd, int bpool_fd) {
    long addr = raw_sys6(SYS_mmap, 0, sizeof(SharedArena), PROT_READ | PROT_WRITE,
                         MAP_SHARED, arena_fd, 0);
    if (addr < 0 && addr > -4096) {
        log_fmt("[smtrt] failed to mmap arena fd %d: %ld\n", arena_fd, addr);
        return false;
    }
    long baddr = raw_sys6(SYS_mmap, 0, BINDER_POOL_SIZE, PROT_READ | PROT_WRITE,
                          MAP_SHARED, bpool_fd, 0);
    if (baddr < 0 && baddr > -4096) {
        log_fmt("[smtrt] failed to mmap bpool fd %d: %ld\n", bpool_fd, baddr);
        return false;
    }
    g_rt.arena_fd = arena_fd;
    g_rt.bpool_fd = bpool_fd;
    g_rt.arena = reinterpret_cast<SharedArena*>(addr);
    g_rt.binder_pool = reinterpret_cast<uint8_t*>(baddr);
    g_rt.host_pid = static_cast<int>(raw_sys0(SYS_getpid));
    g_rt.initialized = true;
    return true;
}

uint64_t boottime_ms() {
    struct timespec ts{};
    raw_sys2(SYS_clock_gettime, CLOCK_BOOTTIME, reinterpret_cast<long>(&ts));
    return static_cast<uint64_t>(ts.tv_sec) * 1000ULL +
           static_cast<uint64_t>(ts.tv_nsec / 1000000L);
}

static bool s_contains(const char* hay, const char* needle) {
    if (!hay || !needle || !needle[0]) return false;
    size_t nlen = s_strlen(needle);
    for (size_t i = 0; hay[i]; ++i) {
        if (s_strncmp(hay + i, needle, nlen) == 0) return true;
    }
    return false;
}

static const char* s_basename(const char* path) {
    if (!path || !path[0]) return "unknown";
    const char* last = path;
    for (const char* p = path; *p; ++p) {
        if (*p == '/' && p[1] != '\0') last = p + 1;
    }
    return last;
}

bool proc_name_is_core(const char* name) {
    if (!name || !name[0]) return false;
    const char* b = s_basename(name);
    if (s_strcmp(b, "smt-init") == 0 ||
        s_strcmp(b, "servicemanager") == 0 ||
        s_strcmp(b, "smt-hald") == 0 ||
        s_strcmp(b, "surfaceflinger") == 0 ||
        s_strcmp(b, "installd") == 0 ||
        s_strcmp(b, "idmap2d") == 0 ||
        s_strcmp(b, "artd") == 0 ||
        s_strcmp(b, "keystore2") == 0 ||
        s_strcmp(b, "zygote64") == 0 ||
        s_strcmp(b, "app_process64") == 0 ||
        s_strcmp(b, "system_server") == 0 ||
        s_strcmp(b, "main") == 0) {
        return true;
    }
    // PR_SET_NAME truncates long Android package names to the last 15 chars.
    // Protect critical persistent system processes (killing networkstack crashes system_server!).
    if (s_contains(b, "systemui") ||
        s_contains(b, "launcher") ||
        s_contains(b, "putmethod.latin") ||
        s_contains(b, "lineagesettings") ||
        s_contains(b, "rkstack.process") ||
        s_contains(b, "networkstack") ||
        s_contains(b, "roid.recentspsp")) {
        return true;
    }
    return false;
}

static bool is_pid_dead_or_zombie(int32_t pid) {
    if (pid <= 0) return true;
    if (raw_sys2(SYS_kill, pid, 0) == -ESRCH) return true;
    char pbuf[48];
    size_t pos = 0;
    const char* pfx = "/proc/";
    while (*pfx) pbuf[pos++] = *pfx++;
    push_dec(pbuf, sizeof(pbuf), pos, static_cast<uint64_t>(pid));
    const char* sfx = "/stat";
    while (*sfx && pos + 1 < sizeof(pbuf)) pbuf[pos++] = *sfx++;
    pbuf[pos] = '\0';
    long fd = raw_sys4(SYS_openat, AT_FDCWD, reinterpret_cast<long>(pbuf), O_RDONLY | O_CLOEXEC, 0);
    if (fd < 0) return (fd == -ENOENT || fd == -ESRCH);
    char sbuf[256];
    long n = raw_sys3(SYS_read, fd, reinterpret_cast<long>(sbuf), sizeof(sbuf) - 1);
    raw_sys1(SYS_close, fd);
    if (n <= 0) return true;
    sbuf[n] = '\0';
    long rp = -1;
    for (long i = n - 1; i >= 0; --i) {
        if (sbuf[i] == ')') { rp = i; break; }
    }
    if (rp >= 0 && rp + 2 < n) {
        char st = sbuf[rp + 2];
        if (st == 'Z' || st == 'X' || st == 'x') return true;
    }
    return false;
}

static void format_snapshot_locked(SharedArena* a, char* dst, size_t cap) {
    if (!a || !dst || cap == 0) return;
    size_t pos = 0;
    bool first = true;
    for (uint32_t i = 0; i < MAX_PROCS; ++i) {
        int32_t p = a->procs[i].host_pid.load(std::memory_order_relaxed);
        if (p <= 0) continue;
        if (!first && pos + 2 < cap) dst[pos++] = ',';
        first = false;
        push_dec(dst, cap, pos, static_cast<uint64_t>(p));
        if (pos + 2 < cap) dst[pos++] = ':';
        const char* cm = a->procs[i].comm[0] ? a->procs[i].comm : "?";
        while (*cm && pos + 2 < cap) dst[pos++] = *cm++;
    }
    dst[pos] = '\0';
}

static void record_peak_locked(SharedArena* a, uint32_t live) {
    if (!a) return;
    uint64_t now = boottime_ms();
    uint64_t hr = a->home_ready_bt_ms.load(std::memory_order_acquire);
    bool in_boot = (hr == 0) || (now < hr + 60000ULL);
    if (live > a->true_peak_all.load(std::memory_order_relaxed)) {
        a->true_peak_all.store(live, std::memory_order_release);
        format_snapshot_locked(a, a->peak_all_snapshot, sizeof(a->peak_all_snapshot));
    }
    if (in_boot && live > a->true_peak_boot.load(std::memory_order_relaxed)) {
        a->true_peak_boot.store(live, std::memory_order_release);
        format_snapshot_locked(a, a->peak_boot_snapshot, sizeof(a->peak_boot_snapshot));
    }
}

static ProcEntry* register_pid_locked(SharedArena* a, int32_t pid, uint32_t uid, uint32_t gid,
                                      const char* comm, bool force_core, int* out_slot) {
    int existing = -1;
    int free_slot = -1;
    uint32_t live = 0;
    for (uint32_t i = 0; i < MAX_PROCS; ++i) {
        int32_t p = a->procs[i].host_pid.load(std::memory_order_relaxed);
        if (p == pid) {
            existing = static_cast<int>(i);
            ++live;
            continue;
        }
        if (p > 0) {
            if (is_pid_dead_or_zombie(p)) {
                a->procs[i].host_pid.store(0, std::memory_order_relaxed);
                p = 0;
            } else {
                ++live;
            }
        }
        if (p == 0 && free_slot < 0) {
            free_slot = static_cast<int>(i);
        }
    }
    int slot = existing >= 0 ? existing : free_slot;
    if (slot >= 0) {
        ProcEntry& e = a->procs[slot];
        const char* clean = (comm && comm[0]) ? s_basename(comm) : nullptr;
        if (existing < 0) {
            uint64_t now = boottime_ms();
            e.vpid = a->next_vpid.fetch_add(1, std::memory_order_relaxed);
            e.uid = e.euid = e.suid = uid;
            e.gid = e.egid = e.sgid = gid;
            e.ngroups = 0;
            s_strlcpy(e.selinux_ctx, "u:r:su:s0", sizeof(e.selinux_ctx));
            s_strlcpy(e.comm, clean ? clean : "guest", sizeof(e.comm));
            e.birth_seq = a->next_birth_seq.fetch_add(1, std::memory_order_relaxed);
            e.birth_bt_ms = now;
            e.cached_since_ms = 0;
            e.last_fg_ms = now;
            e.oom_adj = 0;      // Protected as foreground until ActivityManager demotes via LMK_PROCPRIO
            e.oom_adj_set = 0;
            e.is_core = (force_core || (clean && proc_name_is_core(clean))) ? 1 : 0;
            e.host_pid.store(pid, std::memory_order_release);
            ++live;
        } else if (clean) {
            s_strlcpy(e.comm, clean, sizeof(e.comm));
            if (force_core || proc_name_is_core(clean)) e.is_core = 1;
        }
        record_peak_locked(a, live);
    }
    if (out_slot) *out_slot = slot;
    return slot >= 0 ? &a->procs[slot] : nullptr;
}

ProcEntry* proc_register_current(uint32_t uid, uint32_t gid, const char* comm, bool force_core) {
    SharedArena* a = g_rt.arena;
    if (!a) return nullptr;
    int pid = static_cast<int>(raw_sys0(SYS_getpid));
    g_rt.host_pid = pid;

    a->proc_lock.lock();
    int slot = -1;
    ProcEntry* e = register_pid_locked(a, pid, uid, gid, comm, force_core, &slot);
    if (slot >= 0) g_rt.proc_slot = slot;
    a->proc_lock.unlock();
    return e;
}

ProcEntry* proc_register_child(int32_t child_pid, uint32_t uid, uint32_t gid,
                               const char* comm, bool force_core) {
    SharedArena* a = g_rt.arena;
    if (!a || child_pid <= 0) return nullptr;
    a->proc_lock.lock();
    ProcEntry* e = register_pid_locked(a, child_pid, uid, gid, comm, force_core, nullptr);
    a->proc_lock.unlock();
    return e;
}

void proc_set_current_comm(const char* name) {
    if (!g_rt.arena || !name || !name[0]) return;
    int pid = static_cast<int>(raw_sys0(SYS_getpid));
    const char* clean = s_basename(name);
    // Keep meaningful daemon names (installd, idmap2d, etc.) when main thread joins Binder pool.
    if (s_strncmp(clean, "binder:", 7) == 0) return;
    SharedArena* a = g_rt.arena;
    a->proc_lock.lock();
    for (uint32_t i = 0; i < MAX_PROCS; ++i) {
        if (a->procs[i].host_pid.load(std::memory_order_relaxed) == pid) {
            s_strlcpy(a->procs[i].comm, clean, sizeof(a->procs[i].comm));
            if (proc_name_is_core(clean)) a->procs[i].is_core = 1;
            g_rt.proc_slot = static_cast<int>(i);
            break;
        }
    }
    a->proc_lock.unlock();
}

void proc_update_oom_adj(int32_t pid, int32_t oom_adj) {
    if (!g_rt.arena || pid <= 0) return;
    SharedArena* a = g_rt.arena;
    uint64_t now = boottime_ms();
    a->proc_lock.lock();
    for (uint32_t i = 0; i < MAX_PROCS; ++i) {
        if (a->procs[i].host_pid.load(std::memory_order_relaxed) == pid) {
            ProcEntry& e = a->procs[i];
            e.oom_adj = oom_adj;
            e.oom_adj_set = 1;
            if (oom_adj <= 250) {
                // Top / foreground / visible / perceptible / active IME / started fg service
                e.last_fg_ms = now;
                e.cached_since_ms = 0;
            } else if (oom_adj >= 900) {
                // Android CACHED_APP_MIN_ADJ (900..999): record when it first entered cached state
                if (e.cached_since_ms == 0) e.cached_since_ms = now;
            } else {
                // Backup(300), heavy(400), service(500), Home(600), previous/last-app-left(700), service_b(800)
                e.cached_since_ms = 0;
            }
            break;
        }
    }
    a->proc_lock.unlock();
}

void proc_unregister_pid(int32_t pid) {
    if (!g_rt.arena || pid <= 0) return;
    SharedArena* a = g_rt.arena;
    a->proc_lock.lock();
    for (uint32_t i = 0; i < MAX_PROCS; ++i) {
        if (a->procs[i].host_pid.load(std::memory_order_relaxed) == pid) {
            a->procs[i].host_pid.store(0, std::memory_order_release);
            break;
        }
    }
    a->proc_lock.unlock();
}

void proc_unregister_current() {
    proc_unregister_pid(static_cast<int32_t>(raw_sys0(SYS_getpid)));
}

void proc_mark_home_ready() {
    if (!g_rt.arena) return;
    uint64_t expected = 0;
    uint64_t now = boottime_ms();
    if (now == 0) now = 1;
    if (g_rt.arena->home_ready_bt_ms.compare_exchange_strong(expected, now, std::memory_order_release)) {
        log_fmt("[smtrt-peak] home_ready_bt_ms=%lu (boot_cap=%u active for +60s, then steady_cap=%u)\n",
                static_cast<unsigned long>(now),
                g_rt.arena->boot_proc_cap, g_rt.arena->max_guest_procs);
    }
}

uint32_t proc_active_cap() {
    SharedArena* a = g_rt.arena;
    if (!a) return 28;
    uint32_t steady = a->max_guest_procs > 0 ? a->max_guest_procs : 28;
    uint32_t boot = a->boot_proc_cap > 0 ? a->boot_proc_cap : 24;
    if (boot > steady) boot = steady;
    uint64_t hr = a->home_ready_bt_ms.load(std::memory_order_acquire);
    if (hr == 0 || boottime_ms() < hr + 60000ULL) return boot;
    return steady;
}

static bool is_comm_in_backoff_locked(const SharedArena* a, const char* comm, uint64_t now) {
    if (!comm || !comm[0]) return false;
    for (uint32_t i = 0; i < SharedArena::MAX_EVICT_BACKOFF; ++i) {
        if (a->evict_backoff[i].comm[0] && s_strcmp(a->evict_backoff[i].comm, comm) == 0) {
            return now < a->evict_backoff[i].backoff_until_ms;
        }
    }
    return false;
}

static void record_evict_backoff_locked(SharedArena* a, const char* comm, uint64_t now) {
    if (!comm || !comm[0]) return;
    int slot = -1;
    int oldest = 0;
    uint64_t oldest_ms = ~0ULL;
    for (uint32_t i = 0; i < SharedArena::MAX_EVICT_BACKOFF; ++i) {
        if (a->evict_backoff[i].comm[0] && s_strcmp(a->evict_backoff[i].comm, comm) == 0) {
            slot = static_cast<int>(i);
            break;
        }
        if (a->evict_backoff[i].comm[0] == '\0' && slot < 0) {
            slot = static_cast<int>(i);
        }
        if (a->evict_backoff[i].last_evict_ms < oldest_ms) {
            oldest_ms = a->evict_backoff[i].last_evict_ms;
            oldest = static_cast<int>(i);
        }
    }
    if (slot < 0) slot = oldest;
    auto& b = a->evict_backoff[slot];
    if (s_strcmp(b.comm, comm) != 0) {
        s_strlcpy(b.comm, comm, sizeof(b.comm));
        b.evict_count = 1;
    } else if (now >= b.last_evict_ms && (now - b.last_evict_ms) < 600000ULL) {
        b.evict_count++;
    } else {
        b.evict_count = 1;
    }
    b.last_evict_ms = now;
    // Exponential back-off so services Android restarts immediately are not thrash-evicted:
    // 1st eviction -> 60s, 2nd -> 180s, 3rd+ -> 600s.
    uint64_t delay_ms = (b.evict_count == 1) ? 60000ULL
                        : (b.evict_count == 2) ? 180000ULL
                                               : 600000ULL;
    b.backoff_until_ms = now + delay_ms;
}

// Pick ONLY an evictable CACHED guest process (oom_adj >= 900, oldest cached first),
// strictly respecting guest ActivityManager ranking and per-comm restart back-off.
// NEVER evicts: core daemons, system_server, SystemUI, Home(600), keyboard, top(0),
// visible(100), perceptible/fg-service(200..250), services(500/800), previous/last-app-left(700),
// or any newly launched unclassified process (oom_adj_set == 0).
static int pick_cached_victim_locked(const SharedArena* a, int32_t caller_pid,
                                     uint64_t min_cached_ms, uint64_t now) {
    int best_slot = -1;
    uint64_t best_cached_ms = ~0ULL;
    int32_t best_adj = -10000;
    uint64_t best_seq = ~0ULL;

    for (uint32_t i = 0; i < MAX_PROCS; ++i) {
        const ProcEntry& e = a->procs[i];
        int32_t p = e.host_pid.load(std::memory_order_relaxed);
        if (p <= 0 || p == caller_pid || e.is_core != 0) continue;
        // Strict guest ActivityManager ranking gate: CACHED_APP_MIN_ADJ = 900 ONLY!
        if (!e.oom_adj_set || e.oom_adj < 900) continue;
        // For proactive mem-trim (min_cached_ms > 0), also keep a 15s grace after leaving fg;
        // for hard fork-cap enforcement (min_cached_ms == 0), oom_adj >= 900 already means AM
        // finished saving state (the last-app-left stays at PREVIOUS_APP_ADJ = 700).
        if (min_cached_ms > 0 && e.last_fg_ms > 0 && now >= e.last_fg_ms && (now - e.last_fg_ms) < 15000ULL) continue;
        if (min_cached_ms > 0 &&
            (e.cached_since_ms == 0 || (now >= e.cached_since_ms && (now - e.cached_since_ms) < min_cached_ms))) {
            continue;
        }
        bool is_starting = (s_strcmp(e.comm, "zygote-child") == 0 ||
                            s_contains(e.comm, "pre-initialized") ||
                            s_contains(e.comm, "re-initialized"));
        if (is_starting) continue;
        if (is_comm_in_backoff_locked(a, e.comm, now)) continue;

        uint64_t cms = e.cached_since_ms;
        bool better = (best_slot < 0) ||
                      (cms < best_cached_ms) ||
                      (cms == best_cached_ms && e.oom_adj > best_adj) ||
                      (cms == best_cached_ms && e.oom_adj == best_adj && e.birth_seq < best_seq);
        if (better) {
            best_slot = static_cast<int>(i);
            best_cached_ms = cms;
            best_adj = e.oom_adj;
            best_seq = e.birth_seq;
        }
    }
    return best_slot;
}

bool proc_enforce_cap_before_fork(int32_t caller_pid,
                                  void (*on_evict_pid)(int32_t),
                                  uint32_t* out_live_after,
                                  bool reserve_slot) {
    SharedArena* a = g_rt.arena;
    if (!a) return true;
    uint32_t cap = proc_active_cap();
    if (cap == 0) return true;
    // Absolute safety ceiling strictly below Android's host 32-process phantom limit.
    constexpr uint32_t kHostSafetyCeiling = 28;

    for (int round = 0; round < 8; ++round) {
        int32_t pruned[16];
        int n_pruned = 0;
        int victim_slot = -1;
        int32_t victim_pid = 0;
        int32_t victim_adj = 0;
        char victim_comm[32] = {};
        uint32_t live = 0;
        uint32_t reserved = 0;
        uint64_t now = boottime_ms();

        a->proc_lock.lock();
        for (uint32_t i = 0; i < MAX_PROCS; ++i) {
            int32_t p = a->procs[i].host_pid.load(std::memory_order_relaxed);
            if (p <= 0) continue;
            if (p != caller_pid && is_pid_dead_or_zombie(p)) {
                a->procs[i].host_pid.store(0, std::memory_order_release);
                if (n_pruned < 16) pruned[n_pruned++] = p;
                continue;
            }
            ++live;
        }
        // Count live concurrent fork reservations (auto-pruning any dead parent PID).
        int free_res = -1;
        for (int r = 0; r < 16; ++r) {
            int32_t rp = a->fork_res_pids[r];
            if (rp > 0) {
                if (rp != caller_pid && is_pid_dead_or_zombie(rp)) {
                    a->fork_res_pids[r] = 0;
                    if (free_res < 0) free_res = r;
                } else {
                    ++reserved;
                }
            } else if (free_res < 0) {
                free_res = r;
            }
        }

        if (live + reserved < cap) {
            if (reserve_slot && free_res >= 0) {
                a->fork_res_pids[free_res] = caller_pid;
            }
            if (out_live_after) *out_live_after = live;
            a->proc_lock.unlock();
            if (on_evict_pid) {
                for (int k = 0; k < n_pruned; ++k) on_evict_pid(pruned[k]);
            }
            return true;
        }

        victim_slot = pick_cached_victim_locked(a, caller_pid, 0, now);
        if (victim_slot < 0) {
            // Nothing cached (oom_adj >= 900) is evictable: NEVER evict fg/visible/previous/service!
            bool should_log = (now >= a->last_no_evict_log_ms + 10000ULL);
            if (should_log) a->last_no_evict_log_ms = now;
            bool allow_below_ceiling = (live + reserved < kHostSafetyCeiling);
            if (allow_below_ceiling && reserve_slot && free_res >= 0) {
                a->fork_res_pids[free_res] = caller_pid;
            }
            if (out_live_after) *out_live_after = live;
            a->proc_lock.unlock();
            if (on_evict_pid) {
                for (int k = 0; k < n_pruned; ++k) on_evict_pid(pruned[k]);
            }
            if (should_log) {
                log_fmt("[smtrt-guard] cap=%u no evictable cached procs (live=%u res=%u); %s\n",
                        cap, live, reserved,
                        allow_below_ceiling ? "evicting nothing (below host ceiling)" : "denying fork at safety ceiling");
            }
            return allow_below_ceiling;
        }

        victim_pid = a->procs[victim_slot].host_pid.load(std::memory_order_relaxed);
        victim_adj = a->procs[victim_slot].oom_adj;
        s_strlcpy(victim_comm, a->procs[victim_slot].comm, sizeof(victim_comm));
        record_evict_backoff_locked(a, victim_comm, now);
        a->procs[victim_slot].host_pid.store(0, std::memory_order_release);
        uint32_t ev_cnt = a->guard_evictions.fetch_add(1, std::memory_order_relaxed) + 1;
        a->proc_lock.unlock();

        if (on_evict_pid) {
            for (int k = 0; k < n_pruned; ++k) on_evict_pid(pruned[k]);
        }

        raw_sys2(SYS_kill, victim_pid, SIGKILL);
        log_fmt("[smtrt-guard] evicted pid=%d comm=%s oom_adj=%d (live=%u cap=%u evictions=%u)\n",
                victim_pid, victim_comm, victim_adj, live, cap, ev_cnt);
        for (int w = 0; w < 10; ++w) {
            if (is_pid_dead_or_zombie(victim_pid)) break;
            struct timespec ts{0, 20000000L};  // 20 ms
            raw_sys2(SYS_nanosleep, reinterpret_cast<long>(&ts), 0);
        }
        if (on_evict_pid) on_evict_pid(victim_pid);
    }
    return false;
}

ProcEntry* proc_finish_fork(int32_t caller_pid, int32_t child_pid,
                            uint32_t uid, uint32_t gid,
                            const char* comm, bool force_core) {
    SharedArena* a = g_rt.arena;
    if (!a) return nullptr;
    a->proc_lock.lock();
    for (int r = 0; r < 16; ++r) {
        if (a->fork_res_pids[r] == caller_pid) {
            a->fork_res_pids[r] = 0;
            break;
        }
    }
    ProcEntry* e = nullptr;
    if (child_pid > 0) {
        e = register_pid_locked(a, child_pid, uid, gid, comm, force_core, nullptr);
    }
    a->proc_lock.unlock();
    return e;
}

bool proc_evict_oldest_non_core(int32_t caller_pid, uint64_t min_age_ms,
                                void (*on_evict_pid)(int32_t)) {
    SharedArena* a = g_rt.arena;
    if (!a) return false;
    uint64_t now = boottime_ms();
    int victim_slot = -1;
    int32_t victim_pid = 0;
    int32_t victim_adj = 0;
    char victim_comm[32] = {};
    uint32_t live = 0;

    a->proc_lock.lock();
    for (uint32_t i = 0; i < MAX_PROCS; ++i) {
        int32_t p = a->procs[i].host_pid.load(std::memory_order_relaxed);
        if (p <= 0) continue;
        if (p != caller_pid && is_pid_dead_or_zombie(p)) {
            a->procs[i].host_pid.store(0, std::memory_order_release);
            continue;
        }
        ++live;
    }
    victim_slot = pick_cached_victim_locked(a, caller_pid, min_age_ms, now);
    if (victim_slot < 0) {
        bool should_log = (now >= a->last_no_evict_log_ms + 30000ULL);
        if (should_log) a->last_no_evict_log_ms = now;
        a->proc_lock.unlock();
        if (should_log) {
            log_fmt("[smtrt-guard] mem-trim: no evictable cached procs (live=%u); evicting nothing\n", live);
        }
        return false;
    }
    victim_pid = a->procs[victim_slot].host_pid.load(std::memory_order_relaxed);
    victim_adj = a->procs[victim_slot].oom_adj;
    s_strlcpy(victim_comm, a->procs[victim_slot].comm, sizeof(victim_comm));
    record_evict_backoff_locked(a, victim_comm, now);
    a->procs[victim_slot].host_pid.store(0, std::memory_order_release);
    uint32_t ev_cnt = a->guard_evictions.fetch_add(1, std::memory_order_relaxed) + 1;
    a->proc_lock.unlock();

    raw_sys2(SYS_kill, victim_pid, SIGKILL);
    log_fmt("[smtrt-guard] mem-trim evicted pid=%d comm=%s oom_adj=%d (live=%u evictions=%u)\n",
            victim_pid, victim_comm, victim_adj, live, ev_cnt);
    for (int w = 0; w < 10; ++w) {
        if (is_pid_dead_or_zombie(victim_pid)) break;
        struct timespec ts{0, 20000000L};
        raw_sys2(SYS_nanosleep, reinterpret_cast<long>(&ts), 0);
    }
    if (on_evict_pid) on_evict_pid(victim_pid);
    return true;
}

uint32_t proc_count_live() {
    SharedArena* a = g_rt.arena;
    if (!a) return 0;
    uint32_t live = 0;
    a->proc_lock.lock();
    for (uint32_t i = 0; i < MAX_PROCS; ++i) {
        int32_t p = a->procs[i].host_pid.load(std::memory_order_relaxed);
        if (p <= 0) continue;
        if (is_pid_dead_or_zombie(p)) {
            a->procs[i].host_pid.store(0, std::memory_order_release);
        } else {
            ++live;
        }
    }
    a->proc_lock.unlock();
    return live;
}

void proc_log_peak_summary(const char* tag) {
    SharedArena* a = g_rt.arena;
    if (!a) return;
    char boot_snap[768];
    char all_snap[768];
    uint32_t pb = 0, pa = 0, ev = 0, live = 0;
    a->proc_lock.lock();
    for (uint32_t i = 0; i < MAX_PROCS; ++i) {
        int32_t p = a->procs[i].host_pid.load(std::memory_order_relaxed);
        if (p > 0) {
            if (is_pid_dead_or_zombie(p)) {
                a->procs[i].host_pid.store(0, std::memory_order_release);
            } else {
                ++live;
            }
        }
    }
    pb = a->true_peak_boot.load(std::memory_order_acquire);
    pa = a->true_peak_all.load(std::memory_order_acquire);
    ev = a->guard_evictions.load(std::memory_order_acquire);
    s_strlcpy(boot_snap, a->peak_boot_snapshot, sizeof(boot_snap));
    s_strlcpy(all_snap, a->peak_all_snapshot, sizeof(all_snap));
    a->proc_lock.unlock();
    log_fmt("[smtrt-peak] (%s) live=%u true_peak_boot=%u (cap=%u) true_peak_all=%u (cap=%u) evictions=%u\n",
            tag ? tag : "summary", live, pb, a->boot_proc_cap, pa, a->max_guest_procs, ev);
    log_fmt("[smtrt-peak-boot-procs] %s\n", boot_snap);
    log_fmt("[smtrt-peak-all-procs] %s\n", all_snap);
}

ProcEntry* proc_current() {
    if (!g_rt.arena) return nullptr;
    int pid = static_cast<int>(raw_sys0(SYS_getpid));
    if (g_rt.proc_slot >= 0 && g_rt.host_pid == pid &&
        g_rt.arena->procs[g_rt.proc_slot].host_pid.load(std::memory_order_relaxed) == pid) {
        return &g_rt.arena->procs[g_rt.proc_slot];
    }
    // Forked child: inherit credentials from parent slot if available.
    uint32_t uid = 0, gid = 0;
    if (g_rt.proc_slot >= 0) {
        uid = g_rt.arena->procs[g_rt.proc_slot].euid;
        gid = g_rt.arena->procs[g_rt.proc_slot].egid;
    }
    return proc_register_current(uid, gid, "zygote-child", false);
}

bool proc_is_container_pid(pid_t pid) {
    if (!g_rt.arena || pid <= 0) return false;
    for (uint32_t i = 0; i < MAX_PROCS; ++i) {
        if (g_rt.arena->procs[i].host_pid.load(std::memory_order_relaxed) == pid) {
            return true;
        }
    }
    return false;
}

}  // namespace smtrt
