#include "seccomp.h"
#include "arena.h"
#include "common.h"
#include "loader.h"
#include "sys.h"

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <fcntl.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <ucontext.h>

namespace smtrt {

static void sigsys_handler(int /*sig*/, siginfo_t* info, void* uctx_void) {
    auto* uc = static_cast<ucontext_t*>(uctx_void);
    long nr = 0;
    long a0 = 0, a1 = 0, a2 = 0, a3 = 0, a4 = 0, a5 = 0;
    ExecRedirect redirect{};

#if defined(__x86_64__)
    auto& gregs = uc->uc_mcontext.gregs;
    uintptr_t trap_pc = static_cast<uintptr_t>(gregs[REG_RIP]);
    uintptr_t tramp_lo = reinterpret_cast<uintptr_t>(smtrt_raw_syscall_begin);
    uintptr_t tramp_hi = reinterpret_cast<uintptr_t>(smtrt_raw_syscall_end);
    // Guard against recursion if Android's outer app seccomp filter traps our raw host syscall!
    if (trap_pc >= tramp_lo && trap_pc <= tramp_hi + 8) {
        gregs[REG_RAX] = -EPERM;
        return;
    }
    nr = gregs[REG_RAX];
    a0 = gregs[REG_RDI];
    a1 = gregs[REG_RSI];
    a2 = gregs[REG_RDX];
    a3 = gregs[REG_R10];
    a4 = gregs[REG_R8];
    a5 = gregs[REG_R9];
    long ret = sys_dispatch(nr, a0, a1, a2, a3, a4, a5, redirect, uctx_void);
    if (redirect.active) {
        gregs[REG_RIP] = static_cast<greg_t>(redirect.pc);
        gregs[REG_RSP] = static_cast<greg_t>(redirect.sp);
        gregs[REG_RDX] = 0;
        gregs[REG_RAX] = 0;
        gregs[REG_RDI] = 0;
        gregs[REG_RSI] = 0;
    } else {
        gregs[REG_RAX] = ret;
    }
#elif defined(__aarch64__)
    auto& regs = uc->uc_mcontext.regs;
    uintptr_t trap_pc = static_cast<uintptr_t>(uc->uc_mcontext.pc);
    uintptr_t tramp_lo = reinterpret_cast<uintptr_t>(smtrt_raw_syscall_begin);
    uintptr_t tramp_hi = reinterpret_cast<uintptr_t>(smtrt_raw_syscall_end);
    // Guard against recursion if Android's outer app seccomp filter traps our raw host syscall!
    if (trap_pc >= tramp_lo && trap_pc <= tramp_hi + 8) {
        regs[0] = static_cast<uint64_t>(-EPERM);
        return;
    }
    nr = static_cast<long>(regs[8]);
    a0 = static_cast<long>(regs[0]);
    a1 = static_cast<long>(regs[1]);
    a2 = static_cast<long>(regs[2]);
    a3 = static_cast<long>(regs[3]);
    a4 = static_cast<long>(regs[4]);
    a5 = static_cast<long>(regs[5]);
    long ret = sys_dispatch(nr, a0, a1, a2, a3, a4, a5, redirect, uctx_void);
    if (redirect.active) {
        uc->uc_mcontext.pc = static_cast<uint64_t>(redirect.pc);
        uc->uc_mcontext.sp = static_cast<uint64_t>(redirect.sp);
        regs[0] = 0;
    } else {
        regs[0] = static_cast<uint64_t>(ret);
    }
#else
#error "Unsupported architecture"
#endif
    (void)info;
}

static bool g_debug_crash = false;

static void debug_crash_handler(int sig, siginfo_t* info, void* uctx_void) {
    auto* uc = static_cast<ucontext_t*>(uctx_void);
    uintptr_t pc = 0, sp = 0, lr = 0;
#if defined(__aarch64__)
    pc = static_cast<uintptr_t>(uc->uc_mcontext.pc);
    sp = static_cast<uintptr_t>(uc->uc_mcontext.sp);
    lr = static_cast<uintptr_t>(uc->uc_mcontext.regs[30]);
#endif
    log_fmt("[SMT-CRASH] pid=%ld sig=%d code=%d addr=0x%lx pc=0x%lx lr=0x%lx sp=0x%lx exe=%s\n",
            raw_sys0(SYS_getpid), sig, info ? info->si_code : -1,
            info ? reinterpret_cast<unsigned long>(info->si_addr) : 0UL,
            static_cast<unsigned long>(pc), static_cast<unsigned long>(lr),
            static_cast<unsigned long>(sp), loader_current_exe());
    // Also dump matching /proc/self/maps lines around pc/addr to stderr!
    long mfd = raw_sys4(SYS_openat, AT_FDCWD, reinterpret_cast<long>("/proc/self/maps"), O_RDONLY, 0);
    if (mfd >= 0) {
        char mbuf[2048];
        long n = raw_sys3(SYS_read, mfd, reinterpret_cast<long>(mbuf), sizeof(mbuf) - 1);
        if (n > 0) {
            mbuf[n] = '\0';
            log_fmt("[SMT-MAPS]\n%s\n", mbuf);
        }
        raw_sys1(SYS_close, mfd);
    }
    raw_sys1(SYS_exit_group, 128 + sig);
}

bool seccomp_debug_crash_enabled() { return g_debug_crash; }

bool seccomp_install() {
    trace_sync("seccomp: about to mmap+sigaltstack");
    // Dedicated 64 KiB altstack so in-place execve can safely unmap the old guest stack!
    constexpr size_t ALTSTACK_SZ = 64 * 1024;
    void* alt_mem = mmap(nullptr, ALTSTACK_SZ, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (alt_mem == MAP_FAILED) {
        log_fmt("[smtrt] mmap(altstack) failed: %d\n", errno);
        return false;
    }
    stack_t ss{};
    ss.ss_sp = alt_mem;
    ss.ss_size = ALTSTACK_SZ;
    ss.ss_flags = 0;
    if (sigaltstack(&ss, nullptr) != 0) {
        log_fmt("[smtrt] sigaltstack failed: %d\n", errno);
        return false;
    }

    trace_sync("seccomp: about to sigaction(SIGSYS)");
    struct sigaction sa{};
    sa.sa_sigaction = sigsys_handler;
    sa.sa_flags = SA_SIGINFO | SA_NODEFER | SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    if (sigaction(SIGSYS, &sa, nullptr) != 0) {
        log_fmt("[smtrt] sigaction(SIGSYS) failed: %d\n", errno);
        return false;
    }
    if (getenv("SMT_DEBUG_CRASH") != nullptr && getenv("SMT_DEBUG_CRASH")[0] == '1') {
        g_debug_crash = true;
        struct sigaction csa{};
        csa.sa_sigaction = debug_crash_handler;
        csa.sa_flags = SA_SIGINFO | SA_ONSTACK;
        sigemptyset(&csa.sa_mask);
        sigaction(SIGSEGV, &csa, nullptr);
        sigaction(SIGILL, &csa, nullptr);
        sigaction(SIGBUS, &csa, nullptr);
        sigaction(SIGABRT, &csa, nullptr);
    }

    trace_sync("seccomp: about to prctl(PR_SET_NO_NEW_PRIVS)");
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) {
        log_fmt("[smtrt] prctl(NO_NEW_PRIVS) failed: %d\n", errno);
        return false;
    }

    // Build BPF program:
    //   1. Check instruction_pointer: if within [trampoline_lo, trampoline_hi], ALLOW.
    //      Note: Linux stores the IP right AFTER the syscall instruction in seccomp_data.instruction_pointer.
    //   2. Check syscall nr against intercepted list -> SECCOMP_RET_TRAP.
    //   3. Default -> SECCOMP_RET_ALLOW (0 ns overhead for fast/safe syscalls!).
    uintptr_t ip_lo = reinterpret_cast<uintptr_t>(smtrt_raw_syscall_begin);
    uintptr_t ip_hi = reinterpret_cast<uintptr_t>(smtrt_raw_syscall_end);
    uint32_t lo_hi32 = static_cast<uint32_t>(ip_lo >> 32);
    uint32_t lo_lo32 = static_cast<uint32_t>(ip_lo & 0xffffffffu);
    uint32_t hi_lo32 = static_cast<uint32_t>(ip_hi & 0xffffffffu);

    // Syscalls to trap and virtualize.
    static const uint32_t trapped[] = {
        SYS_openat,
#ifdef SYS_openat2
        SYS_openat2,
#endif
#ifdef SYS_clone3
        SYS_clone3,
#endif
        SYS_faccessat,
#ifdef SYS_faccessat2
        SYS_faccessat2,
#endif
        SYS_newfstatat,
#ifdef SYS_statx
        SYS_statx,
#endif
        SYS_readlinkat,
        SYS_mkdirat,
        SYS_unlinkat,
        SYS_renameat,
#ifdef SYS_renameat2
        SYS_renameat2,
#endif
        SYS_symlinkat,
        SYS_linkat,
        SYS_fchmodat,
        SYS_fchownat,
        SYS_fchown,
        SYS_utimensat,
        SYS_chdir,
        SYS_getcwd,
        SYS_execve,
#ifdef SYS_execveat
        SYS_execveat,
#endif
        SYS_exit_group,
#if defined(__x86_64__)
        SYS_vfork,
#endif
        SYS_ioctl,
        SYS_close,
        SYS_dup,
        SYS_dup3,
        SYS_fcntl,
        SYS_read,
        SYS_write,
        SYS_fstat,
        SYS_statfs,
        SYS_fstatfs,
        SYS_bind,
        SYS_connect,
        SYS_getsockname,
        SYS_getpeername,
        SYS_getuid,
        SYS_geteuid,
        SYS_getgid,
        SYS_getegid,
        SYS_getresuid,
        SYS_getresgid,
        SYS_getgroups,
        SYS_setuid,
        SYS_setgid,
        SYS_setresuid,
        SYS_setresgid,
        SYS_setreuid,
        SYS_setregid,
        SYS_setgroups,
        SYS_capget,
        SYS_capset,
        SYS_mount,
        SYS_umount2,
        SYS_chroot,
        SYS_unshare,
        SYS_setns,
        SYS_prctl,
        SYS_sethostname,
        SYS_setdomainname,
        SYS_reboot,
        SYS_setpriority,
        SYS_sched_setscheduler,
        SYS_sched_setparam,
        SYS_sched_setattr,
        SYS_ioprio_set,
        SYS_kill,
        SYS_tgkill,
        SYS_rt_sigaction,
        SYS_rt_sigprocmask,
        SYS_sigaltstack,
        SYS_uname,
        SYS_setxattr,
        SYS_lsetxattr,
        SYS_fsetxattr,
        SYS_getxattr,
        SYS_lgetxattr,
        SYS_fgetxattr,
        SYS_removexattr,
        SYS_lremovexattr,
        SYS_fremovexattr,
        SYS_bpf,
        SYS_timerfd_create,
        SYS_inotify_add_watch,
        SYS_socket,
        SYS_getsockopt,
        SYS_setsockopt,
        SYS_sendto,
        SYS_recvfrom,
        SYS_sendmsg,
        SYS_recvmsg,
#if defined(__x86_64__)
        SYS_open,
        SYS_stat,
        SYS_lstat,
        SYS_access,
        SYS_readlink,
        SYS_mkdir,
        SYS_rmdir,
        SYS_unlink,
        SYS_rename,
        SYS_symlink,
        SYS_link,
        SYS_chmod,
        SYS_chown,
        SYS_lchown,
        SYS_dup2,
#endif
    };

    struct sock_filter prog[256];
    uint16_t n = 0;
    auto emit = [&](uint16_t code, uint8_t jt, uint8_t jf, uint32_t k) {
        prog[n++] = sock_filter{code, jt, jf, k};
    };

    // Little-endian 64-bit IP check:
    //   off_lo = offsetof(seccomp_data, instruction_pointer)
    //   off_hi = off_lo + 4
    uint32_t ip_off_lo = offsetof(struct seccomp_data, instruction_pointer);
    uint32_t ip_off_hi = ip_off_lo + 4;

    // Load IP high 32 bits; if != lo_hi32, jump over trampoline allow (+4 -> idx 6)
    emit(BPF_LD | BPF_W | BPF_ABS, 0, 0, ip_off_hi);
    emit(BPF_JMP | BPF_JEQ | BPF_K, 0, 4, lo_hi32);
    // Load IP low 32 bits; if < lo_lo32 -> jump over trampoline allow (+2 -> idx 6)
    emit(BPF_LD | BPF_W | BPF_ABS, 0, 0, ip_off_lo);
    emit(BPF_JMP | BPF_JGE | BPF_K, 0, 2, lo_lo32);
    // If > hi_lo32 -> jump over ALLOW (+1 -> idx 6), else ALLOW (idx 5)
    emit(BPF_JMP | BPF_JGT | BPF_K, 1, 0, hi_lo32);
    emit(BPF_RET | BPF_K, 0, 0, SECCOMP_RET_ALLOW);

    // Load syscall number.
    emit(BPF_LD | BPF_W | BPF_ABS, 0, 0, offsetof(struct seccomp_data, nr));

    // Special-case SYS_clone: trap all process creation (!CLONE_THREAD) to enforce
    // max_guest_procs, PR_SET_PDEATHSIG cascade, and CLONE_VM->fork conversion.
    // Thread creation (CLONE_THREAD) executes natively in kernel so child_stack stays intact!
    emit(BPF_JMP | BPF_JEQ | BPF_K, 0, 4, SYS_clone);
    emit(BPF_LD | BPF_W | BPF_ABS, 0, 0, offsetof(struct seccomp_data, args[0]));
    emit(BPF_JMP | BPF_JSET | BPF_K, 1, 0, 0x00010000u);  // CLONE_THREAD -> ALLOW
    emit(BPF_RET | BPF_K, 0, 0, SECCOMP_RET_TRAP);        // !CLONE_THREAD -> TRAP
    emit(BPF_RET | BPF_K, 0, 0, SECCOMP_RET_ALLOW);

    // Switchable SYS_madvise handling: trap advisory MADV_DONTNEED (4) so sys.cc
    // can handle file-backed VMA hints safely in user space.
    bool guard_madvise = (runtime_flags() & SMT_FLAG_GUARD_MADVISE) != 0;
    if (guard_madvise) {
        emit(BPF_JMP | BPF_JEQ | BPF_K, 0, 4, SYS_madvise);
        emit(BPF_LD | BPF_W | BPF_ABS, 0, 0, offsetof(struct seccomp_data, args[2]));
        emit(BPF_JMP | BPF_JEQ | BPF_K, 0, 1, MADV_DONTNEED);
        emit(BPF_RET | BPF_K, 0, 0, SECCOMP_RET_TRAP);        // MADV_DONTNEED -> TRAP
        emit(BPF_RET | BPF_K, 0, 0, SECCOMP_RET_ALLOW);       // other advice -> ALLOW
    }

    // Switchable SYS_mmap handling:
    //   SMT_FLAG_FASTPATH_ANON_MMAP=1: fast-path anonymous mappings (fd == -1) natively in kernel.
    //   SMT_FLAG_FASTPATH_ANON_MMAP=0: trap ALL SYS_mmap into SIGSYS (v5 behavior for A/B isolation).
    bool fastpath_anon_mmap = (runtime_flags() & SMT_FLAG_FASTPATH_ANON_MMAP) != 0;
    if (fastpath_anon_mmap) {
        emit(BPF_JMP | BPF_JEQ | BPF_K, 0, 4, SYS_mmap);
        emit(BPF_LD | BPF_W | BPF_ABS, 0, 0, offsetof(struct seccomp_data, args[4]));
        emit(BPF_JMP | BPF_JEQ | BPF_K, 1, 0, 0xffffffffu);   // fd == -1 -> ALLOW
        emit(BPF_RET | BPF_K, 0, 0, SECCOMP_RET_TRAP);        // fd >= 0 -> TRAP
        emit(BPF_RET | BPF_K, 0, 0, SECCOMP_RET_ALLOW);
    } else {
        emit(BPF_JMP | BPF_JEQ | BPF_K, 0, 1, SYS_mmap);
        emit(BPF_RET | BPF_K, 0, 0, SECCOMP_RET_TRAP);
    }

    constexpr uint16_t num_trapped = static_cast<uint16_t>(sizeof(trapped) / sizeof(trapped[0]));
    for (uint16_t i = 0; i < num_trapped; ++i) {
        uint16_t remaining = num_trapped - 1 - i;
        // If match: jump over remaining checks + ALLOW to TRAP (offset = remaining + 1)
        emit(BPF_JMP | BPF_JEQ | BPF_K, static_cast<uint8_t>(remaining + 1), 0, trapped[i]);
    }
    emit(BPF_RET | BPF_K, 0, 0, SECCOMP_RET_ALLOW);
    emit(BPF_RET | BPF_K, 0, 0, SECCOMP_RET_TRAP);

    struct sock_fprog fprog{n, prog};
    dbg_fmt("[seccomp] installing BPF filter (%u insns, tramp=%p..%p)\n",
            n, reinterpret_cast<void*>(ip_lo), reinterpret_cast<void*>(ip_hi));
    {
        char tbuf[160];
        snprintf(tbuf, sizeof(tbuf),
                 "seccomp: about to prctl(PR_SET_SECCOMP, anon_mmap_fp=%d madvise_guard=%d)",
                 fastpath_anon_mmap ? 1 : 0, guard_madvise ? 1 : 0);
        trace_sync(tbuf);
    }
    long r = raw_sys3(SYS_prctl, PR_SET_SECCOMP, SECCOMP_MODE_FILTER,
                      reinterpret_cast<long>(&fprog));
    if (r < 0) {
        trace_sync("seccomp: prctl(SECCOMP_MODE_FILTER) FAILED");
        log_fmt("[smtrt] prctl(SECCOMP_MODE_FILTER) failed: %ld\n", r);
        return false;
    }
    trace_sync("seccomp: prctl(SECCOMP_MODE_FILTER) OK");
    return true;
}

}  // namespace smtrt
