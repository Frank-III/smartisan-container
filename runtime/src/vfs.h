#pragma once

#include <cstddef>
#include <cstdint>
#include <sys/types.h>

namespace smtrt {

enum VfdKind : uint8_t {
    VFD_NONE = 0,
    VFD_BINDER = 1,
    VFD_ASHMEM = 2,
    VFD_SELINUX_ENFORCE = 3,
    VFD_SELINUX_STATUS = 4,
    VFD_SELINUX_ATTR = 5,
    VFD_KMSG = 6,
    VFD_PROP_SOCKET = 7,
    VFD_INPUT = 8,
    VFD_SELINUX_POLICYVERS = 9,
    VFD_NETLINK = 10,
    VFD_STATIC_TEXT = 11,
};

struct VfdEntry {
    VfdKind kind;
    uint8_t domain;        // binder domain (0/1/2)
    uint8_t nonblock;      // 1 if opened with O_NONBLOCK
    int32_t binder_proc;   // index into BinderDomain::procs
    int32_t nl_peer_fd;    // virtual AF_NETLINK peer socketpair fd
    int32_t nl_proto;      // virtual AF_NETLINK protocol (NETLINK_ROUTE, etc.)
    uint32_t nl_pid;       // virtual AF_NETLINK bound port id
    uint32_t nl_groups;    // virtual AF_NETLINK multicast group mask
    const char* static_text; // virtual read-only /proc/* text payload
    size_t ashmem_size;
    char ashmem_name[64];
    size_t read_offset;
};

constexpr int MAX_VFDS = 1024;

// Virtual FD table management.
VfdEntry* vfd_get(int fd);
void vfd_clear(int fd);
void vfd_dup(int oldfd, int newfd);

// Virtual path classification.
enum VPathKind {
    VPATH_ROOTFS,        // Mapped into <rootfs>/...
    VPATH_PASSTHROUGH,   // Real host path (/proc/self/maps, /dev/urandom, /dev/null, etc.)
    VPATH_BINDER,        // /dev/binder, /dev/hwbinder, /dev/vndbinder
    VPATH_ASHMEM,        // /dev/ashmem
    VPATH_SELINUX,       // /sys/fs/selinux/*
    VPATH_PROC_ATTR,     // /proc/self/attr/* or /proc/<pid>/attr/*
    VPATH_KMSG,          // /dev/kmsg
    VPATH_INPUT,         // /dev/input/event0
    VPATH_STATIC_TEXT,   // Virtual read-only /proc/* entries blocked by Enforcing SELinux
};

struct ResolvedPath {
    VPathKind kind;
    uint8_t binder_domain;
    char guest_path[1024];  // Normalized absolute guest path (starts with '/')
    char host_path[1024];   // Actual host path to pass to host syscalls
};

// Resolve a guest path (relative to dirfd or AT_FDCWD) into a normalized guest path
// and a host path, walking symlinks inside the container rootfs so absolute symlinks
// (e.g. /system/bin/linker64 -> /apex/com.android.runtime/bin/linker64) stay trapped inside rootfs.
bool vfs_resolve(int dirfd, const char* path, bool follow_last_symlink, ResolvedPath& out);

// Convert a host path back to a guest path (for getcwd / readlink of /proc/self/fd).
bool vfs_host_to_guest(const char* host_path, char* guest_out, size_t out_size);

// Open a virtual device / pseudo-file handled by smtrt.
long vfs_open_virtual(const ResolvedPath& rp, int flags);

// Translate a filesystem Unix socket path (/dev/socket/foo) into an isolated abstract socket name.
// Returns length of abstract sun_path (including leading NUL), or 0 if unchanged.
size_t vfs_translate_unix_sock(const char* guest_sock_path, char* abstract_out, size_t max_len);

}  // namespace smtrt
