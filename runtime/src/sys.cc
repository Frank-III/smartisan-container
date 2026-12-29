#include "sys.h"
#include "arena.h"
#include "binder.h"
#include "common.h"
#include "loader.h"
#include "netlink.h"
#include "seccomp.h"
#include "vfs.h"

#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <linux/capability.h>
#include <linux/input.h>
#include <linux/magic.h>
#include <sched.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <sys/utsname.h>
#include <ucontext.h>
#include <unistd.h>

// Ashmem ioctls (matching uapi/linux/ashmem.h)
namespace {
constexpr unsigned int ASHMEM_NAME_LEN = 256;
#define ASHMEM_SET_NAME _IOW(0x77, 1, char[ASHMEM_NAME_LEN])
#define ASHMEM_GET_NAME _IOR(0x77, 2, char[ASHMEM_NAME_LEN])
#define ASHMEM_SET_SIZE _IOW(0x77, 3, size_t)
#define ASHMEM_GET_SIZE _IO(0x77, 4)
#define ASHMEM_SET_PROT_MASK _IOW(0x77, 5, unsigned long)
#define ASHMEM_GET_PROT_MASK _IO(0x77, 6)
#define ASHMEM_PIN _IOW(0x77, 7, uint32_t[2])
#define ASHMEM_UNPIN _IOW(0x77, 8, uint32_t[2])
#define ASHMEM_GET_PIN_STATUS _IO(0x77, 9)
#define ASHMEM_PURGE_ALL_CACHES _IO(0x77, 10)
}  // namespace

