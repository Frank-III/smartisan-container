#include "arena.h"
#include "binder.h"
#include "common.h"
#include "loader.h"
#include "props.h"
#include "seccomp.h"

#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <signal.h>
#include <sys/prctl.h>
#include <unistd.h>

namespace smtrt {
int run_container_init(const char* rootfs, uint32_t width, uint32_t height, uint32_t dpi,
                       const char* stage);
}

using namespace smtrt;

static uint32_t parse_env_runtime_flags() {
    auto env_bit = [](const char* name, uint32_t bit, bool def_on) -> uint32_t {
        const char* v = getenv(name);
        if (!v || !v[0]) return def_on ? bit : 0u;
        return (strcmp(v, "0") == 0) ? 0u : bit;
    };
    uint32_t f = 0;
    f |= env_bit("SMT_NOOP_PR_SET_VMA", SMT_FLAG_NOOP_PR_SET_VMA, true);
    f |= env_bit("SMT_NOOP_TAGGED_ADDR", SMT_FLAG_NOOP_TAGGED_ADDR, true);
    f |= env_bit("SMT_FASTPATH_ANON_MMAP", SMT_FLAG_FASTPATH_ANON_MMAP, true);
    f |= env_bit("SMT_THREAD_HELPERS", SMT_FLAG_THREAD_HELPERS, true);
    f |= env_bit("SMT_MFD_NOEXEC_SEAL", SMT_FLAG_MFD_NOEXEC_SEAL, true);
    f |= env_bit("SMT_GUARD_MADVISE", SMT_FLAG_GUARD_MADVISE, true);
    f |= env_bit("SMT_ANON_EXEC_LOADER", SMT_FLAG_ANON_EXEC_LOADER, true);
    return f;
}

static int start_guest(const char* guest_path, char* const guest_argv[], char* const envp[]) {
    char tbuf[384];
    char fbuf[160];
    format_runtime_flags(runtime_flags(), fbuf, sizeof(fbuf));
    snprintf(tbuf, sizeof(tbuf), "start_guest(%s): switches=[%s] about to proc_register_current + loader_exec_in_place",
             guest_path ? guest_path : "?", fbuf);
    trace_sync(tbuf);
    proc_register_current(0, 0, guest_path);
    ExecResult er = loader_exec_in_place(guest_path, guest_argv, envp);
    if (!er.ok) {
        snprintf(tbuf, sizeof(tbuf), "start_guest(%s): loader_exec_in_place FAILED err=%d",
                 guest_path ? guest_path : "?", er.err);
        trace_sync(tbuf);
        log_fmt("[smtrt] failed to load %s: %d\n", guest_path, er.err);
        return 127;
    }
    snprintf(tbuf, sizeof(tbuf), "start_guest(%s): about to seccomp_install", guest_path ? guest_path : "?");
    trace_sync(tbuf);
    if (!seccomp_install()) {
        trace_sync("start_guest: seccomp_install FAILED");
        log_fmt("[smtrt] seccomp_install failed\n");
        return 125;
    }
    dbg_fmt("[smtrt] entering %s (pc=%p sp=%p)\n", guest_path,
            reinterpret_cast<void*>(er.entry_pc), reinterpret_cast<void*>(er.entry_sp));
    snprintf(tbuf, sizeof(tbuf), "start_guest(%s): about to loader_jump", guest_path ? guest_path : "?");
    trace_sync(tbuf);
    loader_jump(er.entry_pc, er.entry_sp);
}

