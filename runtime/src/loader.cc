#include "loader.h"
#include "arena.h"
#include "binder.h"
#include "common.h"
#include "vfs.h"

#include <cerrno>
#include <elf.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/auxv.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace smtrt {

namespace {

static size_t host_page_size() {
    static size_t psz = 0;
    if (psz == 0) {
        unsigned long v = getauxval(AT_PAGESZ);
        psz = (v >= 4096 && (v & (v - 1)) == 0) ? static_cast<size_t>(v) : 4096;
    }
    return psz;
}
constexpr size_t GUEST_STACK_SIZE = 10 * 1024 * 1024;  // > 8 MiB RLIMIT_STACK so ART stack guard page is mapped
constexpr size_t MAX_GUEST_MAPS = 32;

struct GuestMap {
    uintptr_t addr;
    size_t len;
};

static GuestMap g_maps[MAX_GUEST_MAPS];
static size_t g_num_maps = 0;
static char g_current_exe[512] = "/system/bin/init";
static uintptr_t g_real_stack_hi = 0;

static void find_real_stack_hi() {
    if (g_real_stack_hi != 0) return;
    long fd = raw_sys4(SYS_openat, AT_FDCWD, reinterpret_cast<long>("/proc/self/maps"),
                       O_RDONLY | O_CLOEXEC, 0);
    if (fd < 0) return;
    char buf[512];
    char line[256];
    size_t lpos = 0;
    while (true) {
        long n = raw_sys3(SYS_read, fd, reinterpret_cast<long>(buf), sizeof(buf));
        if (n <= 0) break;
        for (long i = 0; i < n; ++i) {
            char c = buf[i];
            if (c == '\n' || lpos + 1 >= sizeof(line)) {
                line[lpos] = '\0';
                // Check if line ends with "[stack]"
                if (lpos >= 7 && s_strcmp(line + lpos - 7, "[stack]") == 0) {
                    // Parse "lo-hi ..."
                    uintptr_t lo = 0, hi = 0;
                    size_t p = 0;
                    while (line[p] && line[p] != '-') {
                        char ch = line[p++];
                        lo <<= 4;
                        if (ch >= '0' && ch <= '9') lo |= (ch - '0');
                        else if (ch >= 'a' && ch <= 'f') lo |= (ch - 'a' + 10);
                        else if (ch >= 'A' && ch <= 'F') lo |= (ch - 'A' + 10);
                    }
                    if (line[p] == '-') ++p;
                    while (line[p] && line[p] != ' ') {
                        char ch = line[p++];
                        hi <<= 4;
                        if (ch >= '0' && ch <= '9') hi |= (ch - '0');
                        else if (ch >= 'a' && ch <= 'f') hi |= (ch - 'a' + 10);
                        else if (ch >= 'A' && ch <= 'F') hi |= (ch - 'A' + 10);
                    }
                    g_real_stack_hi = hi;
                    // Ensure the full 8 MiB region below [stack] is mapped so ART's
                    // mprotect(hi - 8MiB, 4096, PROT_NONE) always succeeds!
                    uintptr_t want_lo = hi - 8 * 1024 * 1024;
                    if (want_lo < lo) {
                        trace_sync("loader: about to mmap MAP_FIXED_NOREPLACE below [stack]");
                        raw_sys6(SYS_mmap, static_cast<long>(want_lo),
                                 static_cast<long>(lo - want_lo),
                                 PROT_READ | PROT_WRITE,
                                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
                        trace_sync("loader: MAP_FIXED_NOREPLACE below [stack] done");
                    }
                    raw_sys1(SYS_close, fd);
                    return;
                }
                lpos = 0;
            } else {
                line[lpos++] = c;
            }
        }
    }
    raw_sys1(SYS_close, fd);
}

static void record_map(uintptr_t addr, size_t len) {
    if (g_num_maps < MAX_GUEST_MAPS) {
        g_maps[g_num_maps++] = {addr, len};
    }
}

static void unmap_previous_guest() {
    for (size_t i = 0; i < g_num_maps; ++i) {
        if (g_maps[i].addr && g_maps[i].len) {
            raw_sys2(SYS_munmap, static_cast<long>(g_maps[i].addr), static_cast<long>(g_maps[i].len));
        }
    }
    g_num_maps = 0;
}

static inline uintptr_t page_down(uintptr_t v) { return v & ~(host_page_size() - 1); }
static inline uintptr_t page_up(uintptr_t v) { return (v + host_page_size() - 1) & ~(host_page_size() - 1); }

struct LoadedElf {
    uintptr_t base = 0;
    uintptr_t entry = 0;
    uintptr_t phdr = 0;
    uint16_t phent = 0;
    uint16_t phnum = 0;
    char interp[256] = {};
    uintptr_t map_addr = 0;
    size_t map_len = 0;
};

static bool load_elf64_raw(const char* host_path, LoadedElf& out) {
    long fd = raw_sys4(SYS_openat, AT_FDCWD, reinterpret_cast<long>(host_path),
                       O_RDONLY | O_CLOEXEC, 0);
    if (fd < 0) {
        log_fmt("[loader] open ELF %s failed: %ld\n", host_path, fd);
        return false;
    }

    Elf64_Ehdr ehdr{};
    if (raw_sys4(SYS_pread64, fd, reinterpret_cast<long>(&ehdr), sizeof(ehdr), 0) !=
        static_cast<long>(sizeof(ehdr))) {
        raw_sys1(SYS_close, fd);
        return false;
    }
    if (ehdr.e_ident[0] != ELFMAG0 || ehdr.e_ident[1] != ELFMAG1 ||
        ehdr.e_ident[2] != ELFMAG2 || ehdr.e_ident[3] != ELFMAG3 ||
        ehdr.e_ident[EI_CLASS] != ELFCLASS64) {
        log_fmt("[loader] %s is not ELF64\n", host_path);
        raw_sys1(SYS_close, fd);
        return false;
    }

    if (ehdr.e_phnum > 64) {
        raw_sys1(SYS_close, fd);
        return false;
    }
    Elf64_Phdr phdrs[64];
    size_t ph_bytes = static_cast<size_t>(ehdr.e_phnum) * sizeof(Elf64_Phdr);
    if (raw_sys4(SYS_pread64, fd, reinterpret_cast<long>(phdrs), static_cast<long>(ph_bytes),
                 static_cast<long>(ehdr.e_phoff)) != static_cast<long>(ph_bytes)) {
        raw_sys1(SYS_close, fd);
        return false;
    }

    uintptr_t min_v = UINTPTR_MAX, max_v = 0;
    for (uint16_t i = 0; i < ehdr.e_phnum; ++i) {
        if (phdrs[i].p_type == PT_LOAD) {
            uintptr_t lo = page_down(phdrs[i].p_vaddr);
            uintptr_t hi = page_up(phdrs[i].p_vaddr + phdrs[i].p_memsz);
            if (lo < min_v) min_v = lo;
            if (hi > max_v) max_v = hi;
        } else if (phdrs[i].p_type == PT_INTERP && phdrs[i].p_filesz < sizeof(out.interp)) {
            long n = raw_sys4(SYS_pread64, fd, reinterpret_cast<long>(out.interp),
                              static_cast<long>(phdrs[i].p_filesz),
                              static_cast<long>(phdrs[i].p_offset));
            if (n > 0) out.interp[n - 1] = '\0';
        }
    }
    if (min_v >= max_v) {
        raw_sys1(SYS_close, fd);
        return false;
    }

    size_t span = max_v - min_v;
    bool is_dyn = (ehdr.e_type == ET_DYN);
    uintptr_t hint = is_dyn ? 0 : min_v;
    int rflags = MAP_PRIVATE | MAP_ANONYMOUS | (is_dyn ? 0 : MAP_FIXED);
    long res = raw_sys6(SYS_mmap, static_cast<long>(hint), static_cast<long>(span),
                        PROT_NONE, rflags, -1, 0);
    if (res < 0 && res > -4096) {
        log_fmt("[loader] reserve %s (%zu bytes) failed: %ld\n", host_path, span, res);
        raw_sys1(SYS_close, fd);
        return false;
    }
    uintptr_t res_addr = static_cast<uintptr_t>(res);
    uintptr_t bias = res_addr - min_v;
    out.map_addr = res_addr;
    out.map_len = span;

    for (uint16_t i = 0; i < ehdr.e_phnum; ++i) {
        const auto& ph = phdrs[i];
        if (ph.p_type != PT_LOAD) continue;

        int prot = 0;
        if (ph.p_flags & PF_R) prot |= PROT_READ;
        if (ph.p_flags & PF_W) prot |= PROT_WRITE;
        if (ph.p_flags & PF_X) prot |= PROT_EXEC;

        uintptr_t seg_lo = page_down(ph.p_vaddr);
        uintptr_t file_end = ph.p_vaddr + ph.p_filesz;
        uintptr_t mem_end = ph.p_vaddr + ph.p_memsz;
        uintptr_t map_file_end = page_up(file_end);
        off_t file_off = static_cast<off_t>(page_down(ph.p_offset));

        if (map_file_end > seg_lo) {
            bool need_zero_tail = (mem_end > file_end && map_file_end > file_end);
            int map_prot = need_zero_tail ? (prot | PROT_WRITE) : prot;
            bool force_anon_exec = ((prot & PROT_EXEC) != 0) &&
                                   ((runtime_flags() & SMT_FLAG_ANON_EXEC_LOADER) != 0);
            long m = force_anon_exec
                         ? -EACCES
                         : raw_sys6(SYS_mmap, static_cast<long>(bias + seg_lo),
                                    static_cast<long>(map_file_end - seg_lo),
                                    map_prot, MAP_PRIVATE | MAP_FIXED, fd, file_off);
            if ((m == -EACCES || m == -EPERM) && (prot & PROT_EXEC)) {
                // Map guest PROT_EXEC segments anonymously (RW + pread64 + mprotect(RX))
                // to satisfy Android 10+ SELinux untrusted_app W^X / no-exec restrictions
                // on app_data_file across stock devices.
                if (!force_anon_exec) {
                    trace_sync("loader: file mmap PROT_EXEC EACCES -> anon RW + pread64 + mprotect(RX)");
                }
                size_t seg_len = map_file_end - seg_lo;
                m = raw_sys6(SYS_mmap, static_cast<long>(bias + seg_lo),
                             static_cast<long>(seg_len),
                             PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
                if (m < 0 && m > -4096) {
                    log_fmt("[loader] anon mmap seg %u failed: %ld\n", i, m);
                    raw_sys1(SYS_close, fd);
                    return false;
                }
                size_t to_read = (file_end > seg_lo) ? (file_end - seg_lo) : 0;
                size_t done = 0;
                while (done < to_read) {
                    long nr = raw_sys4(SYS_pread64, fd,
                                       static_cast<long>(bias + seg_lo + done),
                                       static_cast<long>(to_read - done),
                                       static_cast<long>(file_off + done));
                    if (nr < 0) {
                        if (nr == -EINTR) continue;
                        log_fmt("[loader] pread64 seg %u failed: %ld\n", i, nr);
                        raw_sys1(SYS_close, fd);
                        return false;
                    }
                    if (nr == 0) break;
                    done += static_cast<size_t>(nr);
                }
                if (done < to_read) {
                    log_fmt("[loader] short pread64 seg %u: %zu < %zu\n", i, done, to_read);
                    raw_sys1(SYS_close, fd);
                    return false;
                }
                long mpr = raw_sys3(SYS_mprotect, m, static_cast<long>(seg_len),
                                    (prot & PROT_EXEC) ? (prot | PROT_READ) : prot);
                if (mpr < 0) {
                    log_fmt("[loader] mprotect(RX) seg %u failed: %ld\n", i, mpr);
                    raw_sys1(SYS_close, fd);
                    return false;
                }
            } else {
                if (m < 0 && m > -4096) {
                    log_fmt("[loader] mmap seg %u failed: %ld\n", i, m);
                    raw_sys1(SYS_close, fd);
                    return false;
                }
                if (need_zero_tail) {
                    size_t zlen = (mem_end < map_file_end ? mem_end : map_file_end) - file_end;
                    s_memset(reinterpret_cast<void*>(bias + file_end), 0, zlen);
                }
                if (map_prot != prot) {
                    long mpr = raw_sys3(SYS_mprotect, m, static_cast<long>(map_file_end - seg_lo),
                                        (prot & PROT_EXEC) ? (prot | PROT_READ) : prot);
                    if (mpr < 0) {
                        log_fmt("[loader] mprotect seg %u failed: %ld\n", i, mpr);
                        raw_sys1(SYS_close, fd);
                        return false;
                    }
                }
            }
#if defined(__aarch64__)
            if (prot & PROT_EXEC) {
                __builtin___clear_cache(reinterpret_cast<char*>(bias + seg_lo),
                                        reinterpret_cast<char*>(bias + map_file_end));
                if ((prot & PROT_READ) == 0) {
                    (void)raw_sys3(SYS_mprotect, static_cast<long>(bias + seg_lo),
                                   static_cast<long>(map_file_end - seg_lo), prot);
                }
            }
#endif
        }
        uintptr_t bss_end = page_up(mem_end);
        if (bss_end > map_file_end) {
            long b = raw_sys6(SYS_mmap, static_cast<long>(bias + map_file_end),
                              static_cast<long>(bss_end - map_file_end),
                              prot, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
            if (b < 0 && b > -4096) {
                raw_sys1(SYS_close, fd);
                return false;
            }
        }
    }

    out.base = bias;
    out.entry = bias + ehdr.e_entry;
    out.phent = ehdr.e_phentsize;
    out.phnum = ehdr.e_phnum;
    out.phdr = bias + ehdr.e_phoff;
    for (uint16_t i = 0; i < ehdr.e_phnum; ++i) {
        if (phdrs[i].p_type == PT_PHDR) {
            out.phdr = bias + phdrs[i].p_vaddr;
            break;
        }
        if (phdrs[i].p_type == PT_LOAD && phdrs[i].p_offset <= ehdr.e_phoff &&
            ehdr.e_phoff < phdrs[i].p_offset + phdrs[i].p_filesz) {
            out.phdr = bias + phdrs[i].p_vaddr + (ehdr.e_phoff - phdrs[i].p_offset);
        }
    }

    raw_sys1(SYS_close, fd);
    return true;
}

static void close_cloexec_fds() {
    for (int fd = 3; fd < MAX_VFDS; ++fd) {
        if (fd == rt().arena_fd || fd == rt().bpool_fd) continue;
        long fl = raw_sys3(SYS_fcntl, fd, F_GETFD, 0);
        if (fl >= 0 && (fl & FD_CLOEXEC)) {
            VfdEntry* v = vfd_get(fd);
            if (v && v->kind == VFD_BINDER) {
                binder_close(fd);
            }
            vfd_clear(fd);
            raw_sys1(SYS_close, fd);
        }
    }
}

}  // namespace

const char* loader_current_exe() { return g_current_exe; }

ExecResult loader_exec_in_place(const char* guest_path, char* const argv[], char* const envp[]) {
    ExecResult res{};
    if (!guest_path || guest_path[0] == '\0') {
        res.err = -ENOENT;
        return res;
    }

    // 1. Resolve target binary (and check shebang #! scripts too!).
    ResolvedPath rp;
    if (!vfs_resolve(AT_FDCWD, guest_path, true, rp) || rp.kind != VPATH_ROOTFS) {
        res.err = -ENOENT;
        return res;
    }

    // Peek first 128 bytes to see if it's ELF or a #! script.
    long peek_fd = raw_sys4(SYS_openat, AT_FDCWD, reinterpret_cast<long>(rp.host_path),
                            O_RDONLY | O_CLOEXEC, 0);
    if (peek_fd < 0) {
        res.err = static_cast<int>(peek_fd);
        return res;
    }
    char magic[128];
    s_memset(magic, 0, sizeof(magic));
    long mn = raw_sys3(SYS_read, peek_fd, reinterpret_cast<long>(magic), sizeof(magic) - 1);
    raw_sys1(SYS_close, peek_fd);
    if (mn < 4) {
        res.err = -ENOEXEC;
        return res;
    }

    // 2. Copy guest_path, argv, envp into temporary anon mmap BEFORE unmapping old guest stack!
    constexpr size_t SCRATCH_SZ = 256 * 1024;
    long scratch_addr = raw_sys6(SYS_mmap, 0, SCRATCH_SZ, PROT_READ | PROT_WRITE,
                                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (scratch_addr < 0 && scratch_addr > -4096) {
        res.err = -ENOMEM;
        return res;
    }
    char* scratch = reinterpret_cast<char*>(scratch_addr);
    size_t spos = 0;
    auto copy_str = [&](const char* s) -> const char* {
        if (!s) s = "";
        size_t l = s_strlen(s) + 1;
        if (spos + l > SCRATCH_SZ) return "";
        char* dst = scratch + spos;
        s_memcpy(dst, s, l);
        spos += l;
        return dst;
    };

    const char* saved_guest_path = copy_str(rp.guest_path);
    const char* saved_argv[256];
    int saved_argc = 0;
    const char* saved_envp[256];
    int saved_envc = 0;

    // Handle #! interpreter scripts cleanly.
    if (magic[0] == '#' && magic[1] == '!') {
        char* p = magic + 2;
        while (*p == ' ' || *p == '\t') ++p;
        char* end = p;
        while (*end && *end != '\n' && *end != '\r' && *end != ' ' && *end != '\t') ++end;
        *end = '\0';
        if (*p == '\0') {
            raw_sys2(SYS_munmap, scratch_addr, SCRATCH_SZ);
            res.err = -ENOEXEC;
            return res;
        }
        if (!vfs_resolve(AT_FDCWD, p, true, rp) || rp.kind != VPATH_ROOTFS) {
            raw_sys2(SYS_munmap, scratch_addr, SCRATCH_SZ);
            res.err = -ENOENT;
            return res;
        }
        saved_argv[saved_argc++] = copy_str(rp.guest_path);
        saved_argv[saved_argc++] = saved_guest_path;
        saved_guest_path = copy_str(rp.guest_path);
        if (argv && argv[0]) {
            for (int i = 1; argv[i] && saved_argc < 254; ++i) {
                saved_argv[saved_argc++] = copy_str(argv[i]);
            }
        }
    } else {
        if (argv) {
            for (int i = 0; argv[i] && saved_argc < 254; ++i) {
                saved_argv[saved_argc++] = copy_str(argv[i]);
            }
        }
        if (saved_argc == 0) {
            saved_argv[saved_argc++] = saved_guest_path;
        }
    }

    if (envp) {
        for (int i = 0; envp[i] && saved_envc < 240; ++i) {
            if (s_strncmp(envp[i], "SMTRT_", 6) == 0) continue;
            if (s_strncmp(envp[i], "LD_", 3) == 0) continue;
            saved_envp[saved_envc++] = copy_str(envp[i]);
        }
    }

    // 3. Load new ELF (+ PT_INTERP) BEFORE unmapping old guest (if load fails, execve returns error cleanly).
    LoadedElf exe{};
    if (!load_elf64_raw(rp.host_path, exe)) {
        raw_sys2(SYS_munmap, scratch_addr, SCRATCH_SZ);
        res.err = -ENOEXEC;
        return res;
    }

    LoadedElf interp{};
    uintptr_t start_pc = exe.entry;
    if (exe.interp[0] != '\0') {
        ResolvedPath irp;
        if (!vfs_resolve(AT_FDCWD, exe.interp, true, irp) || irp.kind != VPATH_ROOTFS ||
            !load_elf64_raw(irp.host_path, interp)) {
            raw_sys2(SYS_munmap, static_cast<long>(exe.map_addr), static_cast<long>(exe.map_len));
            raw_sys2(SYS_munmap, scratch_addr, SCRATCH_SZ);
            res.err = -ENOENT;
            return res;
        }
        start_pc = interp.entry;
    }

    // 4. Use the process's real kernel [stack] VMA (which ART's pthread_getattr_np expects).
    //    SIGSYS runs on a separate sigaltstack, so reusing [stack] at g_real_stack_hi - 64 KiB
    //    during both initial startup and in-place execve is completely safe!
    find_real_stack_hi();
    uintptr_t sp = 0;
    uintptr_t fallback_stack_addr = 0;
    if (g_real_stack_hi != 0) {
        sp = g_real_stack_hi - 64 * 1024;
    } else {
        long stack_raw = raw_sys6(SYS_mmap, 0, GUEST_STACK_SIZE, PROT_READ | PROT_WRITE,
                                  MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (stack_raw < 0 && stack_raw > -4096) {
            raw_sys2(SYS_munmap, static_cast<long>(exe.map_addr), static_cast<long>(exe.map_len));
            if (interp.map_addr) {
                raw_sys2(SYS_munmap, static_cast<long>(interp.map_addr), static_cast<long>(interp.map_len));
            }
            raw_sys2(SYS_munmap, scratch_addr, SCRATCH_SZ);
            res.err = -ENOMEM;
            return res;
        }
        fallback_stack_addr = static_cast<uintptr_t>(stack_raw);
        sp = fallback_stack_addr + GUEST_STACK_SIZE;
    }

    // 5. Commit point! Close CLOEXEC fds, reset caught signal handlers (except SIGSYS),
    //    unmap previous guest image, and record the new mappings AFTER unmapping old ones!
    close_cloexec_fds();
    if (g_num_maps > 0) {
        struct KernelSigaction {
            uintptr_t handler;
            unsigned long flags;
            uintptr_t restorer;
            uint64_t mask;
        };
        KernelSigaction dfl{};
        dfl.handler = reinterpret_cast<uintptr_t>(SIG_DFL);
        for (int sig = 1; sig < 64; ++sig) {
            if (sig == SIGKILL || sig == SIGSTOP || sig == SIGSYS) continue;
            KernelSigaction old{};
            if (raw_sys4(SYS_rt_sigaction, sig, 0, reinterpret_cast<long>(&old), 8) == 0) {
                if (old.handler != reinterpret_cast<uintptr_t>(SIG_DFL) &&
                    old.handler != reinterpret_cast<uintptr_t>(SIG_IGN)) {
                    raw_sys4(SYS_rt_sigaction, sig, reinterpret_cast<long>(&dfl), 0, 8);
                }
            }
        }
    }
    unmap_previous_guest();
    s_strlcpy(g_current_exe, saved_guest_path, sizeof(g_current_exe));
    record_map(exe.map_addr, exe.map_len);
    if (interp.map_addr) record_map(interp.map_addr, interp.map_len);
    if (fallback_stack_addr) record_map(fallback_stack_addr, GUEST_STACK_SIZE);

    // Push 16 random bytes for AT_RANDOM.
    sp -= 16;
    uint8_t* rand_ptr = reinterpret_cast<uint8_t*>(sp);
    for (int i = 0; i < 16; ++i) rand_ptr[i] = static_cast<uint8_t>(0xA5 ^ (i * 37));

    // Push execfn.
    size_t exlen = s_strlen(saved_guest_path) + 1;
    sp -= exlen;
    char* execfn_ptr = reinterpret_cast<char*>(sp);
    s_memcpy(execfn_ptr, saved_guest_path, exlen);

    // Push argv strings.
    uintptr_t argv_ptrs[256];
    for (int i = saved_argc - 1; i >= 0; --i) {
        size_t l = s_strlen(saved_argv[i]) + 1;
        sp -= l;
        s_memcpy(reinterpret_cast<void*>(sp), saved_argv[i], l);
        argv_ptrs[i] = sp;
    }

    // Push envp strings + ensure required Android env vars exist.
    uintptr_t env_ptrs[256];
    int envc = 0;
    bool has_path = false, has_android_root = false, has_android_data = false;
    bool has_art = false, has_i18n = false, has_tz = false, has_storage = false;
    for (int i = 0; i < saved_envc && envc < 244; ++i) {
        const char* kv = saved_envp[i];
        if (s_strncmp(kv, "PATH=", 5) == 0) {
            // Only keep guest Android PATH (discard host Linux PATH).
            if (s_strncmp(kv, "PATH=/product/bin", 17) != 0 &&
                s_strncmp(kv, "PATH=/system/bin", 16) != 0) {
                continue;
            }
            has_path = true;
        }
        if (s_strncmp(kv, "ANDROID_ROOT=", 13) == 0) has_android_root = true;
        if (s_strncmp(kv, "ANDROID_DATA=", 13) == 0) has_android_data = true;
        if (s_strncmp(kv, "ANDROID_ART_ROOT=", 17) == 0) has_art = true;
        if (s_strncmp(kv, "ANDROID_I18N_ROOT=", 18) == 0) has_i18n = true;
        if (s_strncmp(kv, "ANDROID_TZDATA_ROOT=", 20) == 0) has_tz = true;
        if (s_strncmp(kv, "ANDROID_STORAGE=", 16) == 0) has_storage = true;
        size_t l = s_strlen(kv) + 1;
        sp -= l;
        s_memcpy(reinterpret_cast<void*>(sp), kv, l);
        env_ptrs[envc++] = sp;
    }
    auto add_env = [&](const char* kv) {
        if (envc >= 254) return;
        size_t l = s_strlen(kv) + 1;
        sp -= l;
        s_memcpy(reinterpret_cast<void*>(sp), kv, l);
        env_ptrs[envc++] = sp;
    };
    if (!has_path) add_env("PATH=/product/bin:/apex/com.android.runtime/bin:/apex/com.android.art/bin:/system_ext/bin:/system/bin:/system/xbin:/vendor/bin");
    if (!has_android_root) add_env("ANDROID_ROOT=/system");
    if (!has_android_data) add_env("ANDROID_DATA=/data");
    if (!has_storage) add_env("ANDROID_STORAGE=/storage");
    if (!has_art) add_env("ANDROID_ART_ROOT=/apex/com.android.art");
    if (!has_i18n) add_env("ANDROID_I18N_ROOT=/apex/com.android.i18n");
    if (!has_tz) add_env("ANDROID_TZDATA_ROOT=/apex/com.android.tzdata");

    // Done with scratch buffer.
    raw_sys2(SYS_munmap, scratch_addr, SCRATCH_SZ);

    ProcEntry* pe = proc_current();
    uint64_t uid = pe ? pe->uid : 0;
    uint64_t euid = pe ? pe->euid : 0;
    uint64_t gid = pe ? pe->gid : 0;
    uint64_t egid = pe ? pe->egid : 0;

    struct AuxEntry { uintptr_t type; uintptr_t val; };
    uintptr_t host_hwcap = static_cast<uintptr_t>(getauxval(AT_HWCAP));
    uintptr_t host_hwcap2 = loader_sanitize_hwcap2(static_cast<uintptr_t>(getauxval(AT_HWCAP2)));
    uintptr_t host_vdso = static_cast<uintptr_t>(getauxval(AT_SYSINFO_EHDR));
    AuxEntry auxv[] = {
        {AT_PHDR, exe.phdr},
        {AT_PHENT, exe.phent},
        {AT_PHNUM, exe.phnum},
        {AT_PAGESZ, host_page_size()},
        {AT_CLKTCK, 100},
        {AT_BASE, interp.base},
        {AT_FLAGS, 0},
        {AT_ENTRY, exe.entry},
        {AT_UID, uid},
        {AT_EUID, euid},
        {AT_GID, gid},
        {AT_EGID, egid},
        {AT_SECURE, 0},
        {AT_HWCAP, host_hwcap},
        {AT_HWCAP2, host_hwcap2},
        {AT_SYSINFO_EHDR, host_vdso},
        {AT_RANDOM, reinterpret_cast<uintptr_t>(rand_ptr)},
        {AT_EXECFN, reinterpret_cast<uintptr_t>(execfn_ptr)},
        {AT_NULL, 0},
    };
    size_t n_aux = sizeof(auxv) / sizeof(auxv[0]);
    size_t words = 1 + static_cast<size_t>(saved_argc) + 1 + static_cast<size_t>(envc) + 1 + n_aux * 2;
    sp &= ~static_cast<uintptr_t>(15);
    if (words % 2 == 1) sp -= 8;

    auto push_word = [&](uintptr_t w) {
        sp -= sizeof(uintptr_t);
        *reinterpret_cast<uintptr_t*>(sp) = w;
    };
    for (size_t i = n_aux; i > 0; --i) {
        push_word(auxv[i - 1].val);
        push_word(auxv[i - 1].type);
    }
    push_word(0);
    for (int i = envc - 1; i >= 0; --i) push_word(env_ptrs[i]);
    push_word(0);
    for (int i = saved_argc - 1; i >= 0; --i) push_word(argv_ptrs[i]);
    push_word(static_cast<uintptr_t>(saved_argc));

    res.ok = true;
    res.entry_pc = start_pc;
    res.entry_sp = sp;
    return res;
}

[[noreturn]] void loader_jump(uintptr_t entry_pc, uintptr_t entry_sp) {
#if defined(__x86_64__)
    asm volatile(
        "movq %0, %%rsp\n"
        "xorq %%rdx, %%rdx\n"
        "jmp *%1\n"
        :
        : "r"(entry_sp), "r"(entry_pc)
        : "rdx", "memory");
#elif defined(__aarch64__)
    asm volatile(
        "mov sp, %0\n"
        "mov x16, %1\n"
        "mov x0, #0\n"
        "br x16\n"
        :
        : "r"(entry_sp), "r"(entry_pc)
        : "x0", "x16", "memory");
#else
#error "Unsupported architecture"
#endif
    __builtin_unreachable();
}

}  // namespace smtrt
