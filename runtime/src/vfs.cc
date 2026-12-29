#include "vfs.h"
#include "arena.h"
#include "common.h"
#include "loader.h"

#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <unistd.h>

namespace smtrt {

static VfdEntry g_vfds[MAX_VFDS];

VfdEntry* vfd_get(int fd) {
    if (fd < 0 || fd >= MAX_VFDS) return nullptr;
    return &g_vfds[fd];
}

void vfd_clear(int fd) {
    if (fd >= 0 && fd < MAX_VFDS) {
        s_memset(&g_vfds[fd], 0, sizeof(VfdEntry));
    }
}

void vfd_dup(int oldfd, int newfd) {
    if (oldfd < 0 || oldfd >= MAX_VFDS || newfd < 0 || newfd >= MAX_VFDS) return;
    g_vfds[newfd] = g_vfds[oldfd];
}

static bool has_prefix(const char* s, const char* prefix) {
    size_t n = s_strlen(prefix);
    return s_strncmp(s, prefix, n) == 0;
}

static bool is_host_passthrough_path(const char* gp) {
    if (s_strcmp(gp, "/dev/null") == 0 ||
        s_strcmp(gp, "/dev/zero") == 0 ||
        s_strcmp(gp, "/dev/random") == 0 ||
        s_strcmp(gp, "/dev/urandom") == 0 ||
        s_strcmp(gp, "/dev/full") == 0 ||
        s_strcmp(gp, "/dev/tty") == 0 ||
        s_strcmp(gp, "/dev/ptmx") == 0 ||
        has_prefix(gp, "/dev/pts/") ||
        has_prefix(gp, "/dev/fd/")) {
        return true;
    }
    if (has_prefix(gp, "/proc/")) {
        // Intercept /proc/self/exe, /proc/config.gz, /proc/<pid>/attr/*, and host-restricted /proc/* files.
        if (s_strcmp(gp, "/proc/self/exe") == 0 ||
            s_strcmp(gp, "/proc/config.gz") == 0 ||
            s_strcmp(gp, "/proc/net/psched") == 0 ||
            s_strcmp(gp, "/proc/filesystems") == 0 ||
            s_strcmp(gp, "/proc/uid_cputime/show_uid_stat") == 0 ||
            has_prefix(gp, "/proc/self/attr/") || has_prefix(gp, "/proc/thread-self/attr/")) {
            return false;
        }
        return true;
    }
    if (has_prefix(gp, "/sys/devices/system/cpu") ||
        has_prefix(gp, "/sys/kernel/mm/")) {
        return true;
    }
    return false;
}

static void build_host_path(const char* guest_path, char* host_out, size_t host_size);

static void classify_guest_path(const char* gp, ResolvedPath& out) {
    if (s_strcmp(gp, "/dev/binder") == 0) {
        out.kind = VPATH_BINDER;
        out.binder_domain = 0;
        return;
    }
    if (s_strcmp(gp, "/dev/hwbinder") == 0) {
        out.kind = VPATH_BINDER;
        out.binder_domain = 1;
        return;
    }
    if (s_strcmp(gp, "/dev/vndbinder") == 0) {
        out.kind = VPATH_BINDER;
        out.binder_domain = 2;
        return;
    }
    if (has_prefix(gp, "/dev/ashmem")) {
        out.kind = VPATH_ASHMEM;
        return;
    }
    if (s_strcmp(gp, "/dev/kmsg") == 0 || s_strcmp(gp, "/dev/pmsg0") == 0) {
        out.kind = VPATH_KMSG;
        return;
    }
    if (s_strcmp(gp, "/dev/input/event0") == 0) {
        out.kind = VPATH_INPUT;
        return;
    }
    if (s_strcmp(gp, "/sys/fs/selinux") == 0 || has_prefix(gp, "/sys/fs/selinux/")) {
        out.kind = VPATH_SELINUX;
        return;
    }
    if (has_prefix(gp, "/proc/self/attr/") || has_prefix(gp, "/proc/thread-self/attr/")) {
        out.kind = VPATH_PROC_ATTR;
        return;
    }
    if (s_strcmp(gp, "/proc/net/psched") == 0 ||
        s_strcmp(gp, "/proc/filesystems") == 0 ||
        s_strcmp(gp, "/proc/uid_cputime/show_uid_stat") == 0 ||
        s_strcmp(gp, "/proc/uid_procstat/set") == 0 ||
        s_strcmp(gp, "/proc/loadavg") == 0 ||
        s_strcmp(gp, "/proc/swaps") == 0 ||
        s_strcmp(gp, "/proc/version") == 0 ||
        s_strcmp(gp, "/proc/pressure/memory") == 0 ||
        s_strcmp(gp, "/proc/pressure/cpu") == 0 ||
        s_strcmp(gp, "/proc/pressure/io") == 0) {
        out.kind = VPATH_STATIC_TEXT;
        return;
    }
    if (s_strcmp(gp, "/proc/self/exe") == 0) {
        out.kind = VPATH_ROOTFS;
        build_host_path(loader_current_exe(), out.host_path, sizeof(out.host_path));
        return;
    }
    if (is_host_passthrough_path(gp)) {
        out.kind = VPATH_PASSTHROUGH;
        s_strlcpy(out.host_path, gp, sizeof(out.host_path));
        return;
    }
    out.kind = VPATH_ROOTFS;
    build_host_path(gp, out.host_path, sizeof(out.host_path));
}

bool vfs_host_to_guest(const char* host_path, char* guest_out, size_t out_size) {
    if (!host_path || !rt().arena) return false;
    const char* bases[2] = {rt().arena->rootfs, rt().arena->lower_rootfs};
    for (const char* root : bases) {
        size_t rlen = s_strlen(root);
        if (rlen > 0 && s_strncmp(host_path, root, rlen) == 0 &&
            (host_path[rlen] == '/' || host_path[rlen] == '\0')) {
            if (host_path[rlen] == '\0') {
                s_strlcpy(guest_out, "/", out_size);
            } else {
                s_strlcpy(guest_out, host_path + rlen, out_size);
            }
            return true;
        }
    }
    s_strlcpy(guest_out, host_path, out_size);
    return false;
}

static bool get_dirfd_guest_path(int dirfd, char* out, size_t out_size) {
    char hpath[1024];
    if (dirfd == AT_FDCWD) {
        long r = raw_sys2(SYS_getcwd, reinterpret_cast<long>(hpath), sizeof(hpath));
        if (r <= 0) {
            s_strlcpy(out, "/", out_size);
            return true;
        }
        vfs_host_to_guest(hpath, out, out_size);
        return true;
    }
    char proc_fd[64];
    snprintf(proc_fd, sizeof(proc_fd), "/proc/self/fd/%d", dirfd);
    long n = raw_sys4(SYS_readlinkat, AT_FDCWD, reinterpret_cast<long>(proc_fd),
                      reinterpret_cast<long>(hpath), sizeof(hpath) - 1);
    if (n <= 0) return false;
    hpath[n] = '\0';
    vfs_host_to_guest(hpath, out, out_size);
    return true;
}

static void build_host_path_in(const char* base, const char* guest_path,
                               char* host_out, size_t host_size) {
    s_strlcpy(host_out, base, host_size);
    if (s_strcmp(guest_path, "/") != 0) {
        s_strlcat(host_out, guest_path, host_size);
    }
}

static bool host_path_exists(const char* hpath) {
    struct stat st;
    return raw_sys4(SYS_newfstatat, AT_FDCWD, reinterpret_cast<long>(hpath),
                    reinterpret_cast<long>(&st), AT_SYMLINK_NOFOLLOW) == 0;
}

static void build_host_path(const char* guest_path, char* host_out, size_t host_size) {
    const char* root = rt().arena ? rt().arena->rootfs : "";
    build_host_path_in(root, guest_path, host_out, host_size);
    if (rt().arena && rt().arena->lower_rootfs[0] != '\0' && !host_path_exists(host_out)) {
        char lower_buf[1024];
        build_host_path_in(rt().arena->lower_rootfs, guest_path, lower_buf, sizeof(lower_buf));
        if (host_path_exists(lower_buf)) {
            s_strlcpy(host_out, lower_buf, host_size);
            return;
        }
        // Fallback: eng/userdebug builds flatten ART under /apex/com.android.art.debug
        if (s_strncmp(guest_path, "/apex/com.android.art", 21) == 0 &&
            (guest_path[21] == '/' || guest_path[21] == '\0')) {
            char alt_guest[1024];
            s_strlcpy(alt_guest, "/apex/com.android.art.debug", sizeof(alt_guest));
            s_strlcat(alt_guest, guest_path + 21, sizeof(alt_guest));
            build_host_path_in(rt().arena->lower_rootfs, alt_guest, lower_buf, sizeof(lower_buf));
            if (host_path_exists(lower_buf)) {
                s_strlcpy(host_out, lower_buf, host_size);
            }
        }
    }
}

bool vfs_resolve(int dirfd, const char* path, bool follow_last_symlink, ResolvedPath& out) {
    if (!path || path[0] == '\0') return false;
    s_memset(&out, 0, sizeof(out));

    // If path already starts with host rootfs prefix (rare, e.g. from host-leaked string), strip it.
    const char* root = rt().arena ? rt().arena->rootfs : "";
    size_t rlen = s_strlen(root);
    if (rlen > 1 && s_strncmp(path, root, rlen) == 0 && (path[rlen] == '/' || path[rlen] == '\0')) {
        path = (path[rlen] == '\0') ? "/" : (path + rlen);
    }

    char cur[1024];
    char pending[1024];
    if (path[0] == '/') {
        s_strlcpy(cur, "/", sizeof(cur));
        s_strlcpy(pending, path + 1, sizeof(pending));
    } else {
        if (!get_dirfd_guest_path(dirfd, cur, sizeof(cur))) {
            return false;
        }
        s_strlcpy(pending, path, sizeof(pending));
    }

    int max_symlinks = 40;
    while (pending[0] != '\0') {
        // Skip leading slashes.
        size_t skip = 0;
        while (pending[skip] == '/') ++skip;
        if (skip > 0) {
            size_t rem = s_strlen(pending + skip);
            for (size_t i = 0; i <= rem; ++i) pending[i] = pending[skip + i];
        }
        if (pending[0] == '\0') break;

        // Extract next path component.
        char comp[256];
        size_t clen = 0;
        while (pending[clen] && pending[clen] != '/' && clen + 1 < sizeof(comp)) {
            comp[clen] = pending[clen];
            ++clen;
        }
        comp[clen] = '\0';

        bool has_more = (pending[clen] == '/');
        size_t next_start = clen;
        while (pending[next_start] == '/') ++next_start;
        bool trailing_slash = has_more && (pending[next_start] == '\0');
        char rest[1024];
        s_strlcpy(rest, pending + next_start, sizeof(rest));

        if (s_strcmp(comp, ".") == 0) {
            s_strlcpy(pending, rest, sizeof(pending));
            continue;
        }
        if (s_strcmp(comp, "..") == 0) {
            size_t len = s_strlen(cur);
            if (len > 1) {
                while (len > 1 && cur[len - 1] != '/') --len;
                if (len > 1) --len;
                cur[len] = '\0';
            }
            s_strlcpy(pending, rest, sizeof(pending));
            continue;
        }

        // Save previous dir in case of relative symlink.
        char prev_dir[1024];
        s_strlcpy(prev_dir, cur, sizeof(prev_dir));

        if (s_strcmp(cur, "/") != 0) s_strlcat(cur, "/", sizeof(cur));
        s_strlcat(cur, comp, sizeof(cur));

        // Do not symlink-walk host passthrough trees (/proc, /dev/fd, etc.).
        if (is_host_passthrough_path(cur)) {
            if (rest[0] != '\0') {
                s_strlcat(cur, "/", sizeof(cur));
                s_strlcat(cur, rest, sizeof(cur));
            }
            break;
        }

        bool is_last = (rest[0] == '\0') && !trailing_slash;
        if (!is_last || follow_last_symlink) {
            char hpath[1024];
            build_host_path(cur, hpath, sizeof(hpath));
            char linkbuf[1024];
            long ln = raw_sys4(SYS_readlinkat, AT_FDCWD, reinterpret_cast<long>(hpath),
                               reinterpret_cast<long>(linkbuf), sizeof(linkbuf) - 1);
            if (ln > 0) {
                if (--max_symlinks < 0) return false;
                linkbuf[ln] = '\0';
                char new_pending[1024];
                if (linkbuf[0] == '/') {
                    s_strlcpy(cur, "/", sizeof(cur));
                    s_strlcpy(new_pending, linkbuf + 1, sizeof(new_pending));
                } else {
                    s_strlcpy(cur, prev_dir, sizeof(cur));
                    s_strlcpy(new_pending, linkbuf, sizeof(new_pending));
                }
                if (rest[0] != '\0') {
                    s_strlcat(new_pending, "/", sizeof(new_pending));
                    s_strlcat(new_pending, rest, sizeof(new_pending));
                }
                s_strlcpy(pending, new_pending, sizeof(pending));
                continue;
            }
        }
        s_strlcpy(pending, rest, sizeof(pending));
    }

    s_strlcpy(out.guest_path, cur, sizeof(out.guest_path));
    // Hide flattened debug ART duplicate classpath fragments and simulator-only Thread radio feature.
    if (has_prefix(out.guest_path, "/apex/com.android.art.debug/etc/classpaths") ||
        has_prefix(out.guest_path, "/apex/com.android.hardware.threadnetwork-simulation-rcp/etc/permissions")) {
        return false;
    }
    classify_guest_path(out.guest_path, out);
    return true;
}

long vfs_open_virtual(const ResolvedPath& rp, int flags) {
    int cloexec = (flags & O_CLOEXEC) ? EFD_CLOEXEC : 0;
    switch (rp.kind) {
        case VPATH_ASHMEM: {
            unsigned int mflags = (flags & O_CLOEXEC) ? MFD_CLOEXEC : 0;
            long fd = raw_sys2(SYS_memfd_create, reinterpret_cast<long>("ashmem"), mflags);
            if (fd < 0) return fd;
            if (auto* v = vfd_get(static_cast<int>(fd))) {
                s_memset(v, 0, sizeof(*v));
                v->kind = VFD_ASHMEM;
            }
            return fd;
        }
        case VPATH_SELINUX: {
            long fd = raw_sys2(SYS_eventfd2, 0, cloexec);
            if (fd < 0) return fd;
            if (auto* v = vfd_get(static_cast<int>(fd))) {
                s_memset(v, 0, sizeof(*v));
                if (s_strcmp(rp.guest_path, "/sys/fs/selinux/status") == 0) {
                    v->kind = VFD_SELINUX_STATUS;
                } else if (s_strcmp(rp.guest_path, "/sys/fs/selinux/policyvers") == 0) {
                    v->kind = VFD_SELINUX_POLICYVERS;
                } else {
                    v->kind = VFD_SELINUX_ENFORCE;
                }
            }
            return fd;
        }
        case VPATH_PROC_ATTR: {
            long fd = raw_sys2(SYS_eventfd2, 0, cloexec);
            if (fd < 0) return fd;
            if (auto* v = vfd_get(static_cast<int>(fd))) {
                s_memset(v, 0, sizeof(*v));
                v->kind = VFD_SELINUX_ATTR;
            }
            return fd;
        }
        case VPATH_STATIC_TEXT: {
            long fd = raw_sys2(SYS_eventfd2, 0, cloexec);
            if (fd < 0) return fd;
            if (auto* v = vfd_get(static_cast<int>(fd))) {
                s_memset(v, 0, sizeof(*v));
                v->kind = VFD_STATIC_TEXT;
                if (s_strcmp(rp.guest_path, "/proc/net/psched") == 0) {
                    v->static_text = "000003e8 00000040 000f4240 3b9aca00\n";
                } else if (s_strcmp(rp.guest_path, "/proc/filesystems") == 0) {
                    v->static_text = "nodev\tsysfs\nnodev\ttmpfs\nnodev\tproc\n\text4\n";
                } else if (s_strcmp(rp.guest_path, "/proc/loadavg") == 0) {
                    v->static_text = "0.10 0.10 0.10 1/64 100\n";
                } else if (s_strcmp(rp.guest_path, "/proc/swaps") == 0) {
                    v->static_text = "Filename\t\t\t\tType\t\tSize\t\tUsed\t\tPriority\n";
                } else if (s_strcmp(rp.guest_path, "/proc/version") == 0) {
                    v->static_text = "Linux version 6.6.56-smartisan-container (clang) #1 SMP PREEMPT\n";
                } else if (has_prefix(rp.guest_path, "/proc/pressure/")) {
                    v->static_text =
                        "some avg10=0.00 avg60=0.00 avg300=0.00 total=0\n"
                        "full avg10=0.00 avg60=0.00 avg300=0.00 total=0\n";
                } else {
                    v->static_text = "";
                }
            }
            return fd;
        }
        case VPATH_KMSG: {
            long fd = raw_sys4(SYS_openat, AT_FDCWD, reinterpret_cast<long>("/dev/null"),
                               flags & ~(O_CREAT | O_EXCL), 0);
            if (fd >= 0) {
                if (auto* v = vfd_get(static_cast<int>(fd))) {
                    s_memset(v, 0, sizeof(*v));
                    v->kind = VFD_KMSG;
                }
            }
            return fd;
        }
        case VPATH_INPUT: {
            int sflags = SOCK_DGRAM | ((flags & O_CLOEXEC) ? SOCK_CLOEXEC : 0) |
                         ((flags & O_NONBLOCK) ? SOCK_NONBLOCK : 0);
            long fd = raw_sys3(SYS_socket, AF_UNIX, sflags, 0);
            if (fd < 0) return fd;
            if (rt().arena) {
                struct sockaddr_un addr{};
                addr.sun_family = AF_UNIX;
                addr.sun_path[0] = '\0';
                int n = snprintf(addr.sun_path + 1, sizeof(addr.sun_path) - 1,
                                 "smtrt_%u_evdev0", rt().arena->container_id);
                if (n > 0) {
                    socklen_t slen = static_cast<socklen_t>(
                        offsetof(struct sockaddr_un, sun_path) + 1 + n);
                    if ((flags & O_ACCMODE) == O_WRONLY) {
                        long cr = raw_sys3(SYS_connect, fd, reinterpret_cast<long>(&addr), slen);
                        if (cr < 0) {
                            raw_sys1(SYS_close, fd);
                            return cr;
                        }
                    } else {
                        raw_sys3(SYS_bind, fd, reinterpret_cast<long>(&addr), slen);
                    }
                }
            }
            if (auto* v = vfd_get(static_cast<int>(fd))) {
                s_memset(v, 0, sizeof(*v));
                v->kind = VFD_INPUT;
            }
            return fd;
        }
        default:
            return -ENOENT;
    }
}

size_t vfs_translate_unix_sock(const char* guest_sock_path, char* abstract_out, size_t max_len) {
    if (!guest_sock_path || guest_sock_path[0] == '\0' || !rt().arena) return 0;
    // Normalize guest path if relative.
    char norm[256];
    if (guest_sock_path[0] == '/') {
        s_strlcpy(norm, guest_sock_path, sizeof(norm));
    } else {
        s_strlcpy(norm, "/", sizeof(norm));
        s_strlcat(norm, guest_sock_path, sizeof(norm));
    }
    abstract_out[0] = '\0';
    int n = snprintf(abstract_out + 1, max_len - 1, "smtrt_%u:%s",
                     rt().arena->container_id, norm);
    if (n <= 0) return 0;
    size_t total = 1 + static_cast<size_t>(n);
    if (total > max_len) total = max_len;
    return total;
}

}  // namespace smtrt
