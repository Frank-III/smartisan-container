#include "arena.h"
#include "binder.h"
#include "common.h"
#include "sys.h"
#include "vfs.h"

#include <arpa/inet.h>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <string>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace smtrt {

struct ExtraSocket {
    std::string env_name;
    std::string guest_path;
    int type;
};

static int create_inherited_unix_socket(const char* guest_path, int sock_type) {
    int fd = socket(AF_UNIX, sock_type, 0);
    if (fd < 0) {
        log_fmt("[smt-init] socket(%s) failed: %d\n", guest_path, errno);
        return -1;
    }
    struct sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    size_t alen = vfs_translate_unix_sock(guest_path, addr.sun_path, sizeof(addr.sun_path));
    if (alen == 0) {
        close(fd);
        return -1;
    }
    socklen_t slen = static_cast<socklen_t>(offsetof(struct sockaddr_un, sun_path) + alen);
    if (bind(fd, reinterpret_cast<struct sockaddr*>(&addr), slen) < 0) {
        log_fmt("[smt-init] bind(%s) failed: %d\n", guest_path, errno);
        close(fd);
        return -1;
    }
    if (sock_type == SOCK_STREAM) {
        listen(fd, 16);
    }
    fcntl(fd, F_SETFD, 0);  // Inheritable across execve.
    return fd;
}

static int decode_exit_code(int st) {
    if (st < 0) return 127;
    if (WIFEXITED(st)) return WEXITSTATUS(st);
    if (WIFSIGNALED(st)) return 128 + WTERMSIG(st);
    return 1;
}

static void format_wait_status(int st, char* out, size_t cap) {
    if (st < 0) {
        snprintf(out, cap, "status=-1 (spawn_failed)");
    } else if (WIFEXITED(st)) {
        snprintf(out, cap, "status=0x%x (exit=%d sig=0)", st, WEXITSTATUS(st));
    } else if (WIFSIGNALED(st)) {
        snprintf(out, cap, "status=0x%x (exit=-1 sig=%d)", st, WTERMSIG(st));
    } else {
        snprintf(out, cap, "status=0x%x (other)", st);
    }
}

static pid_t spawn_smtrt_mode(const char* mode, const char* guest_path, const char* const args[],
                              const std::vector<std::string>& extra_env = {},
                              const std::vector<ExtraSocket>& extra_socks = {},
                              bool devnull_stdio = false,
                              bool provide_kmsg_fd = false) {
    int32_t caller = static_cast<int32_t>(getpid());
    if (!proc_enforce_cap_before_fork(caller, binder_cleanup_dead_pid, nullptr, true)) {
        log_fmt("[smt-init] spawn_smtrt_mode(%s) denied by hard proc cap\n", guest_path ? guest_path : "?");
        return -1;
    }
    pid_t pid = fork();
    if (pid < 0) {
        proc_finish_fork(caller, 0, 0, 0, guest_path, false);
        return -1;
    }
    if (pid > 0) {
        proc_finish_fork(caller, static_cast<int32_t>(pid), 0, 0, guest_path, false);
        return pid;
    }
    prctl(PR_SET_PDEATHSIG, SIGKILL);

    std::vector<std::string> env_strs;
    char buf[256];
    snprintf(buf, sizeof(buf), "%s=%d", ENV_ARENA_FD, rt().arena_fd);
    env_strs.emplace_back(buf);
    snprintf(buf, sizeof(buf), "%s=%d", ENV_BPOOL_FD, rt().bpool_fd);
    env_strs.emplace_back(buf);
    snprintf(buf, sizeof(buf), "%s=%d", ENV_VERBOSE, log_is_verbose() ? 1 : 0);
    env_strs.emplace_back(buf);
    if (const char* lb = getenv("SMT_LOG_BINDER")) {
        snprintf(buf, sizeof(buf), "SMT_LOG_BINDER=%s", lb);
        env_strs.emplace_back(buf);
    }
    if (const char* fb = getenv("SMT_FB_FILE")) {
        snprintf(buf, sizeof(buf), "SMT_FB_FILE=%s", fb);
        env_strs.emplace_back(buf);
    }
    if (const char* dc = getenv("SMT_HWC_DEVICE_COMP")) {
        snprintf(buf, sizeof(buf), "SMT_HWC_DEVICE_COMP=%s", dc);
        env_strs.emplace_back(buf);
    }
    if (const char* tf = getenv("SMT_TRACE_FILE")) {
        snprintf(buf, sizeof(buf), "SMT_TRACE_FILE=%s", tf);
        env_strs.emplace_back(buf);
    }
    if (const char* dc = getenv("SMT_DEBUG_CRASH")) {
        snprintf(buf, sizeof(buf), "SMT_DEBUG_CRASH=%s", dc);
        env_strs.emplace_back(buf);
    }
    const char* disp_env = getenv("SMT_DISPLAY_SOCK");
    snprintf(buf, sizeof(buf), "SMT_DISPLAY_SOCK=%s",
             (disp_env && disp_env[0]) ? disp_env : "smartisan_display_bridge");
    env_strs.emplace_back(buf);

    env_strs.emplace_back(
        "PATH=/product/bin:/apex/com.android.runtime/bin:/apex/com.android.art/bin:"
        "/system_ext/bin:/system/bin:/vendor/bin");
    env_strs.emplace_back("ANDROID_ROOT=/system");
    env_strs.emplace_back("ANDROID_DATA=/data");
    env_strs.emplace_back("ANDROID_STORAGE=/storage");
    env_strs.emplace_back("ANDROID_ART_ROOT=/apex/com.android.art");
    env_strs.emplace_back("ANDROID_I18N_ROOT=/apex/com.android.i18n");
    env_strs.emplace_back("ANDROID_TZDATA_ROOT=/apex/com.android.tzdata");
    env_strs.emplace_back("ANDROID_BOOTLOGO=1");
    env_strs.emplace_back("EXTERNAL_STORAGE=/sdcard");
    env_strs.emplace_back("ASEC_MOUNTPOINT=/mnt/asec");

    for (const auto& kv : extra_env) env_strs.push_back(kv);

    if (devnull_stdio) {
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) {
            dup2(dn, 0);
            dup2(dn, 1);
            dup2(dn, 2);
            if (dn > 2) close(dn);
        }
    }

    // Close any leaked parent FDs (e.g. host directories/files) before creating inherited sockets,
    // keeping only stdio (0..2), arena_fd, and bpool_fd.
    for (int fd = 3; fd < 1024; ++fd) {
        if (fd == rt().arena_fd || fd == rt().bpool_fd) continue;
        close(fd);
    }

    for (const auto& s : extra_socks) {
        int sfd = create_inherited_unix_socket(s.guest_path.c_str(), s.type);
        if (sfd >= 0) {
            snprintf(buf, sizeof(buf), "%s=%d", s.env_name.c_str(), sfd);
            env_strs.emplace_back(buf);
        }
    }

    if (provide_kmsg_fd) {
        int kfd = open("/dev/null", O_WRONLY);
        if (kfd >= 0) {
            fcntl(kfd, F_SETFD, 0);  // Inheritable across execve (matches init `file /dev/kmsg w`)
            snprintf(buf, sizeof(buf), "ANDROID_FILE__dev_kmsg=%d", kfd);
            env_strs.emplace_back(buf);
        }
    }

    const char* argv[64];
    int n = 0;
    argv[n++] = rt().arena->self_exe;
    argv[n++] = mode;
    argv[n++] = guest_path;
    argv[n++] = guest_path;
    if (args) {
        for (int i = 0; args[i] && n + 1 < 64; ++i) argv[n++] = args[i];
    }
    argv[n] = nullptr;

    std::vector<char*> envp;
    for (auto& s : env_strs) envp.push_back(const_cast<char*>(s.c_str()));
    envp.push_back(nullptr);

    fcntl(rt().arena_fd, F_SETFD, 0);
    fcntl(rt().bpool_fd, F_SETFD, 0);
    execve(rt().arena->self_exe, const_cast<char* const*>(argv), envp.data());
    _exit(127);
}

static pid_t spawn_guest(const char* guest_path, const char* const args[],
                         const std::vector<std::string>& extra_env = {},
                         const std::vector<ExtraSocket>& extra_socks = {},
                         bool devnull_stdio = false,
                         bool provide_kmsg_fd = false) {
    return spawn_smtrt_mode("--exec", guest_path, args, extra_env, extra_socks, devnull_stdio, provide_kmsg_fd);
}

