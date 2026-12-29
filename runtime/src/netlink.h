#pragma once

#include "vfs.h"

#include <cstddef>
#include <cstdint>
#include <sys/socket.h>

namespace smtrt {

// Purely in-process virtual AF_NETLINK socket emulation (socketpair-backed).
// Handles NETLINK_ROUTE (and other non-INET_DIAG netlink protocols) inside the
// guest process without issuing kernel AF_NETLINK bind/send syscalls that
// Enforcing SELinux denies to untrusted_app.
long netlink_socket(int type, int proto);
long netlink_bind(VfdEntry* v, const struct sockaddr* addr, socklen_t len);
long netlink_connect(VfdEntry* v, const struct sockaddr* addr, socklen_t len);
long netlink_getsockname(VfdEntry* v, struct sockaddr* addr, socklen_t* len);
long netlink_getpeername(VfdEntry* v, struct sockaddr* addr, socklen_t* len);
long netlink_setsockopt(VfdEntry* v, int fd, int level, int optname,
                        const void* optval, socklen_t optlen);
long netlink_getsockopt(VfdEntry* v, int fd, int level, int optname,
                        void* optval, socklen_t* optlen);
long netlink_write(VfdEntry* v, const void* buf, size_t count);
long netlink_sendto(VfdEntry* v, const void* buf, size_t len, int flags,
                    const struct sockaddr* dest_addr, socklen_t addrlen);
long netlink_sendmsg(VfdEntry* v, const struct msghdr* msg, int flags);
long netlink_read(VfdEntry* v, int fd, void* buf, size_t count);
long netlink_recvfrom(VfdEntry* v, int fd, void* buf, size_t len, int flags,
                      struct sockaddr* src_addr, socklen_t* addrlen);
long netlink_recvmsg(VfdEntry* v, int fd, struct msghdr* msg, int flags);

// Lifecycle helpers for close/dup protection of the internal peer fd.
void netlink_on_close(int fd);
bool netlink_is_peer_fd(int fd);

}  // namespace smtrt