namespace smtrt {

static long try_open_virtual_proc_status(const char* gp, int flags) {
    if (!gp || !rt().arena || s_strncmp(gp, "/proc/", 6) != 0) return -1;
    const char* p = gp + 6;
    int32_t pid = 0;
    if (s_strcmp(p, "self/status") == 0) {
        pid = static_cast<int32_t>(raw_sys0(SYS_getpid));
    } else {
        const char* q = p;
        while (*q >= '0' && *q <= '9') {
            pid = pid * 10 + (*q - '0');
            ++q;
        }
        if (q == p || s_strcmp(q, "/status") != 0 || pid <= 0) return -1;
    }

    uint32_t uid = 0, euid = 0, suid = 0, gid = 0, egid = 0, sgid = 0;
    bool found = false;
    for (uint32_t i = 0; i < MAX_PROCS; ++i) {
        if (rt().arena->procs[i].host_pid.load(std::memory_order_relaxed) == pid) {
            uid = rt().arena->procs[i].uid;
            euid = rt().arena->procs[i].euid;
            suid = rt().arena->procs[i].suid;
            gid = rt().arena->procs[i].gid;
            egid = rt().arena->procs[i].egid;
            sgid = rt().arena->procs[i].sgid;
            found = true;
            break;
        }
    }
    if (!found) return -1;

    long rfd = raw_sys4(SYS_openat, AT_FDCWD, reinterpret_cast<long>(gp), O_RDONLY | O_CLOEXEC, 0);
    if (rfd < 0) return rfd;
    char raw[4096];
    long rn = raw_sys3(SYS_read, rfd, reinterpret_cast<long>(raw), sizeof(raw) - 1);
    raw_sys1(SYS_close, rfd);
    if (rn <= 0) return -ENOENT;
    raw[rn] = '\0';

    char out[4096];
    size_t olen = 0;
    const char* cur = raw;
    const char* end = raw + rn;
    while (cur < end && olen + 96 < sizeof(out)) {
        const char* nl = cur;
        while (nl < end && *nl != '\n') ++nl;
        size_t llen = static_cast<size_t>(nl - cur) + (nl < end ? 1 : 0);
        if (llen >= 4 && s_strncmp(cur, "Uid:", 4) == 0) {
            int n = snprintf(out + olen, sizeof(out) - olen, "Uid:\t%u\t%u\t%u\t%u\n",
                             uid, euid, suid, euid);
            if (n > 0) olen += static_cast<size_t>(n);
        } else if (llen >= 4 && s_strncmp(cur, "Gid:", 4) == 0) {
            int n = snprintf(out + olen, sizeof(out) - olen, "Gid:\t%u\t%u\t%u\t%u\n",
                             gid, egid, sgid, egid);
            if (n > 0) olen += static_cast<size_t>(n);
        } else if (olen + llen < sizeof(out)) {
            s_memcpy(out + olen, cur, llen);
            olen += llen;
        }
        cur += llen;
    }

    unsigned int mflags = (flags & O_CLOEXEC) ? MFD_CLOEXEC : 0;
    long mfd = raw_sys2(SYS_memfd_create, reinterpret_cast<long>("proc_status"), mflags);
    if (mfd < 0) return mfd;
    (void)raw_sys3(SYS_write, mfd, reinterpret_cast<long>(out), static_cast<long>(olen));
    (void)raw_sys3(SYS_lseek, mfd, 0, SEEK_SET);
    vfd_clear(static_cast<int>(mfd));
    return mfd;
}

static long handle_openat(int dirfd, const char* path, int flags, mode_t mode) {
    if (!path) return -EFAULT;
    bool follow = !(flags & O_NOFOLLOW);
    ResolvedPath rp;
    if (!vfs_resolve(dirfd, path, follow, rp)) return -ENOENT;

    dbg_fmt("[sys] openat(%s) -> kind=%d host=%s\n", path, static_cast<int>(rp.kind), rp.host_path);

    if (rp.kind == VPATH_PASSTHROUGH && s_strncmp(rp.guest_path, "/proc/", 6) == 0) {
        long psfd = try_open_virtual_proc_status(rp.guest_path, flags);
        if (psfd >= 0) return psfd;
    }

    if (rp.kind == VPATH_BINDER) {
        return binder_open(rp.binder_domain, flags);
    }
    if (rp.kind == VPATH_ASHMEM || rp.kind == VPATH_SELINUX ||
        rp.kind == VPATH_PROC_ATTR || rp.kind == VPATH_KMSG || rp.kind == VPATH_INPUT) {
        return vfs_open_virtual(rp, flags);
    }
    int open_flags = flags;
    mode_t open_mode = mode;
    if ((flags & (O_WRONLY | O_RDWR)) != 0 &&
        (s_strncmp(rp.guest_path, "/sys/fs/cgroup/", 15) == 0 ||
         s_strncmp(rp.guest_path, "/dev/cpuctl/", 12) == 0 ||
         s_strncmp(rp.guest_path, "/dev/cpuset/", 12) == 0 ||
         s_strncmp(rp.guest_path, "/dev/blkio/", 11) == 0 ||
         s_strncmp(rp.guest_path, "/acct/", 6) == 0)) {
        open_flags |= O_CREAT;
        if (open_mode == 0) open_mode = 0666;
    }
    long fd = raw_sys4(SYS_openat, AT_FDCWD, reinterpret_cast<long>(rp.host_path), open_flags, open_mode);
    if (fd >= 0) {
        vfd_clear(static_cast<int>(fd));
    }
    return fd;
}

static long handle_execve(const char* path, char* const argv[], char* const envp[],
                          ExecRedirect& redirect) {
    if (!path) return -EFAULT;
    dbg_fmt("[sys] execve(%s)\n", path);
    ExecResult er = loader_exec_in_place(path, argv, envp);
    if (!er.ok) return er.err;
    proc_set_current_comm(path);
    redirect.active = true;
    redirect.pc = er.entry_pc;
    redirect.sp = er.entry_sp;
    return 0;
}

static long handle_ioctl(int fd, unsigned long req, unsigned long arg) {
    VfdEntry* v = vfd_get(fd);
    if (v && v->kind == VFD_BINDER) {
        return binder_ioctl(fd, req, arg);
    }
    if (v && v->kind == VFD_INPUT) {
        unsigned int type = _IOC_TYPE(req);
        unsigned int nr = _IOC_NR(req);
        unsigned int sz = _IOC_SIZE(req);
        void* p = reinterpret_cast<void*>(arg);
        if (type != 'E' || !p) return -ENOTTY;
        if (req == EVIOCGVERSION) {
            *reinterpret_cast<int*>(p) = EV_VERSION;
            return 0;
        }
        if (req == EVIOCGID) {
            auto* id = reinterpret_cast<struct input_id*>(p);
            s_memset(id, 0, sizeof(*id));
            id->bustype = BUS_VIRTUAL;
            id->vendor = 0x18d1;
            id->product = 0x534d;
            id->version = 1;
            return 0;
        }
        if (nr == 0x06) {  // EVIOCGNAME
            const char* name = "Smartisan Virtual Touch";
            size_t n = s_strlen(name) + 1;
            if (n > sz) n = sz;
            s_memcpy(p, name, n);
            return static_cast<long>(n);
        }
        if (nr == 0x07) {  // EVIOCGPHYS
            const char* phys = "virtual/input0";
            size_t n = s_strlen(phys) + 1;
            if (n > sz) n = sz;
            s_memcpy(p, phys, n);
            return static_cast<long>(n);
        }
        if (nr == 0x08) {  // EVIOCGUNIQ
            const char* uniq = "smartisan-touch-0";
            size_t n = s_strlen(uniq) + 1;
            if (n > sz) n = sz;
            s_memcpy(p, uniq, n);
            return static_cast<long>(n);
        }
        if (nr == 0x09) {  // EVIOCGPROP
            s_memset(p, 0, sz);
            auto* b = static_cast<uint8_t*>(p);
            if (sz > 0) b[0] = (1u << INPUT_PROP_DIRECT);
            return static_cast<long>(sz);
        }
        if (nr == 0x0a) {  // EVIOCGMTSLOTS(len)
            if (sz >= sizeof(uint32_t)) {
                auto* vals = reinterpret_cast<int32_t*>(p);
                uint32_t code = static_cast<uint32_t>(vals[0]);
                size_t count = (sz - sizeof(uint32_t)) / sizeof(int32_t);
                for (size_t i = 0; i < count; ++i) {
                    vals[1 + i] = (code == ABS_MT_TRACKING_ID) ? -1 : 0;
                }
            }
            return 0;
        }
        if (nr == 0x18 || nr == 0x19 || nr == 0x1b) {  // EVIOCGKEY / EVIOCGLED / EVIOCGSW
            s_memset(p, 0, sz);
            return static_cast<long>(sz);
        }
        if (nr >= 0x20 && nr < 0x40) {  // EVIOCGBIT(ev, len)
            unsigned int ev = nr - 0x20;
            s_memset(p, 0, sz);
            auto set_bit = [&](unsigned int bit) {
                if (bit / 8 < sz) static_cast<uint8_t*>(p)[bit / 8] |= static_cast<uint8_t>(1u << (bit % 8));
            };
            if (ev == 0) {
                set_bit(EV_SYN);
                set_bit(EV_KEY);
                set_bit(EV_ABS);
            } else if (ev == EV_KEY) {
                set_bit(BTN_TOUCH);
                set_bit(KEY_BACK);
                set_bit(KEY_HOMEPAGE);
                set_bit(KEY_HOME);
                set_bit(KEY_APPSELECT);
                set_bit(KEY_POWER);
            } else if (ev == EV_ABS) {
                set_bit(ABS_MT_SLOT);
                set_bit(ABS_MT_TRACKING_ID);
                set_bit(ABS_MT_POSITION_X);
                set_bit(ABS_MT_POSITION_Y);
                set_bit(ABS_MT_TOUCH_MAJOR);
                set_bit(ABS_MT_PRESSURE);
            }
            return static_cast<long>(sz);
        }
        if (nr >= 0x40 && nr < 0x80) {  // EVIOCGABS(abs)
            unsigned int abs_code = nr - 0x40;
            auto* info = reinterpret_cast<struct input_absinfo*>(p);
            s_memset(info, 0, sizeof(*info));
            uint32_t w = rt().arena ? rt().arena->screen_width : 1080;
            uint32_t h = rt().arena ? rt().arena->screen_height : 2340;
            if (abs_code == ABS_MT_POSITION_X) {
                info->maximum = static_cast<int32_t>(w - 1);
            } else if (abs_code == ABS_MT_POSITION_Y) {
                info->maximum = static_cast<int32_t>(h - 1);
            } else if (abs_code == ABS_MT_SLOT) {
                info->maximum = 9;
            } else if (abs_code == ABS_MT_TRACKING_ID) {
                info->maximum = 65535;
            } else if (abs_code == ABS_MT_TOUCH_MAJOR || abs_code == ABS_MT_PRESSURE) {
                info->maximum = 255;
            }
            return 0;
        }
        if (req == EVIOCSCLOCKID) {
            return 0;
        }
        return -ENOTTY;
    }
    if (v && v->kind == VFD_ASHMEM) {
        switch (req) {
            case ASHMEM_SET_NAME:
                if (arg) s_strlcpy(v->ashmem_name, reinterpret_cast<const char*>(arg),
                                   sizeof(v->ashmem_name));
                return 0;
            case ASHMEM_GET_NAME:
                if (arg) s_strlcpy(reinterpret_cast<char*>(arg), v->ashmem_name, ASHMEM_NAME_LEN);
                return 0;
            case ASHMEM_SET_SIZE:
                v->ashmem_size = static_cast<size_t>(arg);
                return raw_sys2(SYS_ftruncate, fd, static_cast<long>(arg));
            case ASHMEM_GET_SIZE:
                return static_cast<long>(v->ashmem_size);
            case ASHMEM_SET_PROT_MASK:
                return 0;
            case ASHMEM_GET_PROT_MASK:
                return PROT_READ | PROT_WRITE;
            case ASHMEM_PIN:
            case ASHMEM_UNPIN:
            case ASHMEM_GET_PIN_STATUS:
            case ASHMEM_PURGE_ALL_CACHES:
                return 0;
            default:
                return 0;
        }
    }
    // Prevent fs-verity ioctl SELinux AVC denials on app_data_file (VerityUtils.setUpFsverity).
    if (req == 0x40806685u /* FS_IOC_ENABLE_VERITY */ ||
        req == 0xc0046686u /* FS_IOC_MEASURE_VERITY */ ||
        req == 0xc0286687u /* FS_IOC_READ_VERITY_METADATA */) {
        return -EOPNOTSUPP;
    }
    return raw_sys3(SYS_ioctl, fd, static_cast<long>(req), static_cast<long>(arg));
}

static long handle_read(int fd, void* buf, size_t count) {
    VfdEntry* v = vfd_get(fd);
    if (v && v->kind == VFD_NETLINK) {
        return netlink_read(v, fd, buf, count);
    }
    if (v && (v->kind == VFD_SELINUX_ENFORCE || v->kind == VFD_SELINUX_ATTR ||
              v->kind == VFD_SELINUX_POLICYVERS || v->kind == VFD_STATIC_TEXT)) {
        const char* str = (v->kind == VFD_SELINUX_ENFORCE)
                              ? "0"
                              : (v->kind == VFD_SELINUX_POLICYVERS)
                                    ? "33"
                                    : (v->kind == VFD_STATIC_TEXT)
                                          ? (v->static_text ? v->static_text : "")
                                          : (proc_current() ? proc_current()->selinux_ctx : "u:r:su:s0");
        size_t len = s_strlen(str);
        if (v->read_offset >= len) return 0;
        size_t rem = len - v->read_offset;
        if (rem > count) rem = count;
        s_memcpy(buf, str + v->read_offset, rem);
        v->read_offset += rem;
        return static_cast<long>(rem);
    }
    return raw_sys3(SYS_read, fd, reinterpret_cast<long>(buf), static_cast<long>(count));
}

static long handle_write(int fd, const void* buf, size_t count) {
    VfdEntry* v = vfd_get(fd);
    if (v && v->kind == VFD_NETLINK) {
        return netlink_write(v, buf, count);
    }
    if (v && v->kind == VFD_SELINUX_ATTR) {
        if (ProcEntry* p = proc_current()) {
            size_t n = count < sizeof(p->selinux_ctx) - 1 ? count : sizeof(p->selinux_ctx) - 1;
            s_memcpy(p->selinux_ctx, buf, n);
            p->selinux_ctx[n] = '\0';
        }
        return static_cast<long>(count);
    }
    if (v && (v->kind == VFD_SELINUX_ENFORCE || v->kind == VFD_SELINUX_STATUS ||
              v->kind == VFD_STATIC_TEXT)) {
        return static_cast<long>(count);
    }
    return raw_sys3(SYS_write, fd, reinterpret_cast<long>(buf), static_cast<long>(count));
}

static long handle_unix_addr_call(long sys_nr, int fd, const struct sockaddr* addr, socklen_t len) {
    if (addr && len > offsetof(struct sockaddr_un, sun_path) && addr->sa_family == AF_UNIX) {
        const auto* un = reinterpret_cast<const struct sockaddr_un*>(addr);
        if (un->sun_path[0] != '\0') {
            char pathbuf[128];
            size_t plen = len - offsetof(struct sockaddr_un, sun_path);
            if (plen >= sizeof(pathbuf)) plen = sizeof(pathbuf) - 1;
            s_memcpy(pathbuf, un->sun_path, plen);
            pathbuf[plen] = '\0';

            struct sockaddr_un translated;
            s_memset(&translated, 0, sizeof(translated));
            translated.sun_family = AF_UNIX;
            size_t alen = vfs_translate_unix_sock(pathbuf, translated.sun_path,
                                                  sizeof(translated.sun_path));
            if (alen > 0) {
                socklen_t tlen = static_cast<socklen_t>(
                    offsetof(struct sockaddr_un, sun_path) + alen);
                long r = raw_sys3(sys_nr, fd, reinterpret_cast<long>(&translated), tlen);
                dbg_fmt("[sock] nr=%ld path=%s -> %s ret=%ld\n",
                        sys_nr, pathbuf, translated.sun_path + 1, r);
                return r;
            }
        }
    }
    return raw_sys3(sys_nr, fd, reinterpret_cast<long>(addr), len);
}

static bool is_ro_system_path(const char* gp) {
    if (!gp) return false;
    return s_strncmp(gp, "/system/", 8) == 0 ||
           s_strncmp(gp, "/system_ext/", 12) == 0 ||
           s_strncmp(gp, "/product/", 9) == 0 ||
           s_strncmp(gp, "/vendor/", 8) == 0 ||
           s_strncmp(gp, "/apex/", 6) == 0 ||
           s_strncmp(gp, "/odm/", 5) == 0;
}

static uint64_t fnv1a64(const char* s) {
    uint64_t h = 14695981039346656037ULL;
    while (*s) {
        h ^= static_cast<uint8_t>(*s++);
        h *= 1099511628211ULL;
    }
    return h ? h : 1ULL;
}

static void persist_virtual_chown_slot(const SharedArena* a, uint32_t slot,
                                       const SharedArena::ChownEntry& ent) {
    if (!a || !a->rootfs[0]) return;
    char vpath[640];
    s_strlcpy(vpath, a->rootfs, sizeof(vpath));
    s_strlcat(vpath, "/data/system/smt_vchown.bin", sizeof(vpath));
    long fd = raw_sys4(SYS_openat, AT_FDCWD, reinterpret_cast<long>(vpath),
                       O_WRONLY | O_CLOEXEC, 0600);
    if (fd < 0) return;
    off_t off = static_cast<off_t>(16u + static_cast<size_t>(slot) * sizeof(SharedArena::ChownEntry));
    (void)raw_sys4(SYS_pwrite64, fd, reinterpret_cast<long>(&ent),
                   static_cast<long>(sizeof(ent)), static_cast<long>(off));
    raw_sys1(SYS_close, fd);
}

void record_virtual_chown(const char* gp, uint32_t uid, uint32_t gid) {
    if (!gp || !gp[0] || !rt().arena) return;
    uint64_t h = fnv1a64(gp);
    auto* a = rt().arena;
    bool changed = false;
    uint32_t written_slot = 0;
    SharedArena::ChownEntry written_ent{};
    a->chown_lock.lock();
    uint32_t idx = static_cast<uint32_t>(h & (SharedArena::MAX_CHOWN_ENTRIES - 1));
    for (uint32_t step = 0; step < SharedArena::MAX_CHOWN_ENTRIES; ++step) {
        uint32_t slot = (idx + step) & (SharedArena::MAX_CHOWN_ENTRIES - 1);
        auto& e = a->chown_entries[slot];
        if (e.hash == 0 || e.hash == h) {
            if (e.hash == 0) {
                e.hash = h;
                e.uid = (uid == static_cast<uint32_t>(-1)) ? 0 : uid;
                e.gid = (gid == static_cast<uint32_t>(-1)) ? 0 : gid;
                changed = true;
            } else {
                uint32_t new_uid = (uid != static_cast<uint32_t>(-1)) ? uid : e.uid;
                uint32_t new_gid = (gid != static_cast<uint32_t>(-1)) ? gid : e.gid;
                if (new_uid != e.uid || new_gid != e.gid) {
                    e.uid = new_uid;
                    e.gid = new_gid;
                    changed = true;
                }
            }
            if (changed) {
                written_slot = slot;
                written_ent = e;
            }
            break;
        }
    }
    a->chown_lock.unlock();
    if (changed) {
        persist_virtual_chown_slot(a, written_slot, written_ent);
    }
}

static bool lookup_virtual_chown(const char* gp, uint32_t& uid, uint32_t& gid) {
    if (!gp || !gp[0] || !rt().arena) return false;
    uint64_t h = fnv1a64(gp);
    auto* a = rt().arena;
    uint32_t idx = static_cast<uint32_t>(h & (SharedArena::MAX_CHOWN_ENTRIES - 1));
    for (uint32_t step = 0; step < 128; ++step) {
        const auto& e = a->chown_entries[(idx + step) & (SharedArena::MAX_CHOWN_ENTRIES - 1)];
        if (e.hash == 0) return false;
        if (e.hash == h) {
            uid = e.uid;
            gid = e.gid;
            return true;
        }
    }
    return false;
}

static bool fd_to_guest_path(int fd, char* gbuf, size_t gsize) {
    char pfd[64], hbuf[1024];
    snprintf(pfd, sizeof(pfd), "/proc/self/fd/%d", fd);
    long n = raw_sys4(SYS_readlinkat, AT_FDCWD, reinterpret_cast<long>(pfd),
                      reinterpret_cast<long>(hbuf), sizeof(hbuf) - 1);
    if (n <= 0) return false;
    hbuf[n] = '\0';
    return vfs_host_to_guest(hbuf, gbuf, gsize);
}

static void normalize_guest_stat(struct stat* st, const char* gp = nullptr) {
    if (!st) return;
    st->st_uid = 0;
    st->st_gid = 0;
    if (gp && rt().arena && s_strncmp(gp, "/proc/", 6) == 0 && gp[6] >= '0' && gp[6] <= '9') {
        int32_t pid = 0;
        const char* q = gp + 6;
        while (*q >= '0' && *q <= '9') {
            pid = pid * 10 + (*q - '0');
            ++q;
        }
        if (pid > 0 && (*q == '\0' || *q == '/')) {
            for (uint32_t i = 0; i < MAX_PROCS; ++i) {
                if (rt().arena->procs[i].host_pid.load(std::memory_order_relaxed) == pid) {
                    st->st_uid = rt().arena->procs[i].uid;
                    st->st_gid = rt().arena->procs[i].gid;
                    break;
                }
            }
        }
    } else if (gp) {
        uint32_t vuid = 0, vgid = 0;
        if (lookup_virtual_chown(gp, vuid, vgid)) {
            st->st_uid = vuid;
            st->st_gid = vgid;
        }
    }
    if (is_ro_system_path(gp)) {
        st->st_mode &= ~static_cast<mode_t>(0222);
    }
}

static bool virtual_clat_bpf_stat(const char* gp, struct stat* st) {
    if (!gp || !st) return false;
    if (s_strcmp(gp, "/apex/com.android.tethering/bin/for-system") == 0) {
        s_memset(st, 0, sizeof(*st));
        st->st_mode = S_IFDIR | 0750;
        st->st_uid = 1029;
        st->st_gid = 1000;
        return true;
    }
    if (s_strcmp(gp, "/apex/com.android.tethering/bin/for-system/clatd") == 0) {
        s_memset(st, 0, sizeof(*st));
        st->st_mode = S_IFREG | S_ISUID | S_ISGID | 0755;
        st->st_uid = 1029;
        st->st_gid = 1029;
        return true;
    }
    if (s_strcmp(gp, "/sys/fs/bpf") == 0 || s_strcmp(gp, "/sys/fs/bpf/net_shared") == 0) {
        s_memset(st, 0, sizeof(*st));
        st->st_mode = S_IFDIR | 01777;
        st->st_uid = 0;
        st->st_gid = 0;
        return true;
    }
    if (s_strncmp(gp, "/sys/fs/bpf/net_shared/prog_", 28) == 0) {
        s_memset(st, 0, sizeof(*st));
        st->st_mode = S_IFREG | 0440;
        st->st_uid = 0;
        st->st_gid = 1000;
        return true;
    }
    if (s_strncmp(gp, "/sys/fs/bpf/net_shared/map_", 27) == 0) {
        s_memset(st, 0, sizeof(*st));
        st->st_mode = S_IFREG | 0660;
        st->st_uid = 0;
        st->st_gid = 1000;
        return true;
    }
    return false;
}

// Lightweight in-memory virtual BPF map emulator for Android 17 Connectivity/NetworkStats.
struct VirtualBpfMapSpec {
    const char* name;
    uint32_t type;
    uint32_t key_size;
    uint32_t value_size;
    uint32_t max_entries;
};
static const VirtualBpfMapSpec kBpfMaps[] = {
    {"map_clatd_clat_ingress6_map", 1, 36, 24, 16},
    {"map_clatd_clat_egress4_map", 1, 8, 56, 16},
    {"map_dscpPolicy_socket_policy_cache_map", 6, 4, 44, 32},
    {"map_dscpPolicy_ipv4_dscp_policies_map", 2, 4, 48, 16},
    {"map_dscpPolicy_ipv6_dscp_policies_map", 2, 4, 48, 16},
    {"map_netd_configuration_map", 2, 4, 4, 2},
    {"map_netd_blocked_ports_map", 2, 4, 8, 1024},
    {"map_netd_cookie_tag_map", 1, 8, 8, 10000},
    {"map_netd_uid_counterset_map", 1, 4, 1, 20000},
    {"map_netd_app_uid_stats_map", 1, 4, 32, 10000},
    {"map_netd_stats_map_A", 1, 16, 32, 5000},
    {"map_netd_stats_map_B", 1, 16, 32, 5000},
    {"map_netd_iface_stats_map", 1, 4, 32, 1000},
    {"map_netd_uid_owner_map", 1, 4, 8, 20000},
    {"map_netd_uid_permission_map", 1, 4, 1, 6000},
    {"map_netd_uid_permission_chunk_map", 1, 4, 1024, 900},
    {"map_netd_ingress_discard_map", 1, 16, 8, 100},
    {"map_netd_netd_pid_map", 2, 4, 4, 1},
    {"map_netd_lock_array_test_map", 2, 4, 1, 1},
    {"map_netd_lock_hash_test_map", 1, 4, 1, 1},
    {"map_netd_iface_index_name_map", 1, 4, 16, 1000},
    {"map_netd_packet_trace_enabled_map", 2, 4, 1, 1},
    {"map_netd_packet_trace_ringbuf", 27, 0, 0, 32768},
    {"map_netd_data_saver_enabled_map", 2, 4, 1, 1},
    {"map_netd_local_net_access_map", 11, 28, 1, 1000},
    {"map_netd_local_net_blocked_uid_map", 1, 4, 1, 1000},
    {"map_netd_local_net_uid_host_allowlist_map", 11, 28, 1, 1000},
    {"map_netd_uid_migration_enabled_map", 2, 4, 1, 1},
    {"map_netd_permission_propagation_enabled_map", 2, 4, 1, 1},
    {"map_netd_local_net_note_op_ringbuf", 27, 0, 0, 4096},
    {"map_netd_local_net_note_op_cache_map", 9, 4, 4, 100},
    {"map_netd_local_net_note_op_enabled_map", 2, 4, 1, 1},
    {"map_netd_local_net_cache_generation_id_map", 2, 4, 8, 1},
    {"map_netd_loopback_access_ringbuf", 27, 0, 0, 8192},
    {"map_netd_loopback_access_cache_map", 9, 12, 8, 100},
    {"map_netd_loopback_access_metrics_enabled_map", 2, 4, 1, 1},
    {"map_netd_loopback_checks_enabled_map", 2, 4, 1, 1},
    {"map_netd_l4s_conn_counter", 2, 4, 4, 1},
    {"map_netd_l4s_accecn_enabled_map", 2, 4, 1, 1},
    {"map_offload_tether_error_map", 2, 4, 4, 31},
    {"map_offload_tether_stats_map", 1, 4, 48, 16},
    {"map_offload_tether_limit_map", 1, 4, 8, 16},
    {"map_offload_tether_downstream6_map", 1, 28, 20, 64},
    {"map_offload_tether_downstream64_map", 1, 48, 40, 1024},
    {"map_offload_tether_upstream6_map", 1, 24, 20, 64},
    {"map_offload_tether_downstream4_map", 1, 24, 64, 1024},
    {"map_offload_tether_upstream4_map", 1, 24, 64, 1024},
    {"map_offload_tether_dev_map", 25, 4, 4, 64},
    {"map_test_kernel_stats_map", 2, 4, 4, 8},
    {"map_gpuMem_gpu_mem_total_map", 1, 8, 8, 1024},
};

struct VirtualBpfKv {
    bool used;
    uint8_t key[64];
    uint8_t val[64];
};
struct VirtualBpfFd {
    int fd;
    uint32_t type;
    uint32_t key_size;
    uint32_t value_size;
    uint32_t max_entries;
    VirtualBpfKv kv[16];
};
static VirtualBpfFd g_bpf_fds[64];

static bool bytes_eq(const void* a, const void* b, size_t n) {
    const auto* pa = static_cast<const uint8_t*>(a);
    const auto* pb = static_cast<const uint8_t*>(b);
    for (size_t i = 0; i < n; ++i) {
        if (pa[i] != pb[i]) return false;
    }
    return true;
}

static VirtualBpfFd* bpf_fd_find(int fd) {
    if (fd <= 0) return nullptr;
    for (auto& b : g_bpf_fds) {
        if (b.fd == fd) return &b;
    }
    return nullptr;
}

static void bpf_fd_close(int fd) {
    if (VirtualBpfFd* b = bpf_fd_find(fd)) {
        b->fd = 0;
    }
}

static long handle_bpf(int cmd, uintptr_t attr_addr, uint32_t size) {
    if (!attr_addr || size < 8) return -EINVAL;
    if (cmd == 7) {  // BPF_OBJ_GET
        uint64_t p_addr = 0;
        s_memcpy(&p_addr, reinterpret_cast<const void*>(attr_addr), sizeof(p_addr));
        const char* bp = reinterpret_cast<const char*>(static_cast<uintptr_t>(p_addr));
        if (!bp || s_strncmp(bp, "/sys/fs/bpf/memevents/", 22) == 0) return -ENOENT;
        const char* base = bp;
        for (const char* s = bp; *s; ++s) {
            if (*s == '/') base = s + 1;
        }
        uint32_t mtype = 1, ksz = 4, vsz = 4, maxe = 16;
        bool matched = false;
        for (const auto& sp : kBpfMaps) {
            if (s_strcmp(base, sp.name) == 0) {
                mtype = sp.type;
                ksz = sp.key_size;
                vsz = sp.value_size;
                maxe = sp.max_entries;
                matched = true;
                break;
            }
        }
        if (!matched && s_strncmp(bp, "/sys/fs/bpf/net", 15) != 0 &&
            s_strncmp(bp, "/sys/fs/bpf/tethering", 21) != 0) {
            return -ENOENT;
        }
        long fd = raw_sys2(SYS_memfd_create, reinterpret_cast<long>("smtbpf"), MFD_CLOEXEC);
        if (fd < 0) return fd;
        off_t msz = (mtype == 27) ? static_cast<off_t>(8192 + 2u * maxe) : 8192;
        raw_sys2(SYS_ftruncate, fd, msz);
        for (auto& b : g_bpf_fds) {
            if (b.fd == 0 || b.fd == static_cast<int>(fd)) {
                s_memset(&b, 0, sizeof(b));
                b.fd = static_cast<int>(fd);
                b.type = mtype;
                b.key_size = ksz;
                b.value_size = vsz;
                b.max_entries = maxe;
                break;
            }
        }
        return fd;
    }
    if (cmd == 15) {  // BPF_OBJ_GET_INFO_BY_FD
        uint32_t bfd = 0, info_len = 0;
        uint64_t info_ptr = 0;
        s_memcpy(&bfd, reinterpret_cast<const void*>(attr_addr), 4);
        s_memcpy(&info_len, reinterpret_cast<const void*>(attr_addr + 4), 4);
        s_memcpy(&info_ptr, reinterpret_cast<const void*>(attr_addr + 8), 8);
        VirtualBpfFd* b = bpf_fd_find(static_cast<int>(bfd));
        if (!b || !info_ptr) return -EBADF;
        uint32_t hdr[6] = {b->type, static_cast<uint32_t>(b->fd), b->key_size, b->value_size,
                           b->max_entries, 0};
        size_t n = (info_len < sizeof(hdr)) ? info_len : sizeof(hdr);
        s_memset(reinterpret_cast<void*>(static_cast<uintptr_t>(info_ptr)), 0, info_len);
        s_memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(info_ptr)), hdr, n);
        return 0;
    }
    if (cmd == 2) {  // BPF_MAP_UPDATE_ELEM
        uint32_t mfd = 0;
        uint64_t kptr = 0, vptr = 0;
        s_memcpy(&mfd, reinterpret_cast<const void*>(attr_addr), 4);
        s_memcpy(&kptr, reinterpret_cast<const void*>(attr_addr + 8), 8);
        s_memcpy(&vptr, reinterpret_cast<const void*>(attr_addr + 16), 8);
        VirtualBpfFd* b = bpf_fd_find(static_cast<int>(mfd));
        if (!b) return -EBADF;
        if (kptr && vptr && b->key_size <= 64 && b->value_size <= 64) {
            const void* kp = reinterpret_cast<const void*>(static_cast<uintptr_t>(kptr));
            const void* vp = reinterpret_cast<const void*>(static_cast<uintptr_t>(vptr));
            int free_i = -1;
            for (int i = 0; i < 16; ++i) {
                if (b->kv[i].used && bytes_eq(b->kv[i].key, kp, b->key_size)) {
                    s_memcpy(b->kv[i].val, vp, b->value_size);
                    return 0;
                }
                if (!b->kv[i].used && free_i < 0) free_i = i;
            }
            if (free_i >= 0) {
                b->kv[free_i].used = true;
                s_memcpy(b->kv[free_i].key, kp, b->key_size);
                s_memcpy(b->kv[free_i].val, vp, b->value_size);
            }
        }
        return 0;
    }
    if (cmd == 1) {  // BPF_MAP_LOOKUP_ELEM
        uint32_t mfd = 0;
        uint64_t kptr = 0, vptr = 0;
        s_memcpy(&mfd, reinterpret_cast<const void*>(attr_addr), 4);
        s_memcpy(&kptr, reinterpret_cast<const void*>(attr_addr + 8), 8);
        s_memcpy(&vptr, reinterpret_cast<const void*>(attr_addr + 16), 8);
        VirtualBpfFd* b = bpf_fd_find(static_cast<int>(mfd));
        if (!b || !vptr) return -EBADF;
        void* vp = reinterpret_cast<void*>(static_cast<uintptr_t>(vptr));
        if (kptr && b->key_size <= 64 && b->value_size <= 64) {
            const void* kp = reinterpret_cast<const void*>(static_cast<uintptr_t>(kptr));
            for (int i = 0; i < 16; ++i) {
                if (b->kv[i].used && bytes_eq(b->kv[i].key, kp, b->key_size)) {
                    s_memcpy(vp, b->kv[i].val, b->value_size);
                    return 0;
                }
            }
        }
        if (b->type == 2) {  // BPF_MAP_TYPE_ARRAY always has zero-initialized entries
            s_memset(vp, 0, b->value_size);
            return 0;
        }
        return -ENOENT;
    }
    if (cmd == 3) {  // BPF_MAP_DELETE_ELEM
        uint32_t mfd = 0;
        uint64_t kptr = 0;
        s_memcpy(&mfd, reinterpret_cast<const void*>(attr_addr), 4);
        s_memcpy(&kptr, reinterpret_cast<const void*>(attr_addr + 8), 8);
        VirtualBpfFd* b = bpf_fd_find(static_cast<int>(mfd));
        if (!b) return -EBADF;
        if (kptr && b->key_size <= 64) {
            const void* kp = reinterpret_cast<const void*>(static_cast<uintptr_t>(kptr));
            for (int i = 0; i < 16; ++i) {
                if (b->kv[i].used && bytes_eq(b->kv[i].key, kp, b->key_size)) {
                    b->kv[i].used = false;
                    return 0;
                }
            }
        }
        return -ENOENT;
    }
    if (cmd == 4) {  // BPF_MAP_GET_NEXT_KEY
        uint32_t mfd = 0;
        uint64_t kptr = 0, nkptr = 0;
        s_memcpy(&mfd, reinterpret_cast<const void*>(attr_addr), 4);
        s_memcpy(&kptr, reinterpret_cast<const void*>(attr_addr + 8), 8);
        s_memcpy(&nkptr, reinterpret_cast<const void*>(attr_addr + 16), 8);
        VirtualBpfFd* b = bpf_fd_find(static_cast<int>(mfd));
        if (!b || !nkptr || b->key_size > 64) return -ENOENT;
        void* nkp = reinterpret_cast<void*>(static_cast<uintptr_t>(nkptr));
        int start = 0;
        if (kptr) {
            const void* kp = reinterpret_cast<const void*>(static_cast<uintptr_t>(kptr));
            for (int i = 0; i < 16; ++i) {
                if (b->kv[i].used && bytes_eq(b->kv[i].key, kp, b->key_size)) {
                    start = i + 1;
                    break;
                }
            }
        }
        for (int i = start; i < 16; ++i) {
            if (b->kv[i].used) {
                s_memcpy(nkp, b->kv[i].key, b->key_size);
                return 0;
            }
        }
        return -ENOENT;
    }
    if (cmd == 24 || cmd == 25) {  // BPF_MAP_LOOKUP_BATCH / BPF_MAP_LOOKUP_AND_DELETE_BATCH
        // union bpf_attr.batch: in_batch(0), out_batch(8), keys(16), values(24), count(32), map_fd(36)
        if (size >= 36) {
            uint32_t zero = 0;
            s_memcpy(reinterpret_cast<void*>(attr_addr + 32), &zero, 4);
        }
        return -ENOENT;
    }
    return -ENOSYS;
}