static void ensure_dir(const char* rootfs, const char* rel) {
    char p[1024];
    snprintf(p, sizeof(p), "%s%s", rootfs, rel);
    mkdir(p, 0775);
}

static void ensure_symlink(const char* rootfs, const char* rel, const char* target) {
    char p[1024];
    snprintf(p, sizeof(p), "%s%s", rootfs, rel);
    struct stat st{};
    if (lstat(p, &st) != 0) {
        symlink(target, p);
    }
}

static int wait_child_with_timeout(pid_t pid, int timeout_sec) {
    int st = 0;
    for (int i = 0; i < timeout_sec * 10; ++i) {
        pid_t w = waitpid(pid, &st, WNOHANG);
        if (w == pid) {
            proc_unregister_pid(static_cast<int32_t>(pid));
            return st;
        }
        if (w < 0 && errno != EINTR) return -1;
        usleep(100000);
    }
    log_fmt("[smt-init] TIMEOUT (%ds) waiting for pid=%d — sending SIGKILL\n", timeout_sec, pid);
    trace_sync("init: child TIMEOUT -> SIGKILL");
    kill(pid, SIGKILL);
    waitpid(pid, &st, 0);
    proc_unregister_pid(static_cast<int32_t>(pid));
    return st;
}

static std::vector<std::string> load_classpath_env(const char* rootfs, int* out_status = nullptr) {
    // Run Android 17's real derive_classpath to generate /data/system/environ/classpath.
    trace_sync("init: about to spawn /apex/com.android.sdkext/bin/derive_classpath");
    const char* dc_args[] = {"/data/system/environ/classpath", nullptr};
    pid_t dc_pid = spawn_guest("/apex/com.android.sdkext/bin/derive_classpath", dc_args);
    int st = (dc_pid > 0) ? wait_child_with_timeout(dc_pid, 30) : -1;
    if (out_status) *out_status = st;
    char sbuf[96];
    format_wait_status(st, sbuf, sizeof(sbuf));
    log_fmt("[smt-init] derive_classpath exited %s\n", sbuf);
    char tbuf[160];
    snprintf(tbuf, sizeof(tbuf), "init: derive_classpath exited %s", sbuf);
    trace_sync(tbuf);

    std::vector<std::string> out;
    char cp_path[1024];
    snprintf(cp_path, sizeof(cp_path), "%s/data/system/environ/classpath", rootfs);
    FILE* f = fopen(cp_path, "r");
    if (!f) {
        log_fmt("[smt-init] warning: could not open %s\n", cp_path);
        return out;
    }
    char line[16384];
    while (fgets(line, sizeof(line), f)) {
        // Format: "export KEY VALUE\n"
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
        if (strncmp(line, "export ", 7) != 0) continue;
        char* key = line + 7;
        char* sp = strchr(key, ' ');
        if (!sp) continue;
        *sp = '\0';
        char* val = sp + 1;
        std::string s_val(val);
        if (strcmp(key, "SYSTEMSERVERCLASSPATH") == 0 &&
            s_val.find("service-art.jar") == std::string::npos) {
            if (!s_val.empty()) s_val += ":";
            s_val += "/apex/com.android.art/javalib/service-art.jar";
        }
        out.push_back(std::string(key) + "=" + s_val);
        log_fmt("[smt-init] env %s (%zu bytes)\n", key, s_val.size());
    }
    fclose(f);
    return out;
}

static void* lmkd_thread_main(void* arg) {
    int lfd = static_cast<int>(reinterpret_cast<intptr_t>(arg));
    for (;;) {
        int cfd = accept4(lfd, nullptr, nullptr, SOCK_CLOEXEC);
        if (cfd < 0) {
            if (errno == EINTR) continue;
            break;
        }
        uint32_t pkt[64];
        for (;;) {
            ssize_t n = recv(cfd, pkt, sizeof(pkt), 0);
            if (n <= 0) break;
            if (n >= 4) {
                uint32_t cmd = ntohl(pkt[0]);
                size_t n_ints = static_cast<size_t>(n) / sizeof(uint32_t);
                if (cmd == 1 /* LMK_PROCPRIO */ && n_ints >= 4) {
                    int32_t pid = static_cast<int32_t>(ntohl(pkt[1]));
                    int32_t oomadj = static_cast<int32_t>(ntohl(pkt[3]));
                    proc_update_oom_adj(pid, oomadj);
                } else if (cmd == 11 /* LMK_PROCS_PRIO */ && n_ints >= 6) {
                    // Batch of 5-int records: [pid, uid, oomadj, ptype, for_lmkd_only]
                    for (size_t off = 1; off + 5 <= n_ints; off += 5) {
                        int32_t pid = static_cast<int32_t>(ntohl(pkt[off]));
                        int32_t oomadj = static_cast<int32_t>(ntohl(pkt[off + 2]));
                        proc_update_oom_adj(pid, oomadj);
                    }
                } else if (cmd == 2 /* LMK_PROCREMOVE */ && n_ints >= 2) {
                    int32_t pid = static_cast<int32_t>(ntohl(pkt[1]));
                    if (pid > 0 && kill(pid, 0) != 0) proc_unregister_pid(pid);
                } else if (cmd == 4 /* LMK_GETKILLCNT */ || cmd == 7 /* LMK_UPDATE_PROPS */) {
                    uint32_t repl[2] = {htonl(cmd), htonl(0)};
                    (void)send(cfd, repl, sizeof(repl), MSG_NOSIGNAL);
                }
            }
        }
        close(cfd);
    }
    close(lfd);
    return nullptr;
}

static void start_virtual_lmkd_thread() {
    int lfd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (lfd < 0) return;
    struct sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    size_t alen = vfs_translate_unix_sock("/dev/socket/lmkd", addr.sun_path, sizeof(addr.sun_path));
    if (alen == 0) { close(lfd); return; }
    socklen_t slen = static_cast<socklen_t>(offsetof(struct sockaddr_un, sun_path) + alen);
    if (bind(lfd, reinterpret_cast<struct sockaddr*>(&addr), slen) < 0 || listen(lfd, 8) < 0) {
        close(lfd);
        return;
    }
    if (runtime_flags() & SMT_FLAG_THREAD_HELPERS) {
        pthread_t th{};
        if (pthread_create(&th, nullptr, lmkd_thread_main,
                           reinterpret_cast<void*>(static_cast<intptr_t>(lfd))) == 0) {
            pthread_detach(th);
        } else {
            close(lfd);
        }
        return;
    }
    pid_t ppid = getpid();
    pid_t pid = fork();
    if (pid == 0) {
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        if (getppid() != ppid) _exit(0);
        lmkd_thread_main(reinterpret_cast<void*>(static_cast<intptr_t>(lfd)));
        _exit(0);
    }
    close(lfd);
}

static pid_t g_init_pgid = 0;

static void init_term_handler(int /*sig*/) {
    proc_log_peak_summary("shutdown");
    if (g_init_pgid > 0) {
        kill(-g_init_pgid, SIGKILL);
    }
    _exit(0);
}

static size_t read_proc_pss_kb(pid_t pid) {
    // Prefer /proc/<pid>/smaps_rollup Pss: (true physical RAM, avoids double-counting Zygote CoW pages).
    char p[64];
    snprintf(p, sizeof(p), "/proc/%d/smaps_rollup", pid);
    FILE* f = fopen(p, "r");
    if (f) {
        char line[128];
        while (fgets(line, sizeof(line), f)) {
            if (strncmp(line, "Pss:", 4) == 0) {
                unsigned long kb = 0;
                if (sscanf(line + 4, "%lu", &kb) == 1) {
                    fclose(f);
                    return static_cast<size_t>(kb);
                }
            }
        }
        fclose(f);
    }
    // Fallback: private RSS = (resident - shared) from /proc/<pid>/statm.
    snprintf(p, sizeof(p), "/proc/%d/statm", pid);
    f = fopen(p, "r");
    if (!f) return 0;
    unsigned long sz = 0, res = 0, sh = 0;
    int ok = fscanf(f, "%lu %lu %lu", &sz, &res, &sh);
    fclose(f);
    if (ok < 2) return 0;
    unsigned long priv = (ok == 3 && res > sh) ? (res - sh) : res;
    long pg = sysconf(_SC_PAGESIZE);
    if (pg <= 0) pg = 4096;
    return static_cast<size_t>((priv * static_cast<unsigned long>(pg)) / 1024ul);
}