int main(int argc, char** argv, char** envp) {
    if (const char* v = getenv(ENV_VERBOSE)) {
        log_set_verbose(strcmp(v, "1") == 0);
    }
    if (const char* tf = getenv("SMT_TRACE_FILE")) {
        trace_init(tf);
    }

    // Mode 1: Internal re-exec spawned by smt-init (before seccomp is active).
    if (argc >= 3 && (strcmp(argv[1], "--exec") == 0 ||
                      strcmp(argv[1], "--probe-load") == 0 ||
                      strcmp(argv[1], "--probe-seccomp") == 0)) {
        const char* mode = argv[1];
        const char* afd_s = getenv(ENV_ARENA_FD);
        const char* bfd_s = getenv(ENV_BPOOL_FD);
        if (!afd_s || !bfd_s) {
            log_fmt("[smtrt] %s missing arena env vars\n", mode);
            return 1;
        }
        trace_sync("child: about to arena_attach");
        if (!arena_attach(atoi(afd_s), atoi(bfd_s))) return 1;
        trace_sync("child: arena_attach OK");
        const char* guest_path = argv[2];
        char* fallback_argv[2] = {const_cast<char*>(guest_path), nullptr};
        char** g_argv = (argc > 3) ? (argv + 3) : fallback_argv;

        if (strcmp(mode, "--probe-load") == 0) {
            log_fmt("[probe] 1b: arena_attach ok, calling loader_exec_in_place(%s)\n", guest_path);
            trace_sync("1b: about to proc_register_current + loader_exec_in_place");
            usleep(50000);
            proc_register_current(0, 0);
            ExecResult er = loader_exec_in_place(guest_path, g_argv, envp);
            trace_sync(er.ok ? "1b: loader_exec_in_place OK" : "1b: loader_exec_in_place FAILED");
            log_fmt("[probe] 1b: loader_exec_in_place ok=%d err=%d pc=%p sp=%p\n",
                    er.ok ? 1 : 0, er.err,
                    reinterpret_cast<void*>(er.entry_pc),
                    reinterpret_cast<void*>(er.entry_sp));
            return er.ok ? 0 : 127;
        }
        if (strcmp(mode, "--probe-seccomp") == 0) {
            log_fmt("[probe] 1c: calling proc_register_current\n");
            trace_sync("1c: about to proc_register_current");
            proc_register_current(0, 0);
            log_fmt("[probe] 1c: calling seccomp_install()\n");
            trace_sync("1c: about to seccomp_install");
            usleep(50000);
            if (!seccomp_install()) {
                trace_sync("1c: seccomp_install FAILED");
                log_fmt("[probe] 1c: seccomp_install FAILED\n");
                return 125;
            }
            log_fmt("[probe] 1c: seccomp_install OK, triggering 1 trapped getuid()\n");
            trace_sync("1c: seccomp_install OK; about to call trapped getuid()");
            usleep(50000);
            uid_t u = getuid();
            trace_sync("1c: trapped getuid() returned -> SECCOMP_OK");
            log_fmt("[probe] 1c: trapped getuid() returned %u -> SECCOMP_OK\n", u);
            return 0;
        }
        return start_guest(guest_path, g_argv, envp);
    }

    // Mode 2: Top-level CLI invocation:
    //   smtrt --rootfs <dir> [--lower <dir>] [--size WxH] [--dpi D] [--verbose] --run <exe> [args...]
    //   smtrt --rootfs <dir> [--lower <dir>] [--size WxH] [--dpi D] [--verbose] --init
    const char* rootfs = nullptr;
    const char* lower_rootfs = nullptr;
    const char* stage = "display";
    bool mode_init = false;
    int run_idx = -1;
    uint32_t width = 1080, height = 2340, dpi = 400;
    uint32_t max_procs = 28;
    uint32_t max_rss_mb = 2048;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--rootfs") == 0 && i + 1 < argc) {
            rootfs = argv[++i];
        } else if (strcmp(argv[i], "--lower") == 0 && i + 1 < argc) {
            lower_rootfs = argv[++i];
        } else if (strcmp(argv[i], "--size") == 0 && i + 1 < argc) {
            sscanf(argv[++i], "%ux%u", &width, &height);
        } else if (strcmp(argv[i], "--dpi") == 0 && i + 1 < argc) {
            dpi = static_cast<uint32_t>(atoi(argv[++i]));
        } else if (strcmp(argv[i], "--stage") == 0 && i + 1 < argc) {
            stage = argv[++i];
        } else if (strcmp(argv[i], "--max-procs") == 0 && i + 1 < argc) {
            max_procs = static_cast<uint32_t>(atoi(argv[++i]));
        } else if (strcmp(argv[i], "--max-rss-mb") == 0 && i + 1 < argc) {
            max_rss_mb = static_cast<uint32_t>(atoi(argv[++i]));
        } else if (strcmp(argv[i], "--verbose") == 0) {
            log_set_verbose(true);
        } else if (strcmp(argv[i], "--init") == 0) {
            mode_init = true;
        } else if (strcmp(argv[i], "--run") == 0 && i + 1 < argc) {
            run_idx = i + 1;
            break;
        }
    }

    if (!rootfs || (!mode_init && run_idx < 0)) {
        log_fmt("Usage:\n"
                "  smtrt --rootfs <dir> [--lower <dir>] [--size WxH] [--dpi D] [--verbose] --run <exe> [args...]\n"
                "  smtrt --rootfs <dir> [--lower <dir>] [--size WxH] [--dpi D] [--stage runtime|services|display] [--max-procs N] [--max-rss-mb M] --init\n");
        return 2;
    }

    // Isolate the entire container in its own process group and bind its lifetime to our parent.
    uint32_t rflags = parse_env_runtime_flags();
    {
        char fbuf[160], tbuf[320];
        format_runtime_flags(rflags, fbuf, sizeof(fbuf));
        snprintf(tbuf, sizeof(tbuf), "main: stage=%s switches=[%s] about to setpgid + PR_SET_PDEATHSIG",
                 stage ? stage : "?", fbuf);
        trace_sync(tbuf);
    }
    setpgid(0, 0);
    prctl(PR_SET_PDEATHSIG, SIGKILL);

    char abs_rootfs[PATH_MAX];
    if (!realpath(rootfs, abs_rootfs)) {
        log_fmt("[smtrt] invalid rootfs %s: %d\n", rootfs, errno);
        return 1;
    }
    char abs_lower[PATH_MAX] = {};
    if (lower_rootfs && !realpath(lower_rootfs, abs_lower)) {
        log_fmt("[smtrt] invalid lower rootfs %s: %d\n", lower_rootfs, errno);
        return 1;
    }
    char self_exe[PATH_MAX];
    ssize_t slen = readlink("/proc/self/exe", self_exe, sizeof(self_exe) - 1);
    if (slen <= 0) {
        log_fmt("[smtrt] readlink /proc/self/exe failed\n");
        return 1;
    }
    self_exe[slen] = '\0';

    trace_sync("main: about to arena_create");
    if (!arena_create(abs_rootfs, abs_lower, self_exe, width, height, dpi, rflags)) return 1;
    if (rt().arena) {
        rt().arena->max_guest_procs = max_procs;
        rt().arena->boot_proc_cap = (max_procs > 0 && max_procs < 24) ? max_procs : 24;
        rt().arena->max_rss_mb = max_rss_mb;
        rt().arena->init_pgid = static_cast<int32_t>(getpid());
    }
    // Skip props/fdrelay daemons for minimal rootfs-free probes (1a..1d, l1, l3a, l3b).
    bool is_minimal_probe = (mode_init && stage &&
                             (strcmp(stage, "1a-dirs") == 0 || strcmp(stage, "1b-load") == 0 ||
                              strcmp(stage, "1c-seccomp") == 0 || strcmp(stage, "1d-jump") == 0 ||
                              strcmp(stage, "l1-static") == 0 || strcmp(stage, "l3a-noreserve") == 0 ||
                              strcmp(stage, "l3b-file-exec") == 0));
    if (!is_minimal_probe) {
        trace_sync("main: about to props_init_rootfs");
        if (!props_init_rootfs(abs_rootfs, abs_lower, width, height, dpi)) {
            log_fmt("[smtrt] warning: props_init_rootfs failed\n");
        }
        trace_sync("main: about to binder_start_fd_relay");
        binder_start_fd_relay();
        trace_sync("main: about to props_start_service");
        props_start_service();
    } else {
        trace_sync("main: minimal rootfs-free probe, skipping props/fdrelay daemons");
    }

    if (mode_init) {
        trace_sync("main: about to run_container_init");
        return run_container_init(abs_rootfs, width, height, dpi, stage);
    }

    return start_guest(argv[run_idx], argv + run_idx, envp);
}