static bool range_has_file_vma(uintptr_t start, uintptr_t end) {
    if (end <= start) return false;
    long fd = raw_sys4(SYS_openat, AT_FDCWD, reinterpret_cast<long>("/proc/self/maps"), O_RDONLY, 0);
    if (fd < 0) return true;  // fail-safe: treat as file-backed if /proc/self/maps unreadable
    char buf[4096];
    size_t carry = 0;
    bool found_file = false;
    for (;;) {
        long n = raw_sys3(SYS_read, fd, reinterpret_cast<long>(buf + carry),
                          static_cast<long>(sizeof(buf) - 1 - carry));
        if (n < 0) {
            if (n == -EINTR) continue;
            found_file = true;
            break;
        }
        size_t total = carry + static_cast<size_t>(n);
        if (total == 0) break;
        buf[total] = '\0';
        size_t line_start = 0;
        for (size_t i = 0; i < total; ++i) {
            if (buf[i] == '\n') {
                buf[i] = '\0';
                const char* p = buf + line_start;
                auto parse_hex = [](const char*& s) -> uintptr_t {
                    uintptr_t v = 0;
                    while (*s) {
                        char c = *s;
                        if (c >= '0' && c <= '9') v = (v << 4) | static_cast<uintptr_t>(c - '0');
                        else if (c >= 'a' && c <= 'f') v = (v << 4) | static_cast<uintptr_t>(c - 'a' + 10);
                        else if (c >= 'A' && c <= 'F') v = (v << 4) | static_cast<uintptr_t>(c - 'A' + 10);
                        else break;
                        ++s;
                    }
                    return v;
                };
                uintptr_t lo = parse_hex(p);
                if (*p == '-') {
                    ++p;
                    uintptr_t hi = parse_hex(p);
                    if (hi > start && lo < end) {
                        for (int f = 0; f < 4 && *p; ++f) {
                            while (*p == ' ' || *p == '\t') ++p;
                            if (f < 3) {
                                while (*p && *p != ' ' && *p != '\t') ++p;
                            }
                        }
                        if (*p && *p != '0') {
                            found_file = true;
                            break;
                        }
                        while (*p && *p != ' ' && *p != '\t') ++p;
                        while (*p == ' ' || *p == '\t') ++p;
                        if (*p == '/') {
                            found_file = true;
                            break;
                        }
                    }
                    if (lo >= end) {
                        raw_sys1(SYS_close, fd);
                        return found_file;
                    }
                }
                line_start = i + 1;
            }
        }
        if (found_file) break;
        carry = total - line_start;
        if (carry >= sizeof(buf) - 1) carry = 0;
        if (carry > 0 && line_start > 0) {
            s_memcpy(buf, buf + line_start, carry);
        }
        if (n == 0) break;
    }
    raw_sys1(SYS_close, fd);
    return found_file;
}