struct WatchdogArgs {
    pid_t init_pgid;
    uint32_t max_rss_mb;
};

static void* watchdog_thread_main(void* arg) {
    auto* wa = static_cast<WatchdogArgs*>(arg);
    pid_t init_pgid = wa->init_pgid;
    uint32_t max_rss_mb = wa->max_rss_mb;
    free(wa);
    int tick = 0;
    while (true) {
        sleep(2);
        tick++;
        uint32_t live = proc_count_live();
        size_t total_kb = read_proc_pss_kb(init_pgid);
        size_t top1_kb = total_kb, top2_kb = 0, top3_kb = 0;
        char top1_c[32] = "smt-init", top2_c[32] = "", top3_c[32] = "";
        if (rt().arena) {
            for (uint32_t i = 0; i < MAX_PROCS; ++i) {
                int32_t p = rt().arena->procs[i].host_pid.load(std::memory_order_relaxed);
                if (p > 0 && p != init_pgid) {
                    if (kill(p, 0) == 0) {
                        size_t pkb = read_proc_pss_kb(p);
                        total_kb += pkb;
                        if (pkb > top1_kb) {
                            top3_kb = top2_kb; s_strlcpy(top3_c, top2_c, sizeof(top3_c));
                            top2_kb = top1_kb; s_strlcpy(top2_c, top1_c, sizeof(top2_c));
                            top1_kb = pkb; s_strlcpy(top1_c, rt().arena->procs[i].comm, sizeof(top1_c));
                        } else if (pkb > top2_kb) {
                            top3_kb = top2_kb; s_strlcpy(top3_c, top2_c, sizeof(top3_c));
                            top2_kb = pkb; s_strlcpy(top2_c, rt().arena->procs[i].comm, sizeof(top2_c));
                        } else if (pkb > top3_kb) {
                            top3_kb = pkb; s_strlcpy(top3_c, rt().arena->procs[i].comm, sizeof(top3_c));
                        }
                    }
                }
            }
        }
        size_t pss_mb = total_kb / 1024;
        if (tick % 3 == 0 && rt().arena) {
            log_fmt("[smt-watchdog] procs=%u peak_boot=%u peak_all=%u evictions=%u pss=%zuMB limit=%uMB top=[%s:%zuMB,%s:%zuMB,%s:%zuMB]\n",
                    live,
                    rt().arena->true_peak_boot.load(std::memory_order_relaxed),
                    rt().arena->true_peak_all.load(std::memory_order_relaxed),
                    rt().arena->guard_evictions.load(std::memory_order_relaxed),
                    pss_mb, max_rss_mb,
                    top1_c, top1_kb / 1024, top2_c, top2_kb / 1024, top3_c, top3_kb / 1024);
        }
        if (tick % 15 == 0) {
            proc_log_peak_summary("periodic");
        }
        // Proactive memory trim at SMT_MEM_TRIM_MB (if set for testing) or 85% of max_rss_mb:
        // ONLY evict oldest CACHED (oom_adj >= 900) app; NEVER evict fg/visible/previous/service!
        uint32_t trim_mb = (max_rss_mb * 85u) / 100u;
        if (const char* tenv = getenv("SMT_MEM_TRIM_MB")) {
            int tv = atoi(tenv);
            if (tv > 0) trim_mb = static_cast<uint32_t>(tv);
        }
        if (trim_mb > 0 && pss_mb > trim_mb) {
            if (proc_evict_oldest_non_core(init_pgid, 15000ULL, binder_cleanup_dead_pid)) {
                continue;
            }
        }
        if (max_rss_mb > 0 && pss_mb > max_rss_mb) {
            proc_log_peak_summary("rss-limit");
            log_fmt("[smt-watchdog] HARD LIMIT EXCEEDED: pss=%zuMB > %uMB — killing pgid=%d\n",
                    pss_mb, max_rss_mb, init_pgid);
            trace_sync("watchdog: HARD RSS LIMIT EXCEEDED -> SIGKILL pgid");
            kill(-init_pgid, SIGKILL);
            _exit(1);
        }
    }
    return nullptr;
}

static void start_rss_watchdog_thread(pid_t init_pgid, uint32_t max_rss_mb) {
    auto* wa = static_cast<WatchdogArgs*>(malloc(sizeof(WatchdogArgs)));
    if (!wa) return;
    wa->init_pgid = init_pgid;
    wa->max_rss_mb = max_rss_mb;
    if (runtime_flags() & SMT_FLAG_THREAD_HELPERS) {
        pthread_t th{};
        if (pthread_create(&th, nullptr, watchdog_thread_main, wa) == 0) {
            pthread_detach(th);
        } else {
            free(wa);
        }
        return;
    }
    pid_t ppid = getpid();
    pid_t pid = fork();
    if (pid == 0) {
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        if (getppid() != ppid) _exit(0);
        watchdog_thread_main(wa);
        _exit(0);
    }
    free(wa);
}

int run_container_init(const char* rootfs, uint32_t width, uint32_t height, uint32_t dpi,
                       const char* stage) {
    g_init_pgid = getpid();
    setpgid(0, 0);
    prctl(PR_SET_PDEATHSIG, SIGKILL);
    signal(SIGTERM, init_term_handler);
    signal(SIGINT, init_term_handler);
    signal(SIGHUP, init_term_handler);
    // Register smt-init itself so live/peak counts include ALL host-app child processes!
    proc_register_current(0, 0, "smt-init", /*force_core=*/true);

    if (!stage || !stage[0]) stage = "display";
    uint32_t max_procs = rt().arena ? rt().arena->max_guest_procs : 28;
    uint32_t boot_cap = rt().arena ? rt().arena->boot_proc_cap : 24;
    uint32_t max_rss_mb = rt().arena ? rt().arena->max_rss_mb : 2048;
    char fbuf[160];
    format_runtime_flags(runtime_flags(), fbuf, sizeof(fbuf));
    log_fmt("[smt-init] pgid=%d stage=%s switches=[%s] rootfs=%s display=%ux%u@%udpi limits=%uboot/%usteady/%uMB\n",
            g_init_pgid, stage, fbuf, rootfs, width, height, dpi, boot_cap, max_procs, max_rss_mb);
    {
        char tbuf[320];
        snprintf(tbuf, sizeof(tbuf), "init: entered stage=%s switches=[%s]", stage, fbuf);
        trace_sync(tbuf);
    }

    // Bisection sub-stages (1a..1d, l1..l4) skip watchdog and isolate one primitive at a time!
    bool is_bisect = (strncmp(stage, "1", 1) == 0 || strncmp(stage, "l", 1) == 0);
    if (!is_bisect) {
        trace_sync("init: about to start rss watchdog");
        start_rss_watchdog_thread(g_init_pgid, max_rss_mb);
    }

    // Ensure minimal writable container directories & symlinks exist.
    trace_sync("init: about to create container dirs and symlinks");
    const char* dirs[] = {
        "/acct", "/cache", "/data", "/data/anr", "/data/app", "/data/app-asec",
        "/data/app-ephemeral", "/data/app-lib", "/data/app-private", "/data/app-staging",
        "/data/backup", "/data/bootchart", "/data/cache", "/data/dalvik-cache",
        "/data/dalvik-cache/arm64", "/data/dalvik-cache/x86_64", "/data/data",
        "/data/incremental", "/data/local", "/data/local/tmp", "/data/media",
        "/data/media/0", "/data/misc", "/data/misc/adb", "/data/misc/apexdata", "/data/misc/installd",
        "/data/misc/keystore",
        "/data/misc/profiles", "/data/misc/profiles/cur", "/data/misc/profiles/cur/0", "/data/misc/profiles/ref",
        "/data/misc/user", "/data/misc/user/0", "/data/misc_ce", "/data/misc_ce/0",
        "/data/misc_de", "/data/misc_de/0", "/data/preloads", "/data/property",
        "/data/resource-cache", "/data/rollback", "/data/rollback-observer",
        "/data/system", "/data/system/dropbox", "/data/system/environ",
        "/data/system/heapdump", "/data/system/packages", "/data/system/shared_prefs",
        "/data/system/users", "/data/system/users/0", "/data/system_ce", "/data/system_ce/0",
        "/data/system_de", "/data/system_de/0", "/data/tombstones", "/data/user",
        "/data/user_de", "/data/user_de/0", "/data/vendor",
        "/dev", "/dev/blkio", "/dev/cpuctl", "/dev/cpuset",
        "/dev/cpuset/background", "/dev/cpuset/foreground", "/dev/cpuset/restricted",
        "/dev/cpuset/system-background", "/dev/cpuset/top-app",
        "/dev/input", "/dev/memcg", "/dev/socket", "/dev/stune", "/linkerconfig",
        "/metadata", "/metadata/aconfig", "/metadata/aconfig/maps", "/metadata/aconfig/flags",
        "/metadata/aconfig/boot", "/mnt", "/mnt/asec",
        "/mnt/expand", "/mnt/installer", "/mnt/installer/0", "/mnt/pass_through",
        "/mnt/pass_through/0", "/mnt/runtime", "/mnt/runtime/default",
        "/mnt/runtime/full", "/mnt/runtime/read", "/mnt/runtime/write",
        "/mnt/user", "/mnt/user/0", "/mnt/user/0/emulated", "/mnt/user/0/emulated/0", "/proc",
        "/storage", "/storage/emulated", "/storage/emulated/0", "/storage/self",
        "/sys", "/sys/fs", "/sys/fs/cgroup", "/sys/fs/cgroup/system", "/sys/fs/cgroup/apps", "/tmp",
    };
    for (const char* d : dirs) ensure_dir(rootfs, d);
    // Create placeholder /dev/input/event0 so InputReader discovers our virtual multitouch device.
    {
        char evp[1024];
        snprintf(evp, sizeof(evp), "%s/dev/input/event0", rootfs);
        int efd = open(evp, O_CREAT | O_WRONLY | O_CLOEXEC, 0666);
        if (efd >= 0) close(efd);
    }
    // Synthesize /proc/config.gz so android.os.Debug.isVmapStack() succeeds on any host kernel.
    {
        static const uint8_t kConfigGz[] = {
            0x1f, 0x8b, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x03, 0x73, 0xf6, 0xf7,
            0x73, 0xf3, 0x74, 0x8f, 0x0f, 0xf3, 0x75, 0x0c, 0x88, 0x0f, 0x0e, 0x71, 0x74,
            0xf6, 0xb6, 0xad, 0xe4, 0x72, 0x86, 0x88, 0x39, 0xfa, 0xb9, 0x04, 0xf9, 0x7b,
            0xba, 0xc4, 0x3b, 0x79, 0xfa, 0xb9, 0xb8, 0x06, 0xc5, 0x7b, 0x06, 0x38, 0x23,
            0xe4, 0x9c, 0x02, 0xdc, 0x50, 0x38, 0xf1, 0xc1, 0x91, 0xc1, 0xce, 0x8e, 0x3e,
            0x3e, 0x40, 0x41, 0x00, 0x7c, 0x27, 0x8e, 0xe3, 0x52, 0x00, 0x00, 0x00};
        char cfgp[1024];
        snprintf(cfgp, sizeof(cfgp), "%s/proc/config.gz", rootfs);
        int cfd = open(cfgp, O_CREAT | O_WRONLY | O_TRUNC | O_CLOEXEC, 0444);
        if (cfd >= 0) {
            (void)write(cfd, kConfigGz, sizeof(kConfigGz));
            close(cfd);
        }
    }
    ensure_symlink(rootfs, "/etc", "system/etc");
    ensure_symlink(rootfs, "/data/user/0", "/data/data");
    ensure_symlink(rootfs, "/sdcard", "/storage/emulated/0");
    ensure_symlink(rootfs, "/storage/self/primary", "/storage/emulated/0");
    log_fmt("[smt-init] dirs_and_symlinks_ok\n");
    trace_sync("init: dirs and symlinks OK");
    usleep(50000);

    // Choose tiny bundled static /system/bin/probe-guest for 1B/1D when present (zero 2.3 GB rootfs needed!).
    auto probe_guest_path = [rootfs]() -> const char* {
        char p[1024];
        snprintf(p, sizeof(p), "%s/system/bin/probe-guest", rootfs);
        return (access(p, R_OK) == 0) ? "/system/bin/probe-guest" : "/system/bin/toybox";
    };

    // Stage 1a: dirs + symlinks + trivial fork (NO execve, NO ELF loader, NO seccomp)
    if (strcmp(stage, "1a-dirs") == 0) {
        trace_sync("1a: about to fork trivial child");
        pid_t p = fork();
        if (p == 0) {
            prctl(PR_SET_PDEATHSIG, SIGKILL);
            trace_sync("1a: trivial child running");
            log_fmt("[probe] 1a: trivial child fork OK (pid=%d)\n", getpid());
            _exit(0);
        }
        int st = -1;
        if (p > 0) waitpid(p, &st, 0);
        char sbuf[96];
        format_wait_status(st, sbuf, sizeof(sbuf));
        trace_sync((st == 0) ? "1a: STAGE_1A_OK" : "1a: STAGE_1A_FAILED");
        log_fmt("[probe] 1a: %s %s\n", (st == 0) ? "STAGE_1A_OK" : "STAGE_1A_FAILED", sbuf);
        _exit(decode_exit_code(st));
    }

    // Stage 1b: fork + execve(libsmtrt.so --probe-load <guest>) (NO seccomp, NO jump)
    if (strcmp(stage, "1b-load") == 0) {
        const char* target = probe_guest_path();
        log_fmt("[probe] 1b: spawning --probe-load %s\n", target);
        trace_sync("1b: about to spawn --probe-load child");
        usleep(50000);
        pid_t p = spawn_smtrt_mode("--probe-load", target, nullptr);
        int st = -1;
        if (p > 0) waitpid(p, &st, 0);
        char sbuf[96];
        format_wait_status(st, sbuf, sizeof(sbuf));
        trace_sync((st == 0) ? "1b: STAGE_1B_OK" : "1b: STAGE_1B_FAILED");
        log_fmt("[probe] 1b: STAGE_1B_DONE %s\n", sbuf);
        _exit(decode_exit_code(st));
    }

    // Stage 1c: fork + execve(libsmtrt.so --probe-seccomp) (seccomp_install + 1 trapped getuid, NO jump)
    if (strcmp(stage, "1c-seccomp") == 0) {
        log_fmt("[probe] 1c: spawning --probe-seccomp\n");
        trace_sync("1c: about to spawn --probe-seccomp child");
        usleep(50000);
        pid_t p = spawn_smtrt_mode("--probe-seccomp", "/system/bin/probe-guest", nullptr);
        int st = -1;
        if (p > 0) waitpid(p, &st, 0);
        char sbuf[96];
        format_wait_status(st, sbuf, sizeof(sbuf));
        trace_sync((st == 0) ? "1c: STAGE_1C_OK" : "1c: STAGE_1C_FAILED");
        log_fmt("[probe] 1c: STAGE_1C_DONE %s\n", sbuf);
        _exit(decode_exit_code(st));
    }

    // Stage 1d: full loader_jump into static probe-guest (or toybox echo STAGE_1D_OK)
    if (strcmp(stage, "1d-jump") == 0) {
        const char* target = probe_guest_path();
        log_fmt("[probe] 1d: spawning %s\n", target);
        trace_sync("1d: about to spawn guest jump child");
        usleep(50000);
        const char* targs[] = {"echo", "STAGE_1D_OK", nullptr};
        pid_t p = spawn_guest(target, (strcmp(target, "/system/bin/toybox") == 0) ? targs : nullptr);
        int st = -1;
        if (p > 0) waitpid(p, &st, 0);
        char sbuf[96];
        format_wait_status(st, sbuf, sizeof(sbuf));
        trace_sync((st == 0) ? "1d: STAGE_1D_OK" : "1d: STAGE_1D_FAILED");
        log_fmt("[probe] 1d: STAGE_1D_DONE %s\n", sbuf);
        _exit(decode_exit_code(st));
    }

    // Finer offline-prepared isolation ladder (L1 -> L2 -> L3a -> L3b -> L3c -> L4),
    // each adding at most one variable, with kernel-synced pre-step breadcrumbs + 5s timeout + ZERO retry:
    if (strcmp(stage, "l1-static") == 0) {
        log_fmt("[probe] l1: spawning static Bionic libc hello (NO linker64, NO .so)\n");
        trace_sync("l1: about to spawn /system/bin/probe-l1-static");
        usleep(50000);
        pid_t p = spawn_guest("/system/bin/probe-l1-static", nullptr);
        int st = (p > 0) ? wait_child_with_timeout(p, 5) : -1;
        char sbuf[96], tbuf[160];
        format_wait_status(st, sbuf, sizeof(sbuf));
        snprintf(tbuf, sizeof(tbuf), "l1: exited %s", sbuf);
        trace_sync(tbuf);
        log_fmt("[probe] l1: L1_DONE %s\n", sbuf);
        _exit(decode_exit_code(st));
    }
    if (strcmp(stage, "l2-linker") == 0) {
        log_fmt("[probe] l2: spawning linker64-only PIE (ZERO DT_NEEDED .so libs)\n");
        trace_sync("l2: about to spawn /system/bin/probe-l2-linker");
        usleep(50000);
        pid_t p = spawn_guest("/system/bin/probe-l2-linker", nullptr);
        int st = (p > 0) ? wait_child_with_timeout(p, 5) : -1;
        char sbuf[96], tbuf[160];
        format_wait_status(st, sbuf, sizeof(sbuf));
        snprintf(tbuf, sizeof(tbuf), "l2: exited %s", sbuf);
        trace_sync(tbuf);
        log_fmt("[probe] l2: L2_DONE %s\n", sbuf);
        _exit(decode_exit_code(st));
    }
    if (strcmp(stage, "l3a-noreserve") == 0) {
        log_fmt("[probe] l3a: spawning static Scudo-sized MAP_NORESERVE probe (8.85GB+2.15GB, NO linker64)\n");
        trace_sync("l3a: about to spawn /system/bin/probe-l3a-noreserve");
        usleep(50000);
        pid_t p = spawn_guest("/system/bin/probe-l3a-noreserve", nullptr);
        int st = (p > 0) ? wait_child_with_timeout(p, 5) : -1;
        char sbuf[96], tbuf[160];
        format_wait_status(st, sbuf, sizeof(sbuf));
        snprintf(tbuf, sizeof(tbuf), "l3a: exited %s", sbuf);
        trace_sync(tbuf);
        log_fmt("[probe] l3a: L3A_DONE %s\n", sbuf);
        _exit(decode_exit_code(st));
    }
    if (strcmp(stage, "l3b-file-exec") == 0) {
        log_fmt("[probe] l3b: creating 4KB executable payload in app data dir (/data/local/tmp/l3b_code.bin)\n");
        trace_sync("l3b: about to write+fsync /data/local/tmp/l3b_code.bin");
        char code_path[1024];
        snprintf(code_path, sizeof(code_path), "%s/data/local/tmp/l3b_code.bin", rootfs);
        uint8_t page[4096];
        memset(page, 0, sizeof(page));
#if defined(__aarch64__)
        // mov x0, #42 (0xd2800540); ret (0xd65f03c0)
        uint32_t insns[2] = {0xd2800540u, 0xd65f03c0u};
        memcpy(page, insns, sizeof(insns));
#elif defined(__x86_64__)
        // mov eax, 42; ret
        uint8_t insns[6] = {0xb8, 0x2a, 0x00, 0x00, 0x00, 0xc3};
        memcpy(page, insns, sizeof(insns));
#endif
        int cfd = open(code_path, O_CREAT | O_WRONLY | O_TRUNC | O_CLOEXEC, 0644);
        if (cfd < 0) {
            trace_sync("l3b: FAILED to create l3b_code.bin");
            log_fmt("[probe] l3b: open(%s) failed: %d\n", code_path, errno);
            _exit(1);
        }
        (void)write(cfd, page, sizeof(page));
        fsync(cfd);
        close(cfd);

        log_fmt("[probe] l3b: spawning static single-file PROT_EXEC mmap probe (NO linker64)\n");
        trace_sync("l3b: about to spawn /system/bin/probe-l3b-file-exec");
        usleep(50000);
        pid_t p = spawn_guest("/system/bin/probe-l3b-file-exec", nullptr);
        int st = (p > 0) ? wait_child_with_timeout(p, 5) : -1;
        char sbuf[96], tbuf[160];
        format_wait_status(st, sbuf, sizeof(sbuf));
        snprintf(tbuf, sizeof(tbuf), "l3b: exited %s", sbuf);
        trace_sync(tbuf);
        log_fmt("[probe] l3b: L3B_DONE %s\n", sbuf);
        _exit(decode_exit_code(st));
    }
    if (strcmp(stage, "l3c-dyn") == 0 || strcmp(stage, "l3-dyn") == 0) {
        log_fmt("[probe] l3c: spawning dynamic hello (linker64 + libc.so only)\n");
        trace_sync("l3c: about to spawn /system/bin/probe-l3c-dyn");
        usleep(50000);
        pid_t p = spawn_guest("/system/bin/probe-l3c-dyn", nullptr);
        int st = (p > 0) ? wait_child_with_timeout(p, 5) : -1;
        char sbuf[96], tbuf[160];
        format_wait_status(st, sbuf, sizeof(sbuf));
        snprintf(tbuf, sizeof(tbuf), "l3c: exited %s", sbuf);
        trace_sync(tbuf);
        log_fmt("[probe] l3c: L3C_DONE %s\n", sbuf);
        _exit(decode_exit_code(st));
    }
    if (strcmp(stage, "l4-aconfigd") == 0) {
        log_fmt("[probe] l4: spawning /system/bin/aconfigd-system platform-init (10s timeout)\n");
        trace_sync("l4: about to spawn /system/bin/aconfigd-system platform-init");
        usleep(50000);
        const char* aargs[] = {"platform-init", nullptr};
        pid_t p = spawn_guest("/system/bin/aconfigd-system", aargs);
        int st = (p > 0) ? wait_child_with_timeout(p, 10) : -1;
        char sbuf[96];
        format_wait_status(st, sbuf, sizeof(sbuf));
        char tbuf[160];
        snprintf(tbuf, sizeof(tbuf), "l4: aconfigd-system platform-init exited %s", sbuf);
        trace_sync(tbuf);
        log_fmt("[probe] l4: L4_DONE %s\n", sbuf);
        _exit(decode_exit_code(st));
    }

    // Stage 1d-dyn: dynamic ELF guest (/system/bin/toybox + linker64 + libc.so from unpacked rootfs)
    if (strcmp(stage, "1d-dyn") == 0) {
        log_fmt("[probe] 1d-dyn: spawning dynamic /system/bin/toybox echo STAGE_1D_DYN_OK\n");
        trace_sync("1d-dyn: about to spawn dynamic /system/bin/toybox");
        usleep(50000);
        const char* targs[] = {"echo", "STAGE_1D_DYN_OK", nullptr};
        pid_t p = spawn_guest("/system/bin/toybox", targs);
        int st = (p > 0) ? wait_child_with_timeout(p, 20) : -1;
        char sbuf[96];
        format_wait_status(st, sbuf, sizeof(sbuf));
        char tbuf[160];
        snprintf(tbuf, sizeof(tbuf), "1d-dyn: exited %s", sbuf);
        trace_sync(tbuf);
        log_fmt("[probe] 1d-dyn: STAGE_1D_DYN_DONE %s\n", sbuf);
        _exit(decode_exit_code(st));
    }

    // 1. Initialize Android 17 aconfig flag storage maps + derive real classpaths.
    //    Honest exit code tracking: every child's real status is recorded and never masked as 0!
    auto run_oneshot = [](const char* bin, const char* arg1, bool provide_kmsg_fd = false) -> int {
        log_fmt("[smt-init] launching %s %s\n", bin, arg1);
        char tmsg[256];
        snprintf(tmsg, sizeof(tmsg), "init: about to spawn %s %s", bin, arg1);
        trace_sync(tmsg);
        usleep(50000);
        const char* args[] = {arg1, nullptr};
        pid_t p = spawn_guest(bin, args, {}, {}, false, provide_kmsg_fd);
        int st = (p > 0) ? wait_child_with_timeout(p, 30) : -1;
        char sbuf[96];
        format_wait_status(st, sbuf, sizeof(sbuf));
        log_fmt("[smt-init] %s %s exited %s\n", bin, arg1, sbuf);
        snprintf(tmsg, sizeof(tmsg), "init: %s %s exited %s", bin, arg1, sbuf);
        trace_sync(tmsg);
        return st;
    };
    // Remove any leftover early_init_done marker so platform-init genuinely executes
    // aconfigd_commands::platform_init() across all 4 partitions (system, system_ext, product, vendor).
    {
        char marker_path[1024];
        snprintf(marker_path, sizeof(marker_path), "%s/metadata/aconfig/early_init_done", rootfs);
        unlink(marker_path);
    }
    int st_aconfig_early = run_oneshot("/system/bin/aconfigd-system", "early-platform-init", /*provide_kmsg_fd=*/true);
    int st_aconfig_plat = run_oneshot("/system/bin/aconfigd-system", "platform-init");
    int st_aconfig_mboot = run_oneshot("/apex/com.android.configinfrastructure/bin/aconfigd-mainline", "bootstrap-init");
    int st_aconfig_minit = run_oneshot("/apex/com.android.configinfrastructure/bin/aconfigd-mainline", "init");

    int st_derive_cp = 0;
    std::vector<std::string> cp_env = load_classpath_env(rootfs, &st_derive_cp);

    // Stage 1: Runtime-only self-test (no Binder services, no SurfaceFlinger, no Zygote).
    if (strcmp(stage, "runtime") == 0) {
        trace_sync("1e: about to spawn /system/bin/sh self-test");
        const char* sh_args[] = {
            "-c",
            "echo '[stage1] id='$(id); echo '[stage1] sdk='$(getprop ro.build.version.sdk); "
            "echo '[stage1] abi='$(getprop ro.product.cpu.abi); echo '[stage1] RUNTIME_OK'",
            nullptr};
        pid_t p = spawn_guest("/system/bin/sh", sh_args, cp_env);
        int st_sh = (p > 0) ? wait_child_with_timeout(p, 20) : -1;
        char sbuf[96];
        format_wait_status(st_sh, sbuf, sizeof(sbuf));
        char tbuf[192];
        snprintf(tbuf, sizeof(tbuf), "1e: sh self-test exited %s", sbuf);
        trace_sync(tbuf);

        int first_bad = 0;
        const char* first_bad_name = "none";
        auto check_step = [&](const char* name, int st) {
            if (first_bad == 0 && st != 0) {
                first_bad = decode_exit_code(st);
                first_bad_name = name;
            }
        };
        check_step("aconfigd-early-platform-init", st_aconfig_early);
        check_step("aconfigd-platform-init", st_aconfig_plat);
        check_step("aconfigd-mainline-bootstrap-init", st_aconfig_mboot);
        check_step("aconfigd-mainline-init", st_aconfig_minit);
        check_step("derive_classpath", st_derive_cp);
        check_step("sh-selftest", st_sh);

        if (first_bad != 0) {
            log_fmt("[smt-init] stage=runtime FAILED first_bad=%s exit_code=%d\n",
                    first_bad_name, first_bad);
            snprintf(tbuf, sizeof(tbuf), "1e: FAILED first_bad=%s exit_code=%d",
                     first_bad_name, first_bad);
            trace_sync(tbuf);
            _exit(first_bad);
        }
        log_fmt("[smt-init] stage=runtime ALL_OK (6/6 children exit=0)\n");
        trace_sync("1e: ALL_OK (6/6 children exit=0)");
        _exit(0);
    }

    struct ChildRecord {
        pid_t pid;
        const char* name;
    };
    std::vector<ChildRecord> children;
    auto track_child = [&](pid_t pid, const char* name) {
        if (pid > 0) children.push_back({pid, name});
    };
    auto child_name_of = [&](pid_t pid) -> const char* {
        for (const auto& c : children) {
            if (c.pid == pid) return c.name;
        }
        return "unknown";
    };

    // 2. Start virtual lmkd (prevents 3s mGlobalLock stalls and SettingsProvider detach)
    //    and real servicemanager (our virtual /dev/binder context manager).
    trace_sync("init: about to start virtual lmkd");
    start_virtual_lmkd_thread();
    trace_sync("init: about to spawn /system/bin/servicemanager");
    pid_t sm_pid = spawn_guest("/system/bin/servicemanager", nullptr);
    track_child(sm_pid, "servicemanager");
    log_fmt("[smt-init] started servicemanager pid=%d\n", sm_pid);
    usleep(300000);

    // 3. Start real HAL services if present (smt-hald: apexservice, ISystemSuspend, IAllocator, IComposer).
    char hal_path[1024];
    snprintf(hal_path, sizeof(hal_path), "%s/vendor/bin/hw/smt-hald", rootfs);
    bool has_hald = (access(hal_path, X_OK) == 0);
    pid_t hald_pid = -1;
    if (has_hald) {
        trace_sync("init: about to spawn /vendor/bin/hw/smt-hald");
        hald_pid = spawn_guest("/vendor/bin/hw/smt-hald", nullptr);
        track_child(hald_pid, "smt-hald");
        log_fmt("[smt-init] started smt-hald pid=%d\n", hald_pid);
        usleep(300000);
    }

    // 4. Start real SurfaceFlinger in stage=sf (2B) and stage=display (3).
    bool is_stage_sf = (strcmp(stage, "sf") == 0);
    bool start_display = (strcmp(stage, "display") == 0) || is_stage_sf;
    pid_t sf_pid = -1;
    if (start_display && ((has_hald && getenv("SMT_NO_SF") == nullptr) || getenv("SMT_START_SF") != nullptr)) {
        trace_sync("init: about to spawn /system/bin/surfaceflinger");
        sf_pid = spawn_guest("/system/bin/surfaceflinger", nullptr);
        track_child(sf_pid, "surfaceflinger");
        log_fmt("[smt-init] started surfaceflinger pid=%d\n", sf_pid);
        usleep(500000);
    }

    // 5. Start real installd, idmap2d, (in-process or standalone) KeyMint HAL, artd, and keystore2.
    pid_t inst_pid = -1, idmap_pid = -1, km_pid = -1, ks_pid = -1;
    char km_lib_path[1024];
    snprintf(km_lib_path, sizeof(km_lib_path), "%s/vendor/lib64/hw/libsmt_keymint.so", rootfs);
    bool inproc_keymint = (has_hald && access(km_lib_path, R_OK) == 0);
    if (getenv("SMT_NO_INSTALLD") == nullptr) {
        trace_sync("init: about to spawn installd + idmap2d + artd + keystore2");
        inst_pid = spawn_guest("/system/bin/installd", nullptr);
        track_child(inst_pid, "installd");
        log_fmt("[smt-init] started installd pid=%d\n", inst_pid);
        idmap_pid = spawn_guest("/system/bin/idmap2d", nullptr);
        track_child(idmap_pid, "idmap2d");
        log_fmt("[smt-init] started idmap2d pid=%d\n", idmap_pid);
        if (!inproc_keymint) {
            km_pid = spawn_guest("/vendor/bin/hw/android.hardware.security.keymint-service", nullptr);
            track_child(km_pid, "keymint-service");
            log_fmt("[smt-init] started standalone keymint pid=%d\n", km_pid);
        } else {
            log_fmt("[smt-init] keymint hosted in-process inside smt-hald (-1 daemon)\n");
        }
        pid_t artd_pid = spawn_guest("/apex/com.android.art/bin/artd", nullptr, cp_env);
        track_child(artd_pid, "artd");
        log_fmt("[smt-init] started artd pid=%d\n", artd_pid);
        usleep(600000);  // Give KeyMint time to register IKeyMintDevice/default before keystore2 starts
        trace_sync("init: about to spawn /system/bin/keystore2");
        const char* ks_args[] = {"/data/misc/keystore", nullptr};
        ks_pid = spawn_guest("/system/bin/keystore2", ks_args);
        track_child(ks_pid, "keystore2");
        log_fmt("[smt-init] started keystore2 pid=%d\n", ks_pid);
        usleep(200000);
    }

    // Stage 2 (services) or Stage 2B (sf = services + SurfaceFlinger, no Zygote/system_server):
    if (strcmp(stage, "services") == 0 || is_stage_sf) {
        sleep(2);
        const char* sl_args[] = {"list", nullptr};
        pid_t p = spawn_guest("/system/bin/service", sl_args);
        if (p > 0) {
            int sl_st = wait_child_with_timeout(p, 15);
            char sbuf[96];
            format_wait_status(sl_st, sbuf, sizeof(sbuf));
            log_fmt("[smt-init] service list exited %s\n", sbuf);
        }
        auto is_alive = [](pid_t pid) -> int { return (pid > 0 && kill(pid, 0) == 0) ? 1 : 0; };
        int sm_a = is_alive(sm_pid), hal_a = is_alive(hald_pid),
            km_a = inproc_keymint ? hal_a : is_alive(km_pid),
            ks_a = is_alive(ks_pid), sf_a = is_alive(sf_pid);
        log_fmt("[smt-init] stage=%s ready (sm=%d hald=%d keymint=%d keystore2=%d sf=%d; staying alive until Stop)\n",
                stage, sm_a, hal_a, km_a, ks_a, sf_a);
        proc_log_peak_summary(stage);
        char tbuf[192];
        snprintf(tbuf, sizeof(tbuf), "stage=%s ready sm=%d hald=%d km=%d ks=%d sf=%d",
                 stage, sm_a, hal_a, km_a, ks_a, sf_a);
        trace_sync(tbuf);
        while (true) {
            int wst = 0;
            pid_t w = waitpid(-1, &wst, 0);
            if (w < 0) {
                if (errno == EINTR) continue;
                break;
            }
            proc_unregister_pid(static_cast<int32_t>(w));
            const char* cname = child_name_of(w);
            char sbuf[96];
            format_wait_status(wst, sbuf, sizeof(sbuf));
            log_fmt("[smt-init] stage=%s child pid=%d (%s) exited %s\n", stage, w, cname, sbuf);
            snprintf(tbuf, sizeof(tbuf), "stage=%s child %s(%d) exited %s", stage, cname, w, sbuf);
            trace_sync(tbuf);
            if (w == sm_pid) {
                proc_log_peak_summary("sm-exit");
                trace_sync("init: servicemanager exited; stopping cleanly (no auto-retry)");
                kill(-g_init_pgid, SIGKILL);
                return decode_exit_code(wst);
            }
        }
        return 0;
    }

    // 5b. Pre-seed initial Android Settings XML + LineageSettings SQLite DB directly on disk
    //     BEFORE Zygote64 starts! This eliminates FallbackHome, silences the first-boot Lineage
    //     Trust heads-up banner, sets max_cached_processes=0 & defer_boot_completed_broadcast=1
    //     from second zero, and eliminates ALL provision-helper/boot-trim-helper subprocesses!
    {
        auto write_if_missing = [](const char* path, const char* content) {
            struct stat st{};
            if (stat(path, &st) == 0 && st.st_size > 0) return;
            int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
            if (fd >= 0) {
                size_t len = strlen(content);
                (void)write(fd, content, len);
                fsync(fd);
                close(fd);
            }
        };
        auto copy_if_missing = [](const char* src, const char* dst) {
            struct stat st{};
            if (stat(dst, &st) == 0 && st.st_size > 0) return;
            int ifd = open(src, O_RDONLY | O_CLOEXEC);
            if (ifd < 0) return;
            int ofd = open(dst, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0660);
            if (ofd >= 0) {
                char buf[8192];
                ssize_t n;
                while ((n = read(ifd, buf, sizeof(buf))) > 0) {
                    (void)write(ofd, buf, static_cast<size_t>(n));
                }
                fsync(ofd);
                close(ofd);
            }
            close(ifd);
        };

        char marker[1024];
        snprintf(marker, sizeof(marker), "%s/data/system/.smt_provisioned", rootfs);
        struct stat mst{};
        if (stat(marker, &mst) != 0) {
            char p[1024];
            snprintf(p, sizeof(p), "%s/data/system/users/0/settings_global.xml", rootfs);
            write_if_missing(p,
                "<?xml version='1.0' encoding='UTF-8' standalone='yes' ?>\n"
                "<settings version=\"236\">\n"
                "  <setting id=\"1\" name=\"device_provisioned\" value=\"1\" package=\"android\" defaultValue=\"1\" defaultSysSet=\"true\" />\n"
                "  <setting id=\"2\" name=\"bluetooth_on\" value=\"0\" package=\"android\" defaultValue=\"0\" defaultSysSet=\"true\" />\n"
                "  <setting id=\"3\" name=\"adb_enabled\" value=\"0\" package=\"android\" defaultValue=\"0\" defaultSysSet=\"true\" />\n"
                "  <setting id=\"4\" name=\"adb_wifi_enabled\" value=\"0\" package=\"android\" defaultValue=\"0\" defaultSysSet=\"true\" />\n"
                "  <setting id=\"5\" name=\"stay_on_while_plugged_in\" value=\"7\" package=\"android\" defaultValue=\"7\" defaultSysSet=\"true\" />\n"
                "  <setting id=\"6\" name=\"window_animation_scale\" value=\"0.5\" package=\"android\" defaultValue=\"0.5\" defaultSysSet=\"true\" />\n"
                "  <setting id=\"7\" name=\"transition_animation_scale\" value=\"0.5\" package=\"android\" defaultValue=\"0.5\" defaultSysSet=\"true\" />\n"
                "  <setting id=\"8\" name=\"animator_duration_scale\" value=\"0.5\" package=\"android\" defaultValue=\"0.5\" defaultSysSet=\"true\" />\n"
                "</settings>\n");

            snprintf(p, sizeof(p), "%s/data/system/users/0/settings_secure.xml", rootfs);
            write_if_missing(p,
                "<?xml version='1.0' encoding='UTF-8' standalone='yes' ?>\n"
                "<settings version=\"236\">\n"
                "  <setting id=\"1\" name=\"user_setup_complete\" value=\"1\" package=\"android\" defaultValue=\"1\" defaultSysSet=\"true\" />\n"
                "  <setting id=\"2\" name=\"lockscreen.disabled\" value=\"1\" package=\"android\" defaultValue=\"1\" defaultSysSet=\"true\" />\n"
                "  <setting id=\"3\" name=\"doze_always_on\" value=\"0\" package=\"android\" defaultValue=\"0\" defaultSysSet=\"true\" />\n"
                "</settings>\n");

            snprintf(p, sizeof(p), "%s/data/system/users/0/settings_system.xml", rootfs);
            write_if_missing(p,
                "<?xml version='1.0' encoding='UTF-8' standalone='yes' ?>\n"
                "<settings version=\"236\">\n"
                "  <setting id=\"1\" name=\"screen_off_timeout\" value=\"1800000\" package=\"android\" defaultValue=\"1800000\" defaultSysSet=\"true\" />\n"
                "</settings>\n");

            snprintf(p, sizeof(p), "%s/data/system/users/0/settings_config.xml", rootfs);
            write_if_missing(p,
                "<?xml version='1.0' encoding='UTF-8' standalone='yes' ?>\n"
                "<settings version=\"236\">\n"
                "  <setting id=\"1\" name=\"activity_manager/max_cached_processes\" value=\"6\" package=\"android\" defaultValue=\"6\" defaultSysSet=\"true\" />\n"
                "  <setting id=\"2\" name=\"activity_manager/defer_boot_completed_broadcast\" value=\"1\" package=\"android\" defaultValue=\"1\" defaultSysSet=\"true\" />\n"
                "  <setting id=\"3\" name=\"activity_manager/no_kill_cached_processes_until_boot_completed\" value=\"false\" package=\"android\" defaultValue=\"false\" defaultSysSet=\"true\" />\n"
                "  <setting id=\"4\" name=\"activity_manager/no_kill_cached_processes_post_boot_completed_duration_millis\" value=\"0\" package=\"android\" defaultValue=\"0\" defaultSysSet=\"true\" />\n"
                "</settings>\n");

            // Pre-seed LockSettingsService SQLite DB so lockscreen/Keyguard is disabled from second zero!
            char seed_lock[1024];
            snprintf(seed_lock, sizeof(seed_lock), "%s/system/etc/smt_seed_locksettings.db", rootfs);
            if (access(seed_lock, R_OK) == 0) {
                snprintf(p, sizeof(p), "%s/data/system/locksettings.db", rootfs);
                copy_if_missing(seed_lock, p);
                record_virtual_chown("/data/system/locksettings.db", 1000, 1000);
            }

            // Pre-seed LineageSettingsProvider SQLite DB (CE + DE) with virtual owner 1000:1000
            // so installd preserves it and Trust heads-up is suppressed on Boot 1!
            char seed_db[1024];
            snprintf(seed_db, sizeof(seed_db), "%s/system/etc/smt_seed_lineagesettings.db", rootfs);
            if (access(seed_db, R_OK) == 0) {
                ensure_dir(rootfs, "/data/data/org.lineageos.lineagesettings");
                snprintf(p, sizeof(p), "%s/data/data/org.lineageos.lineagesettings", rootfs);
                chmod(p, 0700);
                ensure_dir(rootfs, "/data/data/org.lineageos.lineagesettings/databases");
                ensure_dir(rootfs, "/data/user_de/0/org.lineageos.lineagesettings");
                snprintf(p, sizeof(p), "%s/data/user_de/0/org.lineageos.lineagesettings", rootfs);
                chmod(p, 0700);
                ensure_dir(rootfs, "/data/user_de/0/org.lineageos.lineagesettings/databases");
                snprintf(p, sizeof(p), "%s/data/data/org.lineageos.lineagesettings/databases/lineagesettings.db", rootfs);
                copy_if_missing(seed_db, p);
                snprintf(p, sizeof(p), "%s/data/user_de/0/org.lineageos.lineagesettings/databases/lineagesettings.db", rootfs);
                copy_if_missing(seed_db, p);
                record_virtual_chown("/data/data/org.lineageos.lineagesettings", 1000, 1000);
                record_virtual_chown("/data/data/org.lineageos.lineagesettings/databases", 1000, 1000);
                record_virtual_chown("/data/data/org.lineageos.lineagesettings/databases/lineagesettings.db", 1000, 1000);
                record_virtual_chown("/data/user_de/0/org.lineageos.lineagesettings", 1000, 1000);
                record_virtual_chown("/data/user_de/0/org.lineageos.lineagesettings/databases", 1000, 1000);
                record_virtual_chown("/data/user_de/0/org.lineageos.lineagesettings/databases/lineagesettings.db", 1000, 1000);
            }

            int mfd = open(marker, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
            if (mfd >= 0) {
                (void)write(mfd, "v11\n", 4);
                fsync(mfd);
                close(mfd);
            }
            log_fmt("[smt-init] pre-seeded Android & Lineage settings on disk (zero boot helper procs)\n");
            trace_sync("init: pre-seeded initial settings on disk");
        }
    }

    // 6. Start real Zygote64 (--start-system-server).
    trace_sync("init: about to spawn /system/bin/app_process64 (zygote64)");
    const char* zygote_args[] = {
        "-Xzygote",
        "/system/bin",
        "--zygote",
        "--start-system-server",
        "--socket-name=zygote",
        nullptr,
    };
    std::vector<ExtraSocket> zygote_socks = {
        {"ANDROID_SOCKET_zygote", "/dev/socket/zygote", SOCK_STREAM},
        {"ANDROID_SOCKET_usap_pool_primary", "/dev/socket/usap_pool_primary", SOCK_STREAM},
    };
    pid_t zyg_pid = spawn_guest("/system/bin/app_process64", zygote_args, cp_env,
                                zygote_socks, /*devnull_stdio=*/true);
    track_child(zyg_pid, "zygote64");
    log_fmt("[smt-init] started zygote64 pid=%d\n", zyg_pid);

    // Optional E2E command runner (bench-only, NEVER enabled in production APK).
    // Runs as an in-process pthread inside smt-init (0 idle child processes!).
    if (getenv("SMT_E2E_ENABLE") != nullptr && getenv("SMT_E2E_ENABLE")[0] == '1') {
        struct E2eArgs {
            std::string rootfs;
            std::vector<std::string> cp_env;
        };
        auto* ea = new E2eArgs{rootfs, cp_env};
        pthread_t th{};
        if (pthread_create(&th, nullptr, [](void* arg) -> void* {
                auto* a = static_cast<E2eArgs*>(arg);
                std::string tmp_dir = a->rootfs + "/tmp";
                while (true) {
                    DIR* d = opendir(tmp_dir.c_str());
                    if (d) {
                        while (struct dirent* de = readdir(d)) {
                            const char* nm = de->d_name;
                            size_t nlen = strlen(nm);
                            if (strncmp(nm, "e2e_cmd_", 8) == 0 && nlen > 11 &&
                                strcmp(nm + nlen - 3, ".sh") == 0) {
                                std::string stem(nm, nlen - 3);
                                std::string host_sh = tmp_dir + "/" + nm;
                                std::string host_run = tmp_dir + "/" + stem + ".run";
                                std::string host_out = tmp_dir + "/" + stem + ".out";
                                std::string host_done_tmp = tmp_dir + "/" + stem + ".done.tmp";
                                std::string host_done = tmp_dir + "/" + stem + ".done";
                                if (rename(host_sh.c_str(), host_run.c_str()) != 0) continue;
                                std::string cmd = "exec /system/bin/sh /tmp/" + stem + ".run > /tmp/" + stem + ".out 2>&1";
                                const char* sh_args[] = {"-c", cmd.c_str(), nullptr};
                                pid_t p = spawn_guest("/system/bin/sh", sh_args, a->cp_env);
                                int st = (p > 0) ? wait_child_with_timeout(p, 60) : -1;
                                int rc = decode_exit_code(st);
                                int dfd = open(host_done_tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
                                if (dfd >= 0) {
                                    char rbuf[32];
                                    int rn = snprintf(rbuf, sizeof(rbuf), "%d\n", rc);
                                    (void)write(dfd, rbuf, static_cast<size_t>(rn));
                                    close(dfd);
                                    rename(host_done_tmp.c_str(), host_done.c_str());
                                }
                            }
                        }
                        closedir(d);
                    }
                    usleep(250000);
                }
                delete a;
                return nullptr;
            }, ea) == 0) {
            pthread_detach(th);
        } else {
            delete ea;
        }
    }

    if (const char* probe = getenv("SMT_PROBE_SERVICES")) {
        int secs = atoi(probe);
        if (secs > 0) {
            pid_t pr_pid = fork();
            if (pr_pid == 0) {
                prctl(PR_SET_PDEATHSIG, SIGKILL);
                sleep(static_cast<unsigned int>(secs));
                log_fmt("=== LIVE BINDER SERVICES (after %ds) ===\n", secs);
                const char* sl_args[] = {"list", nullptr};
                pid_t p = spawn_guest("/system/bin/service", sl_args);
                int st = 0;
                waitpid(p, &st, 0);
                _exit(0);
            } else if (pr_pid > 0) {
                track_child(pr_pid, "service-probe");
            }
        }
    }

    // 7. Reap children and log lifecycle events — NEVER auto-retry or restart!
    int status = 0;
    while (true) {
        pid_t w = waitpid(-1, &status, 0);
        if (w < 0) {
            if (errno == EINTR) continue;
            break;
        }
        proc_unregister_pid(static_cast<int32_t>(w));
        const char* cname = child_name_of(w);
        char sbuf[96];
        format_wait_status(status, sbuf, sizeof(sbuf));
        log_fmt("[smt-init] stage=%s child pid=%d (%s) exited %s\n", stage, w, cname, sbuf);
        char tbuf[192];
        snprintf(tbuf, sizeof(tbuf), "stage=%s child %s(%d) exited %s", stage, cname, w, sbuf);
        trace_sync(tbuf);
        if (w == sm_pid) {
            proc_log_peak_summary("sm-exit");
            trace_sync("init: servicemanager exited; stopping container cleanly (no auto-retry)");
            log_fmt("[smt-init] servicemanager exited; stopping container cleanly (no auto-retry)\n");
            kill(-g_init_pgid, SIGKILL);
            return decode_exit_code(status);
        }
    }
    return 0;
}

}  // namespace smtrt