long sys_dispatch(long nr, long a0, long a1, long a2, long a3, long a4, long a5,
                  ExecRedirect& redirect, void* uctx_void) {
    switch (nr) {
#ifdef SYS_openat2
        case SYS_openat2:
            return -ENOSYS;  // Force fallback to SYS_openat (VFS-translated)
#endif
#ifdef SYS_clone3
        case SYS_clone3:
            return -ENOSYS;  // Force fallback to SYS_clone (proc limit + PDEATHSIG + CLONE_VM handling)
#endif
        // --- Path-based file syscalls ---
        case SYS_openat:
            return handle_openat(static_cast<int>(a0), reinterpret_cast<const char*>(a1),
                                 static_cast<int>(a2), static_cast<mode_t>(a3));
#if defined(__x86_64__)
        case SYS_open:
            return handle_openat(AT_FDCWD, reinterpret_cast<const char*>(a0),
                                 static_cast<int>(a1), static_cast<mode_t>(a2));
        case SYS_stat: {
            ResolvedPath rp;
            if (!vfs_resolve(AT_FDCWD, reinterpret_cast<const char*>(a0), true, rp)) return -ENOENT;
            if (virtual_clat_bpf_stat(rp.guest_path, reinterpret_cast<struct stat*>(a1))) return 0;
            if (rp.kind == VPATH_BINDER || rp.kind == VPATH_ASHMEM || rp.kind == VPATH_SELINUX) {
                struct stat* st = reinterpret_cast<struct stat*>(a1);
                s_memset(st, 0, sizeof(*st));
                st->st_mode = (rp.kind == VPATH_SELINUX && s_strcmp(rp.guest_path, "/sys/fs/selinux") == 0)
                                  ? (S_IFDIR | 0755)
                                  : (S_IFCHR | 0666);
                return 0;
            }
            long r = raw_sys4(SYS_newfstatat, AT_FDCWD, reinterpret_cast<long>(rp.host_path), a1, 0);
            if (r == 0) normalize_guest_stat(reinterpret_cast<struct stat*>(a1), rp.guest_path);
            return r;
        }
        case SYS_lstat: {
            ResolvedPath rp;
            if (!vfs_resolve(AT_FDCWD, reinterpret_cast<const char*>(a0), false, rp)) return -ENOENT;
            if (virtual_clat_bpf_stat(rp.guest_path, reinterpret_cast<struct stat*>(a1))) return 0;
            long r = raw_sys4(SYS_newfstatat, AT_FDCWD, reinterpret_cast<long>(rp.host_path), a1,
                              AT_SYMLINK_NOFOLLOW);
            if (r == 0) normalize_guest_stat(reinterpret_cast<struct stat*>(a1), rp.guest_path);
            return r;
        }
        case SYS_access: {
            ResolvedPath rp;
            if (!vfs_resolve(AT_FDCWD, reinterpret_cast<const char*>(a0), true, rp)) return -ENOENT;
            if (rp.kind == VPATH_BINDER || rp.kind == VPATH_ASHMEM || rp.kind == VPATH_SELINUX) return 0;
            if ((static_cast<int>(a1) & W_OK) && is_ro_system_path(rp.guest_path)) return -EROFS;
            return raw_sys4(SYS_faccessat, AT_FDCWD, reinterpret_cast<long>(rp.host_path), a1, 0);
        }
        case SYS_readlink: {
            ResolvedPath rp;
            if (!vfs_resolve(AT_FDCWD, reinterpret_cast<const char*>(a0), false, rp)) return -ENOENT;
            if (s_strcmp(rp.guest_path, "/proc/self/exe") == 0) {
                const char* exe = loader_current_exe();
                size_t elen = s_strlen(exe);
                if (elen > static_cast<size_t>(a2)) elen = static_cast<size_t>(a2);
                s_memcpy(reinterpret_cast<void*>(a1), exe, elen);
                return static_cast<long>(elen);
            }
            long r = raw_sys4(SYS_readlinkat, AT_FDCWD, reinterpret_cast<long>(rp.host_path), a1, a2);
            if (r > 0 && rp.kind == VPATH_PASSTHROUGH) {
                char tmp[1024], gbuf[1024];
                size_t n = static_cast<size_t>(r) < sizeof(tmp) - 1 ? static_cast<size_t>(r) : sizeof(tmp) - 1;
                s_memcpy(tmp, reinterpret_cast<const void*>(a1), n);
                tmp[n] = '\0';
                if (vfs_host_to_guest(tmp, gbuf, sizeof(gbuf))) {
                    size_t glen = s_strlen(gbuf);
                    if (glen > static_cast<size_t>(a2)) glen = static_cast<size_t>(a2);
                    s_memcpy(reinterpret_cast<void*>(a1), gbuf, glen);
                    return static_cast<long>(glen);
                }
            }
            return r;
        }
        case SYS_mkdir: {
            ResolvedPath rp;
            if (!vfs_resolve(AT_FDCWD, reinterpret_cast<const char*>(a0), false, rp)) return -ENOENT;
            return raw_sys3(SYS_mkdirat, AT_FDCWD, reinterpret_cast<long>(rp.host_path), a1);
        }
        case SYS_rmdir: {
            ResolvedPath rp;
            if (!vfs_resolve(AT_FDCWD, reinterpret_cast<const char*>(a0), false, rp)) return -ENOENT;
            return raw_sys3(SYS_unlinkat, AT_FDCWD, reinterpret_cast<long>(rp.host_path), AT_REMOVEDIR);
        }
        case SYS_unlink: {
            ResolvedPath rp;
            if (!vfs_resolve(AT_FDCWD, reinterpret_cast<const char*>(a0), false, rp)) return -ENOENT;
            return raw_sys3(SYS_unlinkat, AT_FDCWD, reinterpret_cast<long>(rp.host_path), 0);
        }
        case SYS_rename: {
            ResolvedPath rp1, rp2;
            if (!vfs_resolve(AT_FDCWD, reinterpret_cast<const char*>(a0), false, rp1)) return -ENOENT;
            if (!vfs_resolve(AT_FDCWD, reinterpret_cast<const char*>(a1), false, rp2)) return -ENOENT;
            return raw_sys4(SYS_renameat, AT_FDCWD, reinterpret_cast<long>(rp1.host_path),
                            AT_FDCWD, reinterpret_cast<long>(rp2.host_path));
        }
        case SYS_symlink: {
            ResolvedPath rp;
            if (!vfs_resolve(AT_FDCWD, reinterpret_cast<const char*>(a1), false, rp)) return -ENOENT;
            long r = raw_sys3(SYS_symlinkat, a0, AT_FDCWD, reinterpret_cast<long>(rp.host_path));
            if (r == -EEXIST && s_strncmp(rp.guest_path, "/data/user/", 11) == 0) return 0;
            return r;
        }
        case SYS_link: {
            ResolvedPath rp1, rp2;
            if (!vfs_resolve(AT_FDCWD, reinterpret_cast<const char*>(a0), false, rp1)) return -ENOENT;
            if (!vfs_resolve(AT_FDCWD, reinterpret_cast<const char*>(a1), false, rp2)) return -ENOENT;
            return raw_sys5(SYS_linkat, AT_FDCWD, reinterpret_cast<long>(rp1.host_path),
                            AT_FDCWD, reinterpret_cast<long>(rp2.host_path), 0);
        }
        case SYS_chmod: {
            ResolvedPath rp;
            if (!vfs_resolve(AT_FDCWD, reinterpret_cast<const char*>(a0), true, rp)) return -ENOENT;
            long r = raw_sys4(SYS_fchmodat, AT_FDCWD, reinterpret_cast<long>(rp.host_path), a1, 0);
            return (r == -EPERM) ? 0 : r;
        }
        case SYS_chown: {
            ResolvedPath rp;
            if (vfs_resolve(AT_FDCWD, reinterpret_cast<const char*>(a0), true, rp)) {
                record_virtual_chown(rp.guest_path, static_cast<uint32_t>(a1), static_cast<uint32_t>(a2));
            }
            return 0;
        }
        case SYS_lchown: {
            ResolvedPath rp;
            if (vfs_resolve(AT_FDCWD, reinterpret_cast<const char*>(a0), false, rp)) {
                record_virtual_chown(rp.guest_path, static_cast<uint32_t>(a1), static_cast<uint32_t>(a2));
            }
            return 0;
        }
        case SYS_dup2: {
            if (static_cast<int>(a1) == rt().arena_fd || static_cast<int>(a1) == rt().bpool_fd) {
                return a1;
            }
            long r = raw_sys2(SYS_dup2, a0, a1);
            if (r >= 0) vfd_dup(static_cast<int>(a0), static_cast<int>(r));
            return r;
        }
#endif
        case SYS_faccessat:
#ifdef SYS_faccessat2
        case SYS_faccessat2:
#endif
        {
            ResolvedPath rp;
            if (!vfs_resolve(static_cast<int>(a0), reinterpret_cast<const char*>(a1), true, rp)) {
                return -ENOENT;
            }
            if (rp.kind == VPATH_BINDER || rp.kind == VPATH_ASHMEM ||
                rp.kind == VPATH_SELINUX || rp.kind == VPATH_PROC_ATTR) {
                return 0;
            }
            if ((static_cast<int>(a2) & W_OK) && is_ro_system_path(rp.guest_path)) return -EROFS;
            return raw_sys4(SYS_faccessat, AT_FDCWD, reinterpret_cast<long>(rp.host_path), a2, a3);
        }
        case SYS_newfstatat: {
            int flags = static_cast<int>(a3);
            const char* p = reinterpret_cast<const char*>(a1);
            if ((flags & AT_EMPTY_PATH) && (!p || p[0] == '\0')) {
                long r = raw_sys4(SYS_newfstatat, a0, a1, a2, a3);
                if (r == 0) {
                    char gbuf[1024];
                    const char* gp = fd_to_guest_path(static_cast<int>(a0), gbuf, sizeof(gbuf)) ? gbuf : nullptr;
                    normalize_guest_stat(reinterpret_cast<struct stat*>(a2), gp);
                }
                return r;
            }
            ResolvedPath rp;
            if (!vfs_resolve(static_cast<int>(a0), p, !(flags & AT_SYMLINK_NOFOLLOW), rp)) {
                return -ENOENT;
            }
            if (virtual_clat_bpf_stat(rp.guest_path, reinterpret_cast<struct stat*>(a2))) return 0;
            if (rp.kind == VPATH_BINDER || rp.kind == VPATH_ASHMEM || rp.kind == VPATH_SELINUX ||
                rp.kind == VPATH_PROC_ATTR || rp.kind == VPATH_INPUT || rp.kind == VPATH_STATIC_TEXT) {
                auto* st = reinterpret_cast<struct stat*>(a2);
                s_memset(st, 0, sizeof(*st));
                st->st_mode = (rp.kind == VPATH_SELINUX && s_strcmp(rp.guest_path, "/sys/fs/selinux") == 0)
                                  ? (S_IFDIR | 0755)
                                  : (rp.kind == VPATH_STATIC_TEXT)
                                        ? (S_IFREG | 0444)
                                        : (S_IFCHR | 0666);
                return 0;
            }
            long r = raw_sys4(SYS_newfstatat, AT_FDCWD, reinterpret_cast<long>(rp.host_path), a2,
                              flags);
            if (r == 0) normalize_guest_stat(reinterpret_cast<struct stat*>(a2), rp.guest_path);
            return r;
        }
#ifdef SYS_statx
        case SYS_statx: {
            int flags = static_cast<int>(a2);
            const char* p = reinterpret_cast<const char*>(a1);
            char gp_buf[1024] = {};
            const char* gp = nullptr;
            long r = 0;
            if ((flags & AT_EMPTY_PATH) && (!p || p[0] == '\0')) {
                r = raw_sys5(SYS_statx, a0, a1, a2, a3, a4);
                if (r == 0 && fd_to_guest_path(static_cast<int>(a0), gp_buf, sizeof(gp_buf))) {
                    gp = gp_buf;
                }
            } else {
                ResolvedPath rp;
                if (!vfs_resolve(static_cast<int>(a0), p, !(flags & AT_SYMLINK_NOFOLLOW), rp)) {
                    return -ENOENT;
                }
                r = raw_sys5(SYS_statx, AT_FDCWD, reinterpret_cast<long>(rp.host_path),
                             flags, a3, a4);
                if (r == 0) {
                    s_strlcpy(gp_buf, rp.guest_path, sizeof(gp_buf));
                    gp = gp_buf;
                }
            }
            if (r == 0 && a4 != 0) {
                // struct statx layout (linux/stat.h): stx_uid at offset 20, stx_gid at offset 24, stx_mode at offset 28.
                auto* raw_u32 = reinterpret_cast<uint32_t*>(a4);
                uint32_t vuid = 0, vgid = 0;
                if (gp && lookup_virtual_chown(gp, vuid, vgid)) {
                    raw_u32[5] = vuid;  // stx_uid
                    raw_u32[6] = vgid;  // stx_gid
                } else {
                    raw_u32[5] = 0;
                    raw_u32[6] = 0;
                }
                if (gp && is_ro_system_path(gp)) {
                    auto* raw_u16 = reinterpret_cast<uint16_t*>(a4);
                    raw_u16[14] &= ~static_cast<uint16_t>(0222);  // stx_mode
                }
            }
            return r;
        }
#endif
        case SYS_readlinkat: {
            ResolvedPath rp;
            if (!vfs_resolve(static_cast<int>(a0), reinterpret_cast<const char*>(a1), false, rp)) {
                return -ENOENT;
            }
            if (s_strcmp(rp.guest_path, "/proc/self/exe") == 0) {
                const char* exe = loader_current_exe();
                size_t elen = s_strlen(exe);
                if (elen > static_cast<size_t>(a3)) elen = static_cast<size_t>(a3);
                s_memcpy(reinterpret_cast<void*>(a2), exe, elen);
                return static_cast<long>(elen);
            }
            if (s_strcmp(rp.guest_path, "/proc/self/fd/900") == 0 ||
                s_strcmp(rp.guest_path, "/proc/self/fd/901") == 0) {
                const char* dn = "/dev/null";
                size_t dlen = 9;
                if (dlen > static_cast<size_t>(a3)) dlen = static_cast<size_t>(a3);
                s_memcpy(reinterpret_cast<void*>(a2), dn, dlen);
                return static_cast<long>(dlen);
            }
            long r = raw_sys4(SYS_readlinkat, AT_FDCWD, reinterpret_cast<long>(rp.host_path), a2, a3);
            if (r > 0 && rp.kind == VPATH_PASSTHROUGH) {
                char tmp[1024], gbuf[1024];
                size_t n = static_cast<size_t>(r) < sizeof(tmp) - 1 ? static_cast<size_t>(r) : sizeof(tmp) - 1;
                s_memcpy(tmp, reinterpret_cast<const void*>(a2), n);
                tmp[n] = '\0';
                if (vfs_host_to_guest(tmp, gbuf, sizeof(gbuf))) {
                    size_t glen = s_strlen(gbuf);
                    if (glen > static_cast<size_t>(a3)) glen = static_cast<size_t>(a3);
                    s_memcpy(reinterpret_cast<void*>(a2), gbuf, glen);
                    return static_cast<long>(glen);
                }
            }
            return r;
        }
        case SYS_mkdirat: {
            ResolvedPath rp;
            if (!vfs_resolve(static_cast<int>(a0), reinterpret_cast<const char*>(a1), false, rp)) return -ENOENT;
            return raw_sys3(SYS_mkdirat, AT_FDCWD, reinterpret_cast<long>(rp.host_path), a2);
        }
        case SYS_unlinkat: {
            ResolvedPath rp;
            if (!vfs_resolve(static_cast<int>(a0), reinterpret_cast<const char*>(a1), false, rp)) return -ENOENT;
            return raw_sys3(SYS_unlinkat, AT_FDCWD, reinterpret_cast<long>(rp.host_path), a2);
        }
        case SYS_renameat:
#ifdef SYS_renameat2
        case SYS_renameat2:
#endif
        {
            ResolvedPath rp1, rp2;
            if (!vfs_resolve(static_cast<int>(a0), reinterpret_cast<const char*>(a1), false, rp1)) return -ENOENT;
            if (!vfs_resolve(static_cast<int>(a2), reinterpret_cast<const char*>(a3), false, rp2)) return -ENOENT;
            return raw_sys5(nr, AT_FDCWD, reinterpret_cast<long>(rp1.host_path),
                            AT_FDCWD, reinterpret_cast<long>(rp2.host_path), a4);
        }
        case SYS_symlinkat: {
            ResolvedPath rp;
            if (!vfs_resolve(static_cast<int>(a1), reinterpret_cast<const char*>(a2), false, rp)) return -ENOENT;
            long r = raw_sys3(SYS_symlinkat, a0, AT_FDCWD, reinterpret_cast<long>(rp.host_path));
            if (r == -EEXIST && s_strncmp(rp.guest_path, "/data/user/", 11) == 0) return 0;
            return r;
        }
        case SYS_linkat: {
            ResolvedPath rp1, rp2;
            if (!vfs_resolve(static_cast<int>(a0), reinterpret_cast<const char*>(a1), false, rp1)) return -ENOENT;
            if (!vfs_resolve(static_cast<int>(a2), reinterpret_cast<const char*>(a3), false, rp2)) return -ENOENT;
            return raw_sys5(SYS_linkat, AT_FDCWD, reinterpret_cast<long>(rp1.host_path),
                            AT_FDCWD, reinterpret_cast<long>(rp2.host_path), a4);
        }
        case SYS_fchmodat: {
            ResolvedPath rp;
            if (!vfs_resolve(static_cast<int>(a0), reinterpret_cast<const char*>(a1), true, rp)) return -ENOENT;
            long r = raw_sys4(SYS_fchmodat, AT_FDCWD, reinterpret_cast<long>(rp.host_path), a2, a3);
            return (r == -EPERM) ? 0 : r;
        }
        case SYS_fchownat: {
            ResolvedPath rp;
            bool follow = !(static_cast<int>(a4) & AT_SYMLINK_NOFOLLOW);
            if (vfs_resolve(static_cast<int>(a0), reinterpret_cast<const char*>(a1), follow, rp)) {
                record_virtual_chown(rp.guest_path, static_cast<uint32_t>(a2), static_cast<uint32_t>(a3));
            }
            return 0;
        }
        case SYS_fchown: {
            char gbuf[1024];
            if (fd_to_guest_path(static_cast<int>(a0), gbuf, sizeof(gbuf))) {
                record_virtual_chown(gbuf, static_cast<uint32_t>(a1), static_cast<uint32_t>(a2));
            }
            return 0;
        }
        case SYS_utimensat: {
            const char* p = reinterpret_cast<const char*>(a1);
            if (!p) return raw_sys4(SYS_utimensat, a0, 0, a2, a3);
            ResolvedPath rp;
            if (!vfs_resolve(static_cast<int>(a0), p, !(a3 & AT_SYMLINK_NOFOLLOW), rp)) return -ENOENT;
            return raw_sys4(SYS_utimensat, AT_FDCWD, reinterpret_cast<long>(rp.host_path), a2, a3);
        }
        case SYS_chdir: {
            ResolvedPath rp;
            if (!vfs_resolve(AT_FDCWD, reinterpret_cast<const char*>(a0), true, rp)) return -ENOENT;
            return raw_sys1(SYS_chdir, reinterpret_cast<long>(rp.host_path));
        }
        case SYS_getcwd: {
            char hbuf[1024], gbuf[1024];
            long r = raw_sys2(SYS_getcwd, reinterpret_cast<long>(hbuf), sizeof(hbuf));
            if (r < 0) return r;
            vfs_host_to_guest(hbuf, gbuf, sizeof(gbuf));
            size_t glen = s_strlen(gbuf) + 1;
            if (glen > static_cast<size_t>(a1)) return -ERANGE;
            s_memcpy(reinterpret_cast<void*>(a0), gbuf, glen);
            return static_cast<long>(glen);
        }
        case SYS_statfs: {
            ResolvedPath rp;
            if (!vfs_resolve(AT_FDCWD, reinterpret_cast<const char*>(a0), true, rp)) return -ENOENT;
            if (rp.kind == VPATH_SELINUX) {
                auto* sf = reinterpret_cast<struct statfs*>(a1);
                s_memset(sf, 0, sizeof(*sf));
                sf->f_type = 0xf97cff8c;  // SELINUX_MAGIC
                return 0;
            }
            return raw_sys2(SYS_statfs, reinterpret_cast<long>(rp.host_path), a1);
        }
        case SYS_fstatfs: {
            VfdEntry* v = vfd_get(static_cast<int>(a0));
            if (v && (v->kind == VFD_SELINUX_ENFORCE || v->kind == VFD_SELINUX_STATUS)) {
                auto* sf = reinterpret_cast<struct statfs*>(a1);
                s_memset(sf, 0, sizeof(*sf));
                sf->f_type = 0xf97cff8c;  // SELINUX_MAGIC
                return 0;
            }
            return raw_sys2(SYS_fstatfs, a0, a1);
        }

        // --- Convert vfork / posix_spawn CLONE_VM (non-thread) into regular fork
        //     so in-place execve never clobbers the parent's address space, enforce
        //     the hard guest process count limit (evicting oldest non-core guest app
        //     first; never core), and record EVERY fork immediately for true peak tracking! ---
        case SYS_clone: {
            unsigned long flags = static_cast<unsigned long>(a0);
            pid_t parent_pid = static_cast<pid_t>(raw_sys0(SYS_getpid));
            uint32_t parent_uid = 0, parent_gid = 0;
            bool reserved = false;
            if (!(flags & CLONE_THREAD) && rt().arena) {
                ProcEntry* pe = proc_current();
                if (pe) {
                    parent_uid = pe->euid;
                    parent_gid = pe->egid;
                }
                if (!proc_enforce_cap_before_fork(parent_pid, binder_cleanup_dead_pid,
                                                  nullptr, true)) {
                    return -EAGAIN;
                }
                reserved = true;
            }
            long r = 0;
            if ((flags & CLONE_VM) && !(flags & CLONE_THREAD)) {
                flags &= ~static_cast<unsigned long>(CLONE_VM | CLONE_VFORK);
                r = raw_sys5(SYS_clone, static_cast<long>(flags), 0, a2, a3, a4);
            } else {
                r = raw_sys5(SYS_clone, a0, a1, a2, a3, a4);
            }
            if (!(flags & CLONE_THREAD)) {
                if (r == 0) {
                    // Cascade death: if parent dies, kernel immediately SIGKILLs child too.
                    raw_sys2(SYS_prctl, PR_SET_PDEATHSIG, SIGKILL);
                    if (static_cast<pid_t>(raw_sys0(SYS_getppid)) != parent_pid) {
                        raw_sys1(SYS_exit_group, 1);
                    }
                } else if (reserved && rt().arena) {
                    // Atomically release fork reservation and register child PID under proc_lock.
                    proc_finish_fork(parent_pid, (r > 0) ? static_cast<int32_t>(r) : 0,
                                     parent_uid, parent_gid, "zygote-child", false);
                }
            }
            return r;
        }
        case SYS_exit_group: {
            int32_t my_pid = static_cast<int32_t>(raw_sys0(SYS_getpid));
            proc_unregister_pid(my_pid);
            return raw_sys1(SYS_exit_group, a0);
        }
#if defined(__x86_64__)
        case SYS_vfork:
            return raw_sys5(SYS_clone, SIGCHLD, 0, 0, 0, 0);
#endif

        // --- Exec ---
        case SYS_execve:
            return handle_execve(reinterpret_cast<const char*>(a0),
                                 reinterpret_cast<char* const*>(a1),
                                 reinterpret_cast<char* const*>(a2), redirect);
#ifdef SYS_execveat
        case SYS_execveat:
            return handle_execve(reinterpret_cast<const char*>(a1),
                                 reinterpret_cast<char* const*>(a2),
                                 reinterpret_cast<char* const*>(a3), redirect);
#endif

        // --- Virtual FD operations ---
        case SYS_ioctl:
            return handle_ioctl(static_cast<int>(a0), static_cast<unsigned long>(a1),
                                static_cast<unsigned long>(a2));
        case SYS_madvise: {
            if (a2 == MADV_DONTNEED && (runtime_flags() & SMT_FLAG_GUARD_MADVISE)) {
                uintptr_t start = static_cast<uintptr_t>(a0);
                uintptr_t len = static_cast<uintptr_t>(a1);
                if (len == 0 || start + len < start || range_has_file_vma(start, start + len)) {
                    // Advisory hint on file-backed VMA: handle in user space without forwarding.
                    static bool logged_madvise_guard = false;
                    if (!logged_madvise_guard) {
                        logged_madvise_guard = true;
                        trace_sync("sys_madvise: skipped advisory file-backed MADV_DONTNEED");
                    }
                    return 0;
                }
            }
            return raw_sys3(SYS_madvise, a0, a1, a2);
        }
        case SYS_mmap: {
            int fd = static_cast<int>(a4);
            VfdEntry* v = vfd_get(fd);
            if (v && v->kind == VFD_BINDER) {
                return binder_mmap(fd, reinterpret_cast<void*>(a0), static_cast<size_t>(a1),
                                   static_cast<int>(a2), static_cast<int>(a3), static_cast<off_t>(a5));
            }
            if (v && v->kind == VFD_SELINUX_STATUS) {
                // Return a zeroed anonymous page for /sys/fs/selinux/status (selinux_status_open).
                return raw_sys6(SYS_mmap, a0, a1, PROT_READ | PROT_WRITE,
                                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            }
            int prot = static_cast<int>(a2);
            int flags = static_cast<int>(a3);
            bool force_anon_exec = ((prot & PROT_EXEC) != 0) && fd >= 0 &&
                                   ((flags & MAP_PRIVATE) != 0) &&
                                   ((runtime_flags() & SMT_FLAG_ANON_EXEC_LOADER) != 0);
            long mr = force_anon_exec ? -EACCES : raw_sys6(SYS_mmap, a0, a1, a2, a3, a4, a5);
            if ((mr == -EACCES || mr == -EPERM) && (prot & PROT_EXEC) && fd >= 0 &&
                (flags & MAP_PRIVATE)) {
                // Emulate file-backed PROT_EXEC via anonymous RW mapping + pread64 + mprotect(prot).
                static bool logged_exec_fb = false;
                if (!logged_exec_fb) {
                    logged_exec_fb = true;
                    trace_sync(force_anon_exec
                                   ? "sys_mmap: PROT_EXEC file mmap -> anon RW + pread64 + mprotect(RX) (anon_exec=1)"
                                   : "sys_mmap: PROT_EXEC file mmap EACCES -> anon RW + pread64 + mprotect(RX)");
                }
                size_t len = static_cast<size_t>(a1);
                long am = raw_sys6(SYS_mmap, a0, a1, PROT_READ | PROT_WRITE,
                                   (flags & ~MAP_SHARED) | MAP_ANONYMOUS, -1, 0);
                if (am < 0 && am > -4096) return mr;
                size_t done = 0;
                bool read_err = false;
                while (done < len) {
                    long nr = raw_sys4(SYS_pread64, fd, am + static_cast<long>(done),
                                       static_cast<long>(len - done),
                                       a5 + static_cast<long>(done));
                    if (nr < 0) {
                        if (nr == -EINTR) continue;
                        read_err = true;
                        break;
                    }
                    if (nr == 0) break;  // EOF (trailing page zero-filled by anon mmap)
                    done += static_cast<size_t>(nr);
                }
                if (read_err) {
                    raw_sys2(SYS_munmap, am, a1);
                    return mr;
                }
                // Flush I/D caches while mapping has PROT_READ (required for ARM64 dc cvau/ic ivau
                // on XOM/execute-only segments like libc++.so where prot == PROT_EXEC without PROT_READ),
                // without ever creating a W+X mapping.
                long mpr_rx = raw_sys3(SYS_mprotect, am, a1, a2 | PROT_READ);
                if (mpr_rx < 0) {
                    raw_sys2(SYS_munmap, am, a1);
                    return mpr_rx;
                }
#if defined(__aarch64__)
                __builtin___clear_cache(reinterpret_cast<char*>(am),
                                        reinterpret_cast<char*>(am + len));
#endif
                if ((a2 & PROT_READ) == 0) {
                    long mpr = raw_sys3(SYS_mprotect, am, a1, a2);
                    if (mpr < 0) {
                        raw_sys2(SYS_munmap, am, a1);
                        return mpr;
                    }
                }
                return am;
            }
            return mr;
        }
        case SYS_close: {
            int fd = static_cast<int>(a0);
            if (fd == rt().arena_fd || fd == rt().bpool_fd || netlink_is_peer_fd(fd)) {
                return 0;  // Protect our inherited/internal runtime fds from guest close loops!
            }
            bpf_fd_close(fd);
            VfdEntry* v = vfd_get(fd);
            if (v && v->kind == VFD_BINDER) {
                binder_close(fd);
            } else if (v && v->kind == VFD_NETLINK) {
                netlink_on_close(fd);
            }
            vfd_clear(fd);
            return raw_sys1(SYS_close, fd);
        }
        case SYS_dup: {
            long r = raw_sys1(SYS_dup, a0);
            if (r >= 0) vfd_dup(static_cast<int>(a0), static_cast<int>(r));
            return r;
        }
        case SYS_dup3: {
            int dst = static_cast<int>(a1);
            if (dst == rt().arena_fd || dst == rt().bpool_fd || netlink_is_peer_fd(dst)) {
                return a1;
            }
            if (dst != static_cast<int>(a0)) {
                VfdEntry* old_dst = vfd_get(dst);
                if (old_dst && old_dst->kind == VFD_NETLINK) netlink_on_close(dst);
            }
            long r = raw_sys3(SYS_dup3, a0, a1, a2);
            if (r >= 0) vfd_dup(static_cast<int>(a0), static_cast<int>(r));
            return r;
        }
        case SYS_fcntl: {
            long r = raw_sys3(SYS_fcntl, a0, a1, a2);
            if (r >= 0 && (a1 == F_DUPFD || a1 == F_DUPFD_CLOEXEC)) {
                vfd_dup(static_cast<int>(a0), static_cast<int>(r));
            }
            return r;
        }
        case SYS_read:
            return handle_read(static_cast<int>(a0), reinterpret_cast<void*>(a1),
                               static_cast<size_t>(a2));
        case SYS_write:
            return handle_write(static_cast<int>(a0), reinterpret_cast<const void*>(a1),
                                static_cast<size_t>(a2));
        case SYS_fstat: {
            int fd = static_cast<int>(a0);
            VfdEntry* v = vfd_get(fd);
            if (v && v->kind == VFD_STATIC_TEXT) {
                auto* st = reinterpret_cast<struct stat*>(a1);
                s_memset(st, 0, sizeof(*st));
                st->st_mode = S_IFREG | 0444;
                st->st_size = v->static_text ? static_cast<off_t>(s_strlen(v->static_text)) : 0;
                return 0;
            }
            if (fd == rt().arena_fd || fd == rt().bpool_fd ||
                (v && (v->kind == VFD_BINDER || v->kind == VFD_SELINUX_ENFORCE ||
                       v->kind == VFD_SELINUX_STATUS || v->kind == VFD_SELINUX_ATTR ||
                       v->kind == VFD_SELINUX_POLICYVERS))) {
                auto* st = reinterpret_cast<struct stat*>(a1);
                s_memset(st, 0, sizeof(*st));
                st->st_mode = S_IFCHR | 0666;
                return 0;
            }
            long r = raw_sys2(SYS_fstat, a0, a1);
            if (r == 0) {
                char gbuf[1024];
                const char* gp = fd_to_guest_path(fd, gbuf, sizeof(gbuf)) ? gbuf : nullptr;
                normalize_guest_stat(reinterpret_cast<struct stat*>(a1), gp);
            }
            return r;
        }

        // --- Unix & Virtual Netlink Sockets ---
        case SYS_bind: {
            int fd = static_cast<int>(a0);
            if (VfdEntry* v = vfd_get(fd); v && v->kind == VFD_NETLINK) {
                return netlink_bind(v, reinterpret_cast<const struct sockaddr*>(a1),
                                    static_cast<socklen_t>(a2));
            }
            return handle_unix_addr_call(SYS_bind, fd,
                                         reinterpret_cast<const struct sockaddr*>(a1),
                                         static_cast<socklen_t>(a2));
        }
        case SYS_connect: {
            int fd = static_cast<int>(a0);
            if (VfdEntry* v = vfd_get(fd); v && v->kind == VFD_NETLINK) {
                return netlink_connect(v, reinterpret_cast<const struct sockaddr*>(a1),
                                       static_cast<socklen_t>(a2));
            }
            return handle_unix_addr_call(SYS_connect, fd,
                                         reinterpret_cast<const struct sockaddr*>(a1),
                                         static_cast<socklen_t>(a2));
        }
        case SYS_getsockname:
        case SYS_getpeername: {
            int fd = static_cast<int>(a0);
            if (VfdEntry* v = vfd_get(fd); v && v->kind == VFD_NETLINK) {
                return (nr == SYS_getsockname)
                           ? netlink_getsockname(v, reinterpret_cast<struct sockaddr*>(a1),
                                                 reinterpret_cast<socklen_t*>(a2))
                           : netlink_getpeername(v, reinterpret_cast<struct sockaddr*>(a1),
                                                 reinterpret_cast<socklen_t*>(a2));
            }
            long r = raw_sys3(nr, a0, a1, a2);
            if (r == 0 && a1 && a2) {
                auto* addr = reinterpret_cast<struct sockaddr_un*>(a1);
                auto* lenp = reinterpret_cast<socklen_t*>(a2);
                if (addr->sun_family == AF_UNIX && *lenp > offsetof(struct sockaddr_un, sun_path) + 7 &&
                    addr->sun_path[0] == '\0' && s_strncmp(addr->sun_path + 1, "smtrt_", 6) == 0) {
                    // Reverse-translate "\0smtrt_<cid>:/dev/socket/foo" -> "/dev/socket/foo"
                    size_t avail = *lenp - offsetof(struct sockaddr_un, sun_path);
                    const char* p = addr->sun_path + 1;
                    size_t colon = 0;
                    for (size_t i = 1; i < avail; ++i) {
                        if (addr->sun_path[i] == ':') { colon = i; break; }
                    }
                    if (colon > 0 && colon + 1 < avail) {
                        size_t orig_len = avail - (colon + 1);
                        char orig[108];
                        if (orig_len >= sizeof(orig)) orig_len = sizeof(orig) - 1;
                        s_memcpy(orig, addr->sun_path + colon + 1, orig_len);
                        orig[orig_len] = '\0';
                        s_memset(addr->sun_path, 0, sizeof(addr->sun_path));
                        s_memcpy(addr->sun_path, orig, orig_len + 1);
                        *lenp = static_cast<socklen_t>(
                            offsetof(struct sockaddr_un, sun_path) + orig_len + 1);
                    }
                    (void)p;
                }
            }
            return r;
        }

        // --- Virtual Credentials (fake root / system UIDs) ---
        case SYS_getuid:
            return proc_current() ? proc_current()->uid : 0;
        case SYS_geteuid:
            return proc_current() ? proc_current()->euid : 0;
        case SYS_getgid:
            return proc_current() ? proc_current()->gid : 0;
        case SYS_getegid:
            return proc_current() ? proc_current()->egid : 0;
        case SYS_getresuid: {
            ProcEntry* p = proc_current();
            if (a0) *reinterpret_cast<uid_t*>(a0) = p ? p->uid : 0;
            if (a1) *reinterpret_cast<uid_t*>(a1) = p ? p->euid : 0;
            if (a2) *reinterpret_cast<uid_t*>(a2) = p ? p->suid : 0;
            return 0;
        }
        case SYS_getresgid: {
            ProcEntry* p = proc_current();
            if (a0) *reinterpret_cast<gid_t*>(a0) = p ? p->gid : 0;
            if (a1) *reinterpret_cast<gid_t*>(a1) = p ? p->egid : 0;
            if (a2) *reinterpret_cast<gid_t*>(a2) = p ? p->sgid : 0;
            return 0;
        }
        case SYS_getgroups: {
            ProcEntry* p = proc_current();
            uint32_t ng = p ? p->ngroups : 0;
            if (a0 == 0) return ng;
            if (static_cast<uint32_t>(a0) < ng) return -EINVAL;
            auto* out = reinterpret_cast<gid_t*>(a1);
            for (uint32_t i = 0; i < ng; ++i) out[i] = p->groups[i];
            return ng;
        }
        case SYS_setuid:
            if (auto* p = proc_current()) p->uid = p->euid = p->suid = static_cast<uint32_t>(a0);
            return 0;
        case SYS_setgid:
            if (auto* p = proc_current()) p->gid = p->egid = p->sgid = static_cast<uint32_t>(a0);
            return 0;
        case SYS_setreuid:
            if (auto* p = proc_current()) {
                if (static_cast<int>(a0) != -1) p->uid = static_cast<uint32_t>(a0);
                if (static_cast<int>(a1) != -1) p->euid = static_cast<uint32_t>(a1);
            }
            return 0;
        case SYS_setregid:
            if (auto* p = proc_current()) {
                if (static_cast<int>(a0) != -1) p->gid = static_cast<uint32_t>(a0);
                if (static_cast<int>(a1) != -1) p->egid = static_cast<uint32_t>(a1);
            }
            return 0;
        case SYS_setresuid:
            if (auto* p = proc_current()) {
                if (static_cast<int>(a0) != -1) p->uid = static_cast<uint32_t>(a0);
                if (static_cast<int>(a1) != -1) p->euid = static_cast<uint32_t>(a1);
                if (static_cast<int>(a2) != -1) p->suid = static_cast<uint32_t>(a2);
            }
            return 0;
        case SYS_setresgid:
            if (auto* p = proc_current()) {
                if (static_cast<int>(a0) != -1) p->gid = static_cast<uint32_t>(a0);
                if (static_cast<int>(a1) != -1) p->egid = static_cast<uint32_t>(a1);
                if (static_cast<int>(a2) != -1) p->sgid = static_cast<uint32_t>(a2);
            }
            return 0;
        case SYS_setgroups:
            if (auto* p = proc_current()) {
                uint32_t n = static_cast<uint32_t>(a0);
                if (n > 16) n = 16;
                p->ngroups = n;
                const auto* g = reinterpret_cast<const gid_t*>(a1);
                for (uint32_t i = 0; i < n; ++i) p->groups[i] = g[i];
            }
            return 0;
        case SYS_capget: {
            auto* data = reinterpret_cast<struct __user_cap_data_struct*>(a1);
            if (data) {
                data[0].effective = data[0].permitted = data[0].inheritable = 0xffffffffu;
                data[1].effective = data[1].permitted = data[1].inheritable = 0xffffffffu;
            }
            return 0;
        }
        case SYS_capset:
        case SYS_mount:
        case SYS_umount2:
        case SYS_chroot:
        case SYS_unshare:
        case SYS_setns:
        case SYS_sethostname:
        case SYS_setdomainname:
        case SYS_reboot:
            return 0;

        case SYS_setpriority:
        case SYS_sched_setscheduler:
        case SYS_sched_setparam:
        case SYS_sched_setattr:
        case SYS_ioprio_set: {
            long r = raw_sys3(nr, a0, a1, a2);
            return (r == -EPERM || r == -EACCES) ? 0 : r;
        }

        case SYS_prctl: {
            // Internal synced breadcrumb hook for ladder probes (L3a/L3b) so they can record
            // kernel-synced trace lines right before each isolated syscall.
            constexpr long kPrSmtTrace = 0x534D5401L;
            if (a0 == kPrSmtTrace && a1) {
                char tbuf[256];
                s_strlcpy(tbuf, reinterpret_cast<const char*>(a1), sizeof(tbuf));
                trace_sync(tbuf);
                return 0;
            }
            // Switchable virtualization of PR_SET_VMA and PR_SET_TAGGED_ADDR_CTRL.
            constexpr long kPrSetVma = 0x53564d41L;             // PR_SET_VMA
            constexpr long kPrSetTaggedAddrCtrl = 55L;          // PR_SET_TAGGED_ADDR_CTRL
            switch (a0) {
                case PR_SET_SECCOMP:
                case PR_SET_KEEPCAPS:
                case PR_CAPBSET_DROP:
                case PR_CAP_AMBIENT:
                case PR_SET_DUMPABLE:
                case PR_SET_NO_NEW_PRIVS:
                    return 0;
                case kPrSetVma:
                    if (runtime_flags() & SMT_FLAG_NOOP_PR_SET_VMA) return 0;
                    return raw_sys5(SYS_prctl, a0, a1, a2, a3, a4);
                case kPrSetTaggedAddrCtrl:
                    if (runtime_flags() & SMT_FLAG_NOOP_TAGGED_ADDR) return 0;
                    return raw_sys5(SYS_prctl, a0, a1, a2, a3, a4);
                case PR_SET_NAME: {
                    // Only update process comm when the main thread (tid == pid) renames itself!
                    // Worker threads (binder:*, Thread-*, ANGLE-Worker, etc.) must NOT overwrite process comm.
                    if (a1 && raw_sys0(SYS_gettid) == raw_sys0(SYS_getpid)) {
                        proc_set_current_comm(reinterpret_cast<const char*>(a1));
                    }
                    return raw_sys5(SYS_prctl, a0, a1, a2, a3, a4);
                }
                case PR_GET_KEEPCAPS:
                    return 1;
                case PR_CAPBSET_READ:
                    return (a1 >= 0 && a1 <= 40) ? 1 : -EINVAL;
                default:
                    return raw_sys5(SYS_prctl, a0, a1, a2, a3, a4);
            }
        }

        // --- Xattrs (fake security.selinux + persistent user.* dir xattrs for installd user.default) ---
        case SYS_setxattr:
        case SYS_lsetxattr:
        case SYS_fsetxattr: {
            const char* name = reinterpret_cast<const char*>(a1);
            if (name && s_strncmp(name, "user.", 5) == 0) {
                char host_dir[1024] = {};
                bool ok_dir = false;
                if (nr == SYS_fsetxattr) {
                    char gp[1024] = {};
                    ResolvedPath rp;
                    if (fd_to_guest_path(static_cast<int>(a0), gp, sizeof(gp)) &&
                        vfs_resolve(AT_FDCWD, gp, true, rp) && rp.kind == VPATH_ROOTFS) {
                        s_strlcpy(host_dir, rp.host_path, sizeof(host_dir));
                        ok_dir = true;
                    }
                } else {
                    ResolvedPath rp;
                    if (vfs_resolve(AT_FDCWD, reinterpret_cast<const char*>(a0),
                                    nr != SYS_lsetxattr, rp) && rp.kind == VPATH_ROOTFS) {
                        s_strlcpy(host_dir, rp.host_path, sizeof(host_dir));
                        ok_dir = true;
                    }
                }
                if (ok_dir) {
                    struct stat st{};
                    if (raw_sys4(SYS_newfstatat, AT_FDCWD, reinterpret_cast<long>(host_dir),
                                 reinterpret_cast<long>(&st), 0) == 0 && S_ISDIR(st.st_mode)) {
                        char key[96];
                        size_t k = 0;
                        for (size_t i = 0; name[i] && k + 1 < sizeof(key); ++i) {
                            char c = name[i];
                            bool safe = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                                        (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
                            key[k++] = safe ? c : '_';
                        }
                        key[k] = '\0';
                        char xp[1152];
                        s_strlcpy(xp, host_dir, sizeof(xp));
                        s_strlcat(xp, "/.smt_xattr_", sizeof(xp));
                        s_strlcat(xp, key, sizeof(xp));
                        long xfd = raw_sys4(SYS_openat, AT_FDCWD, reinterpret_cast<long>(xp),
                                            O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
                        if (xfd >= 0) {
                            size_t sz = static_cast<size_t>(a3);
                            if (sz > 4096) sz = 4096;
                            if (a2 != 0 && sz > 0) {
                                (void)raw_sys3(SYS_write, xfd, a2, static_cast<long>(sz));
                            }
                            raw_sys1(SYS_close, xfd);
                        }
                    }
                }
            }
            return 0;
        }
        case SYS_removexattr:
        case SYS_lremovexattr:
        case SYS_fremovexattr: {
            const char* name = reinterpret_cast<const char*>(a1);
            if (name && s_strncmp(name, "user.", 5) == 0) {
                char host_dir[1024] = {};
                bool ok_dir = false;
                if (nr == SYS_fremovexattr) {
                    char gp[1024] = {};
                    ResolvedPath rp;
                    if (fd_to_guest_path(static_cast<int>(a0), gp, sizeof(gp)) &&
                        vfs_resolve(AT_FDCWD, gp, true, rp) && rp.kind == VPATH_ROOTFS) {
                        s_strlcpy(host_dir, rp.host_path, sizeof(host_dir));
                        ok_dir = true;
                    }
                } else {
                    ResolvedPath rp;
                    if (vfs_resolve(AT_FDCWD, reinterpret_cast<const char*>(a0),
                                    nr != SYS_lremovexattr, rp) && rp.kind == VPATH_ROOTFS) {
                        s_strlcpy(host_dir, rp.host_path, sizeof(host_dir));
                        ok_dir = true;
                    }
                }
                if (ok_dir) {
                    char key[96];
                    size_t k = 0;
                    for (size_t i = 0; name[i] && k + 1 < sizeof(key); ++i) {
                        char c = name[i];
                        bool safe = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                                    (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
                        key[k++] = safe ? c : '_';
                    }
                    key[k] = '\0';
                    char xp[1152];
                    s_strlcpy(xp, host_dir, sizeof(xp));
                    s_strlcat(xp, "/.smt_xattr_", sizeof(xp));
                    s_strlcat(xp, key, sizeof(xp));
                    long r = raw_sys3(SYS_unlinkat, AT_FDCWD, reinterpret_cast<long>(xp), 0);
                    return (r == -ENOENT) ? -ENODATA : r;
                }
            }
            return 0;
        }
        case SYS_getxattr:
        case SYS_lgetxattr:
        case SYS_fgetxattr: {
            const char* name = reinterpret_cast<const char*>(a1);
            if (name && s_strcmp(name, "security.selinux") == 0) {
                const char* ctx = "u:object_r:system_file:s0";
                if (nr != SYS_fgetxattr && a0) {
                    const char* p = reinterpret_cast<const char*>(a0);
                    if (s_strcmp(p, "/apex/com.android.tethering/bin/for-system/clatd") == 0) {
                        ctx = "u:object_r:clatd_exec:s0";
                    } else if (s_strcmp(p, "/sys/fs/bpf") == 0) {
                        ctx = "u:object_r:fs_bpf:s0";
                    } else if (s_strncmp(p, "/sys/fs/bpf/net_shared", 22) == 0) {
                        ctx = "u:object_r:fs_bpf_net_shared:s0";
                    }
                }
                size_t len = s_strlen(ctx) + 1;
                if (a3 == 0) return static_cast<long>(len);
                if (static_cast<size_t>(a3) < len) return -ERANGE;
                s_memcpy(reinterpret_cast<void*>(a2), ctx, len);
                return static_cast<long>(len);
            }
            if (name && s_strncmp(name, "user.", 5) == 0) {
                char host_dir[1024] = {};
                bool ok_dir = false;
                if (nr == SYS_fgetxattr) {
                    char gp[1024] = {};
                    ResolvedPath rp;
                    if (fd_to_guest_path(static_cast<int>(a0), gp, sizeof(gp)) &&
                        vfs_resolve(AT_FDCWD, gp, true, rp) && rp.kind == VPATH_ROOTFS) {
                        s_strlcpy(host_dir, rp.host_path, sizeof(host_dir));
                        ok_dir = true;
                    }
                } else {
                    ResolvedPath rp;
                    if (vfs_resolve(AT_FDCWD, reinterpret_cast<const char*>(a0),
                                    nr != SYS_lgetxattr, rp) && rp.kind == VPATH_ROOTFS) {
                        s_strlcpy(host_dir, rp.host_path, sizeof(host_dir));
                        ok_dir = true;
                    }
                }
                if (ok_dir) {
                    char key[96];
                    size_t k = 0;
                    for (size_t i = 0; name[i] && k + 1 < sizeof(key); ++i) {
                        char c = name[i];
                        bool safe = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                                    (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
                        key[k++] = safe ? c : '_';
                    }
                    key[k] = '\0';
                    char xp[1152];
                    s_strlcpy(xp, host_dir, sizeof(xp));
                    s_strlcat(xp, "/.smt_xattr_", sizeof(xp));
                    s_strlcat(xp, key, sizeof(xp));
                    long xfd = raw_sys4(SYS_openat, AT_FDCWD, reinterpret_cast<long>(xp),
                                        O_RDONLY | O_CLOEXEC, 0);
                    if (xfd >= 0) {
                        struct stat xst{};
                        long sr = raw_sys2(SYS_fstat, xfd, reinterpret_cast<long>(&xst));
                        if (sr < 0) {
                            raw_sys1(SYS_close, xfd);
                            return -ENODATA;
                        }
                        size_t fsz = (xst.st_size > 0) ? static_cast<size_t>(xst.st_size) : 0;
                        if (a3 == 0) {
                            raw_sys1(SYS_close, xfd);
                            return static_cast<long>(fsz);
                        }
                        if (static_cast<size_t>(a3) < fsz) {
                            raw_sys1(SYS_close, xfd);
                            return -ERANGE;
                        }
                        long rd = (fsz > 0 && a2 != 0)
                                      ? raw_sys3(SYS_read, xfd, a2, static_cast<long>(fsz))
                                      : 0;
                        raw_sys1(SYS_close, xfd);
                        return rd < 0 ? -ENODATA : rd;
                    }
                }
            }
            return -ENODATA;
        }
        case SYS_bpf: {
            return handle_bpf(static_cast<int>(a0), static_cast<uintptr_t>(a1),
                              static_cast<uint32_t>(a2));
        }
        case SYS_timerfd_create: {
            int clkid = static_cast<int>(a0);
            if (clkid == CLOCK_BOOTTIME_ALARM) clkid = CLOCK_BOOTTIME;
            else if (clkid == CLOCK_REALTIME_ALARM) clkid = CLOCK_REALTIME;
            return raw_sys2(SYS_timerfd_create, clkid, a1);
        }
        case SYS_socket: {
            int domain = static_cast<int>(a0);
            int type = static_cast<int>(a1);
            int proto = static_cast<int>(a2);
            if (domain == 15 /* AF_KEY */) {
                int flags = (type & SOCK_CLOEXEC) ? SOCK_CLOEXEC : 0;
                return raw_sys3(SYS_socket, AF_UNIX, SOCK_DGRAM | flags, 0);
            }
            if (domain == 16 /* AF_NETLINK */) {
                return netlink_socket(type, proto);
            }
            if (domain == 17 /* AF_PACKET */) {
                // untrusted_app cannot open AF_PACKET; fail cleanly in userspace without AVC spam.
                return -EPERM;
            }
            return raw_sys3(SYS_socket, a0, a1, a2);
        }
        case SYS_setsockopt: {
            int fd = static_cast<int>(a0);
            if (VfdEntry* v = vfd_get(fd); v && v->kind == VFD_NETLINK) {
                return netlink_setsockopt(v, fd, static_cast<int>(a1), static_cast<int>(a2),
                                          reinterpret_cast<const void*>(a3),
                                          static_cast<socklen_t>(a4));
            }
            return raw_sys5(SYS_setsockopt, a0, a1, a2, a3, a4);
        }
        case SYS_sendto: {
            int fd = static_cast<int>(a0);
            if (VfdEntry* v = vfd_get(fd); v && v->kind == VFD_NETLINK) {
                return netlink_sendto(v, reinterpret_cast<const void*>(a1),
                                      static_cast<size_t>(a2), static_cast<int>(a3),
                                      reinterpret_cast<const struct sockaddr*>(a4),
                                      static_cast<socklen_t>(a5));
            }
            return raw_sys6(SYS_sendto, a0, a1, a2, a3, a4, a5);
        }
        case SYS_sendmsg: {
            int fd = static_cast<int>(a0);
            if (VfdEntry* v = vfd_get(fd); v && v->kind == VFD_NETLINK) {
                return netlink_sendmsg(v, reinterpret_cast<const struct msghdr*>(a1),
                                       static_cast<int>(a2));
            }
            return raw_sys3(SYS_sendmsg, a0, a1, a2);
        }
        case SYS_recvfrom: {
            int fd = static_cast<int>(a0);
            if (VfdEntry* v = vfd_get(fd); v && v->kind == VFD_NETLINK) {
                return netlink_recvfrom(v, fd, reinterpret_cast<void*>(a1),
                                        static_cast<size_t>(a2), static_cast<int>(a3),
                                        reinterpret_cast<struct sockaddr*>(a4),
                                        reinterpret_cast<socklen_t*>(a5));
            }
            return raw_sys6(SYS_recvfrom, a0, a1, a2, a3, a4, a5);
        }
        case SYS_recvmsg: {
            int fd = static_cast<int>(a0);
            if (VfdEntry* v = vfd_get(fd); v && v->kind == VFD_NETLINK) {
                return netlink_recvmsg(v, fd, reinterpret_cast<struct msghdr*>(a1),
                                       static_cast<int>(a2));
            }
            return raw_sys3(SYS_recvmsg, a0, a1, a2);
        }
        case SYS_getsockopt: {
            int fd = static_cast<int>(a0);
            if (VfdEntry* v = vfd_get(fd); v && v->kind == VFD_NETLINK) {
                return netlink_getsockopt(v, fd, static_cast<int>(a1), static_cast<int>(a2),
                                          reinterpret_cast<void*>(a3),
                                          reinterpret_cast<socklen_t*>(a4));
            }
            long r = raw_sys5(SYS_getsockopt, a0, a1, a2, a3, a4);
            if (r == 0 && static_cast<int>(a1) == SOL_SOCKET &&
                static_cast<int>(a2) == SO_PEERCRED && a3 && a4) {
                socklen_t len = *reinterpret_cast<socklen_t*>(a4);
                if (len >= sizeof(struct ucred) && rt().arena) {
                    auto* cr = reinterpret_cast<struct ucred*>(a3);
                    for (uint32_t i = 0; i < MAX_PROCS; ++i) {
                        if (rt().arena->procs[i].host_pid.load(std::memory_order_relaxed) ==
                            cr->pid) {
                            cr->uid = rt().arena->procs[i].euid;
                            cr->gid = rt().arena->procs[i].egid;
                            break;
                        }
                    }
                }
            }
            return r;
        }

        // --- Protect SIGSYS from guest debuggerd / ART sigchain / libc ---
        case SYS_rt_sigaction: {
            int sig = static_cast<int>(a0);
            if (sig == SIGSYS ||
                (seccomp_debug_crash_enabled() &&
                 (sig == SIGSEGV || sig == SIGILL || sig == SIGBUS || sig == SIGABRT))) {
                if (a2) s_memset(reinterpret_cast<void*>(a2), 0, 32);
                return 0;
            }
            if (a1) {
                // Linux __kernel_sigaction on both x86_64 and aarch64 (SA_RESTORER is defined on both!):
                //   void* sa_handler; unsigned long sa_flags; void* sa_restorer; uint64_t sa_mask;
                struct KernelSigaction {
                    uintptr_t handler;
                    unsigned long flags;
                    uintptr_t restorer;
                    uint64_t mask;
                };
                KernelSigaction ksa{};
                s_memcpy(&ksa, reinterpret_cast<const void*>(a1), sizeof(ksa));
                ksa.mask &= ~(1ULL << (SIGSYS - 1));
                return raw_sys4(SYS_rt_sigaction, a0, reinterpret_cast<long>(&ksa), a2, a3);
            }
            return raw_sys4(SYS_rt_sigaction, a0, a1, a2, a3);
        }
        case SYS_rt_sigprocmask: {
            // Update uc->uc_sigmask directly so rt_sigreturn commits the guest's signal mask!
            // (Calling raw SYS_rt_sigprocmask inside a signal handler would be overwritten on rt_sigreturn.)
            auto* uc = static_cast<ucontext_t*>(uctx_void);
            if (!uc) return -EFAULT;
            size_t sz = static_cast<size_t>(a3);
            if (sz == 0 || sz > sizeof(uint64_t)) sz = sizeof(uint64_t);
            uint64_t cur = 0;
            s_memcpy(&cur, &uc->uc_sigmask, sz);
            if (a2) {
                s_memcpy(reinterpret_cast<void*>(a2), &cur, sz);
            }
            if (a1) {
                uint64_t set = 0;
                s_memcpy(&set, reinterpret_cast<const void*>(a1), sz);
                if (a0 == SIG_BLOCK) {
                    cur |= set;
                } else if (a0 == SIG_UNBLOCK) {
                    cur &= ~set;
                } else if (a0 == SIG_SETMASK) {
                    cur = set;
                } else {
                    return -EINVAL;
                }
                // Never allow guest to block SIGSYS or SIGKILL/SIGSTOP.
                cur &= ~((1ULL << (SIGSYS - 1)) | (1ULL << (SIGKILL - 1)) | (1ULL << (SIGSTOP - 1)));
                s_memcpy(&uc->uc_sigmask, &cur, sz);
            }
            return 0;
        }

        case SYS_sigaltstack: {
            // Keep smtrt's real SA_ONSTACK SIGSYS altstack strictly private from the guest!
            // Calling raw SYS_sigaltstack inside our SIGSYS handler both fails with -EPERM on
            // set (because we are currently SS_ONSTACK) and leaks SS_ONSTACK=1 + smtrt's stack
            // into ART's Thread::MadviseAwayAlternateSignalStack(), tripping CHECK_EQ(SS_ONSTACK, 0).
            if (a1) {
                stack_t empty{};
                empty.ss_sp = nullptr;
                empty.ss_flags = SS_DISABLE;
                empty.ss_size = 0;
                s_memcpy(reinterpret_cast<void*>(a1), &empty, sizeof(empty));
            }
            return 0;
        }

        // --- Signals strictly sandboxed to container PIDs (never allow pid == 0 or -1!) ---
        case SYS_kill: {
            pid_t target = static_cast<pid_t>(a0);
            if (target == 0 || target == -1) return -EPERM;
            pid_t check = (target < -1) ? -target : target;
            if (!proc_is_container_pid(check)) return -EPERM;
            return raw_sys2(SYS_kill, a0, a1);
        }
        case SYS_tgkill: {
            pid_t target = static_cast<pid_t>(a0);
            if (target <= 0 || !proc_is_container_pid(target)) return -EPERM;
            return raw_sys3(SYS_tgkill, a0, a1, a2);
        }

        case SYS_uname: {
            long r = raw_sys1(SYS_uname, a0);
            if (r == 0) {
                auto* u = reinterpret_cast<struct utsname*>(a0);
                s_strlcpy(u->nodename, "smartisan-container", sizeof(u->nodename));
            }
            return r;
        }

        case SYS_inotify_add_watch: {
            ResolvedPath rp;
            if (!vfs_resolve(AT_FDCWD, reinterpret_cast<const char*>(a1), true, rp)) return -ENOENT;
            return raw_sys3(SYS_inotify_add_watch, a0, reinterpret_cast<long>(rp.host_path), a2);
        }

        default:
            return raw_sys6(nr, a0, a1, a2, a3, a4, a5);
    }
}

}  // namespace smtrt
