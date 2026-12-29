#include "netlink.h"
#include "common.h"

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <linux/if_arp.h>
#include <linux/if_link.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <unistd.h>

#ifndef SOL_NETLINK
#define SOL_NETLINK 270
#endif
#ifndef NETLINK_ADD_MEMBERSHIP
#define NETLINK_ADD_MEMBERSHIP 1
#endif
#ifndef NETLINK_DROP_MEMBERSHIP
#define NETLINK_DROP_MEMBERSHIP 2
#endif
#ifndef SO_RCVBUFFORCE
#define SO_RCVBUFFORCE 33
#endif
#ifndef IF_OPER_UNKNOWN
#define IF_OPER_UNKNOWN 0
#endif

namespace smtrt {

namespace {

#ifdef SMT_NETLINK_HOST_TEST
inline long nl_socketpair(int dom, int type, int proto, int sv[2]) {
    int r = ::socketpair(dom, type, proto, sv);
    return r < 0 ? -errno : 0;
}
inline long nl_fcntl(int fd, int cmd, long arg) {
    int r = ::fcntl(fd, cmd, arg);
    return r < 0 ? -errno : r;
}
inline long nl_close(int fd) {
    int r = ::close(fd);
    return r < 0 ? -errno : 0;
}
inline long nl_getpid() {
    return ::getpid();
}
inline long nl_setsockopt(int fd, int level, int opt, const void* val, socklen_t len) {
    int r = ::setsockopt(fd, level, opt, val, len);
    return r < 0 ? -errno : 0;
}
inline long nl_getsockopt(int fd, int level, int opt, void* val, socklen_t* len) {
    int r = ::getsockopt(fd, level, opt, val, len);
    return r < 0 ? -errno : 0;
}
inline long nl_sendto(int fd, const void* buf, size_t len, int flags) {
    ssize_t r = ::sendto(fd, buf, len, flags, nullptr, 0);
    return r < 0 ? -errno : r;
}
inline long nl_read(int fd, void* buf, size_t count) {
    ssize_t r = ::read(fd, buf, count);
    return r < 0 ? -errno : r;
}
inline long nl_recvfrom(int fd, void* buf, size_t len, int flags) {
    ssize_t r = ::recvfrom(fd, buf, len, flags, nullptr, nullptr);
    return r < 0 ? -errno : r;
}
inline long nl_recvmsg(int fd, struct msghdr* msg, int flags) {
    ssize_t r = ::recvmsg(fd, msg, flags);
    return r < 0 ? -errno : r;
}
#else
inline long nl_socketpair(int dom, int type, int proto, int sv[2]) {
    return raw_sys4(SYS_socketpair, dom, type, proto, reinterpret_cast<long>(sv));
}
inline long nl_fcntl(int fd, int cmd, long arg) {
    return raw_sys3(SYS_fcntl, fd, cmd, arg);
}
inline long nl_close(int fd) {
    return raw_sys1(SYS_close, fd);
}
inline long nl_getpid() {
    return raw_sys0(SYS_getpid);
}
inline long nl_setsockopt(int fd, int level, int opt, const void* val, socklen_t len) {
    return raw_sys5(SYS_setsockopt, fd, level, opt, reinterpret_cast<long>(val), len);
}
inline long nl_getsockopt(int fd, int level, int opt, void* val, socklen_t* len) {
    return raw_sys5(SYS_getsockopt, fd, level, opt, reinterpret_cast<long>(val),
                    reinterpret_cast<long>(len));
}
inline long nl_sendto(int fd, const void* buf, size_t len, int flags) {
    return raw_sys6(SYS_sendto, fd, reinterpret_cast<long>(buf), static_cast<long>(len), flags, 0, 0);
}
inline long nl_read(int fd, void* buf, size_t count) {
    return raw_sys3(SYS_read, fd, reinterpret_cast<long>(buf), static_cast<long>(count));
}
inline long nl_recvfrom(int fd, void* buf, size_t len, int flags) {
    return raw_sys6(SYS_recvfrom, fd, reinterpret_cast<long>(buf), static_cast<long>(len), flags, 0, 0);
}
inline long nl_recvmsg(int fd, struct msghdr* msg, int flags) {
    return raw_sys3(SYS_recvmsg, fd, reinterpret_cast<long>(msg), flags);
}
#endif

inline size_t nl_align4(size_t n) { return (n + 3u) & ~3u; }

size_t append_rta(uint8_t* dst, size_t cap, size_t pos, uint16_t type,
                  const void* payload, size_t plen) {
    size_t rta_len = sizeof(struct rtattr) + plen;
    size_t padded = nl_align4(rta_len);
    if (pos + padded > cap) return pos;
    s_memset(dst + pos, 0, padded);
    struct rtattr rta{};
    rta.rta_len = static_cast<uint16_t>(rta_len);
    rta.rta_type = type;
    s_memcpy(dst + pos, &rta, sizeof(rta));
    if (plen > 0 && payload) {
        s_memcpy(dst + pos + sizeof(rta), payload, plen);
    }
    return pos + padded;
}

void push_nl_packet(int peer_fd, const void* pkt, size_t len) {
    if (peer_fd < 0 || !pkt || len == 0) return;
    (void)nl_sendto(peer_fd, pkt, len, MSG_DONTWAIT | MSG_NOSIGNAL);
}

void push_nlmsg_done(int peer_fd, uint32_t seq, uint32_t pid) {
    struct {
        struct nlmsghdr hdr;
        int32_t err;
    } msg{};
    msg.hdr.nlmsg_len = sizeof(msg);
    msg.hdr.nlmsg_type = NLMSG_DONE;
    msg.hdr.nlmsg_flags = NLM_F_MULTI;
    msg.hdr.nlmsg_seq = seq;
    msg.hdr.nlmsg_pid = pid;
    msg.err = 0;
    push_nl_packet(peer_fd, &msg, sizeof(msg));
}

void push_nlmsg_ack(int peer_fd, const struct nlmsghdr& req, uint32_t pid, int32_t err_code) {
    struct {
        struct nlmsghdr hdr;
        struct nlmsgerr err;
    } msg{};
    msg.hdr.nlmsg_len = sizeof(msg);
    msg.hdr.nlmsg_type = NLMSG_ERROR;
    msg.hdr.nlmsg_flags = 0;
    msg.hdr.nlmsg_seq = req.nlmsg_seq;
    msg.hdr.nlmsg_pid = pid;
    msg.err.error = err_code;
    msg.err.msg = req;
    push_nl_packet(peer_fd, &msg, sizeof(msg));
}

void push_rtm_newlink_lo(int peer_fd, uint32_t seq, uint32_t pid) {
    uint8_t buf[256];
    s_memset(buf, 0, sizeof(buf));
    size_t pos = sizeof(struct nlmsghdr);

    struct ifinfomsg ifi{};
    ifi.ifi_family = AF_UNSPEC;
    ifi.ifi_type = ARPHRD_LOOPBACK;
    ifi.ifi_index = 1;
    ifi.ifi_flags = IFF_UP | IFF_LOOPBACK | IFF_RUNNING;
    ifi.ifi_change = 0;
    s_memcpy(buf + pos, &ifi, sizeof(ifi));
    pos += nl_align4(sizeof(ifi));

    const char ifname[] = "lo";
    pos = append_rta(buf, sizeof(buf), pos, IFLA_IFNAME, ifname, sizeof(ifname));
    uint32_t mtu = 65536;
    pos = append_rta(buf, sizeof(buf), pos, IFLA_MTU, &mtu, sizeof(mtu));
    uint8_t oper = IF_OPER_UNKNOWN;
    pos = append_rta(buf, sizeof(buf), pos, IFLA_OPERSTATE, &oper, sizeof(oper));
    uint8_t mac[6] = {0, 0, 0, 0, 0, 0};
    pos = append_rta(buf, sizeof(buf), pos, IFLA_ADDRESS, mac, sizeof(mac));
    pos = append_rta(buf, sizeof(buf), pos, IFLA_BROADCAST, mac, sizeof(mac));

    struct nlmsghdr hdr{};
    hdr.nlmsg_len = static_cast<uint32_t>(pos);
    hdr.nlmsg_type = RTM_NEWLINK;
    hdr.nlmsg_flags = NLM_F_MULTI;
    hdr.nlmsg_seq = seq;
    hdr.nlmsg_pid = pid;
    s_memcpy(buf, &hdr, sizeof(hdr));
    push_nl_packet(peer_fd, buf, pos);
}

void push_rtm_newaddr_lo(int peer_fd, uint32_t seq, uint32_t pid) {
    uint8_t buf[256];
    s_memset(buf, 0, sizeof(buf));
    size_t pos = sizeof(struct nlmsghdr);

    struct ifaddrmsg ifa{};
    ifa.ifa_family = AF_INET;
    ifa.ifa_prefixlen = 8;
    ifa.ifa_flags = IFA_F_PERMANENT;
    ifa.ifa_scope = RT_SCOPE_HOST;
    ifa.ifa_index = 1;
    s_memcpy(buf + pos, &ifa, sizeof(ifa));
    pos += nl_align4(sizeof(ifa));

    uint8_t lo_ip[4] = {127, 0, 0, 1};
    pos = append_rta(buf, sizeof(buf), pos, IFA_ADDRESS, lo_ip, sizeof(lo_ip));
    pos = append_rta(buf, sizeof(buf), pos, IFA_LOCAL, lo_ip, sizeof(lo_ip));
    const char label[] = "lo";
    pos = append_rta(buf, sizeof(buf), pos, IFA_LABEL, label, sizeof(label));

    struct nlmsghdr hdr{};
    hdr.nlmsg_len = static_cast<uint32_t>(pos);
    hdr.nlmsg_type = RTM_NEWADDR;
    hdr.nlmsg_flags = NLM_F_MULTI;
    hdr.nlmsg_seq = seq;
    hdr.nlmsg_pid = pid;
    s_memcpy(buf, &hdr, sizeof(hdr));
    push_nl_packet(peer_fd, buf, pos);
}

void handle_netlink_tx_payload(VfdEntry* v, const uint8_t* data, size_t len) {
    if (!v || v->nl_peer_fd < 0 || !data || len < sizeof(struct nlmsghdr)) return;
    struct nlmsghdr req{};
    s_memcpy(&req, data, sizeof(req));
    if (req.nlmsg_len < sizeof(struct nlmsghdr)) return;

    uint32_t pid = v->nl_pid ? v->nl_pid : static_cast<uint32_t>(nl_getpid());
    bool is_dump = (req.nlmsg_flags & NLM_F_DUMP) == NLM_F_DUMP;
    bool want_ack = (req.nlmsg_flags & NLM_F_ACK) != 0;

    if (v->nl_proto == NETLINK_ROUTE) {
        if (is_dump) {
            if (req.nlmsg_type == RTM_GETLINK) {
                push_rtm_newlink_lo(v->nl_peer_fd, req.nlmsg_seq, pid);
            } else if (req.nlmsg_type == RTM_GETADDR) {
                push_rtm_newaddr_lo(v->nl_peer_fd, req.nlmsg_seq, pid);
            }
            push_nlmsg_done(v->nl_peer_fd, req.nlmsg_seq, pid);
            return;
        }
        if (req.nlmsg_type == RTM_GETLINK) {
            push_rtm_newlink_lo(v->nl_peer_fd, req.nlmsg_seq, pid);
            return;
        }
        if (req.nlmsg_type == RTM_GETADDR) {
            push_rtm_newaddr_lo(v->nl_peer_fd, req.nlmsg_seq, pid);
            return;
        }
        if (want_ack) {
            push_nlmsg_ack(v->nl_peer_fd, req, pid, 0);
        }
        return;
    }

    if (v->nl_proto == NETLINK_GENERIC) {
        if (is_dump) {
            push_nlmsg_done(v->nl_peer_fd, req.nlmsg_seq, pid);
        } else {
            // No nl80211/genetlink families exist in the container; return -ENOENT immediately
            // so callers like Nl80211Proxy do not block waiting on SO_RCVTIMEO.
            push_nlmsg_ack(v->nl_peer_fd, req, pid, -ENOENT);
        }
        return;
    }

    if (is_dump) {
        push_nlmsg_done(v->nl_peer_fd, req.nlmsg_seq, pid);
    } else if (want_ack) {
        push_nlmsg_ack(v->nl_peer_fd, req, pid, 0);
    } else if ((req.nlmsg_flags & NLM_F_REQUEST) != 0) {
        push_nlmsg_ack(v->nl_peer_fd, req, pid, -EOPNOTSUPP);
    }
}

void write_kernel_nl_addr(void* dst, socklen_t* lenp) {
    if (!dst || !lenp) return;
    struct sockaddr_nl kaddr{};
    kaddr.nl_family = AF_NETLINK;
    kaddr.nl_pad = 0;
    kaddr.nl_pid = 0;
    kaddr.nl_groups = 0;
    socklen_t copy_len = (*lenp < sizeof(kaddr)) ? *lenp : static_cast<socklen_t>(sizeof(kaddr));
    if (copy_len > 0) s_memcpy(dst, &kaddr, copy_len);
    *lenp = sizeof(kaddr);
}

}  // namespace

long netlink_socket(int type, int proto) {
    if (proto == NETLINK_INET_DIAG) {
        // Prevent SkDestroyListener from flooding ENOBUFS on host-wide socket closures.
        return -EPROTONOSUPPORT;
    }
    int base = type & ~(SOCK_CLOEXEC | SOCK_NONBLOCK);
    if (base != SOCK_RAW && base != SOCK_DGRAM) {
        return -ESOCKTNOSUPPORT;
    }
    int extra_flags = type & (SOCK_CLOEXEC | SOCK_NONBLOCK);
    int sv[2] = {-1, -1};
    long r = nl_socketpair(AF_UNIX, SOCK_DGRAM | extra_flags, 0, sv);
    if (r < 0) return r;

    // Relocate peer fd to high slot (>= 896) with CLOEXEC + NONBLOCK so guest close loops don't hit it.
    int peer = sv[1];
    long hi = nl_fcntl(peer, F_DUPFD_CLOEXEC, 896);
    if (hi >= 0) {
        nl_close(peer);
        peer = static_cast<int>(hi);
    } else {
        (void)nl_fcntl(peer, F_SETFD, FD_CLOEXEC);
    }
    (void)nl_fcntl(peer, F_SETFL, O_NONBLOCK);

    VfdEntry* v = vfd_get(sv[0]);
    if (!v) {
        nl_close(sv[0]);
        nl_close(peer);
        return -EMFILE;
    }
    s_memset(v, 0, sizeof(*v));
    v->kind = VFD_NETLINK;
    v->nonblock = (extra_flags & SOCK_NONBLOCK) ? 1 : 0;
    v->nl_peer_fd = peer;
    v->nl_proto = proto;
    v->nl_pid = 0;
    v->nl_groups = 0;
    return sv[0];
}

long netlink_bind(VfdEntry* v, const struct sockaddr* addr, socklen_t len) {
    if (!v || v->kind != VFD_NETLINK) return -EBADF;
    if (!addr || len < sizeof(struct sockaddr_nl)) return -EINVAL;
    struct sockaddr_nl nl{};
    s_memcpy(&nl, addr, sizeof(nl));
    if (nl.nl_family != AF_NETLINK) return -EAFNOSUPPORT;
    v->nl_groups = nl.nl_groups;
    v->nl_pid = nl.nl_pid ? nl.nl_pid : static_cast<uint32_t>(nl_getpid());
    return 0;
}

long netlink_connect(VfdEntry* v, const struct sockaddr* addr, socklen_t len) {
    if (!v || v->kind != VFD_NETLINK) return -EBADF;
    if (!addr || len < sizeof(struct sockaddr_nl)) return -EINVAL;
    struct sockaddr_nl nl{};
    s_memcpy(&nl, addr, sizeof(nl));
    if (nl.nl_family != AF_NETLINK) return -EAFNOSUPPORT;
    return 0;
}

long netlink_getsockname(VfdEntry* v, struct sockaddr* addr, socklen_t* len) {
    if (!v || v->kind != VFD_NETLINK) return -EBADF;
    if (!addr || !len) return -EFAULT;
    struct sockaddr_nl nl{};
    nl.nl_family = AF_NETLINK;
    nl.nl_pad = 0;
    nl.nl_pid = v->nl_pid;
    nl.nl_groups = v->nl_groups;
    socklen_t copy_len = (*len < sizeof(nl)) ? *len : static_cast<socklen_t>(sizeof(nl));
    if (copy_len > 0) s_memcpy(addr, &nl, copy_len);
    *len = sizeof(nl);
    return 0;
}

long netlink_getpeername(VfdEntry* v, struct sockaddr* addr, socklen_t* len) {
    if (!v || v->kind != VFD_NETLINK) return -EBADF;
    if (!addr || !len) return -EFAULT;
    write_kernel_nl_addr(addr, len);
    return 0;
}

long netlink_setsockopt(VfdEntry* v, int fd, int level, int optname,
                        const void* optval, socklen_t optlen) {
    if (!v || v->kind != VFD_NETLINK) return -EBADF;
    if (level == SOL_NETLINK) {
        if ((optname == NETLINK_ADD_MEMBERSHIP || optname == NETLINK_DROP_MEMBERSHIP) &&
            optval && optlen >= sizeof(int32_t)) {
            int32_t grp = 0;
            s_memcpy(&grp, optval, sizeof(grp));
            if (grp >= 1 && grp <= 32) {
                uint32_t bit = 1u << static_cast<uint32_t>(grp - 1);
                if (optname == NETLINK_ADD_MEMBERSHIP) v->nl_groups |= bit;
                else v->nl_groups &= ~bit;
            }
        }
        return 0;
    }
    if (level == SOL_SOCKET) {
        if (optname == SO_RCVBUFFORCE) {
            (void)nl_setsockopt(fd, SOL_SOCKET, SO_RCVBUF, optval, optlen);
            return 0;
        }
        long r = nl_setsockopt(fd, level, optname, optval, optlen);
        if (r == -EPERM || r == -EACCES) return 0;
        return r;
    }
    return 0;
}

long netlink_getsockopt(VfdEntry* v, int fd, int level, int optname,
                        void* optval, socklen_t* optlen) {
    if (!v || v->kind != VFD_NETLINK) return -EBADF;
    if (level == SOL_NETLINK) {
        if (optval && optlen && *optlen > 0) {
            s_memset(optval, 0, *optlen);
        }
        return 0;
    }
    return nl_getsockopt(fd, level, optname, optval, optlen);
}

long netlink_write(VfdEntry* v, const void* buf, size_t count) {
    if (!v || v->kind != VFD_NETLINK) return -EBADF;
    if (!buf && count > 0) return -EFAULT;
    handle_netlink_tx_payload(v, reinterpret_cast<const uint8_t*>(buf), count);
    return static_cast<long>(count);
}

long netlink_sendto(VfdEntry* v, const void* buf, size_t len, int flags,
                    const struct sockaddr* dest_addr, socklen_t addrlen) {
    (void)flags;
    if (!v || v->kind != VFD_NETLINK) return -EBADF;
    if (dest_addr && addrlen >= sizeof(struct sockaddr_nl)) {
        struct sockaddr_nl nl{};
        s_memcpy(&nl, dest_addr, sizeof(nl));
        if (nl.nl_family != AF_NETLINK) return -EAFNOSUPPORT;
    }
    if (!buf && len > 0) return -EFAULT;
    handle_netlink_tx_payload(v, reinterpret_cast<const uint8_t*>(buf), len);
    return static_cast<long>(len);
}

long netlink_sendmsg(VfdEntry* v, const struct msghdr* msg, int flags) {
    (void)flags;
    if (!v || v->kind != VFD_NETLINK) return -EBADF;
    if (!msg) return -EFAULT;
    uint8_t flat[1024];
    size_t total = 0;
    for (size_t i = 0; i < static_cast<size_t>(msg->msg_iovlen); ++i) {
        const struct iovec& iov = msg->msg_iov[i];
        if (iov.iov_len > 0 && iov.iov_base) {
            if (total < sizeof(flat)) {
                size_t room = sizeof(flat) - total;
                size_t copy = iov.iov_len < room ? iov.iov_len : room;
                s_memcpy(flat + total, iov.iov_base, copy);
            }
            total += iov.iov_len;
        }
    }
    handle_netlink_tx_payload(v, flat, total < sizeof(flat) ? total : sizeof(flat));
    return static_cast<long>(total);
}

long netlink_read(VfdEntry* v, int fd, void* buf, size_t count) {
    if (!v || v->kind != VFD_NETLINK) return -EBADF;
    return nl_read(fd, buf, count);
}

long netlink_recvfrom(VfdEntry* v, int fd, void* buf, size_t len, int flags,
                      struct sockaddr* src_addr, socklen_t* addrlen) {
    if (!v || v->kind != VFD_NETLINK) return -EBADF;
    long r = nl_recvfrom(fd, buf, len, flags);
    if (r >= 0 && src_addr && addrlen) {
        write_kernel_nl_addr(src_addr, addrlen);
    }
    return r;
}

long netlink_recvmsg(VfdEntry* v, int fd, struct msghdr* msg, int flags) {
    if (!v || v->kind != VFD_NETLINK) return -EBADF;
    if (!msg) return -EFAULT;
    struct msghdr local = *msg;
    void* orig_name = local.msg_name;
    socklen_t orig_namelen = local.msg_namelen;
    local.msg_name = nullptr;
    local.msg_namelen = 0;
    long r = nl_recvmsg(fd, &local, flags);
    if (r >= 0) {
        msg->msg_flags = local.msg_flags;
        msg->msg_controllen = local.msg_controllen;
        if (orig_name && orig_namelen > 0) {
            socklen_t nl_len = orig_namelen;
            write_kernel_nl_addr(orig_name, &nl_len);
            msg->msg_namelen = nl_len;
        } else {
            msg->msg_namelen = 0;
        }
    }
    return r;
}

void netlink_on_close(int fd) {
    VfdEntry* v = vfd_get(fd);
    if (!v || v->kind != VFD_NETLINK) return;
    int peer = v->nl_peer_fd;
    if (peer < 0) return;
    // Only close peer fd if no other open VFD slot shares it (dup/dup3/F_DUPFD).
    for (int i = 0; i < MAX_VFDS; ++i) {
        if (i == fd) continue;
        VfdEntry* other = vfd_get(i);
        if (other && other->kind == VFD_NETLINK && other->nl_peer_fd == peer) {
            return;
        }
    }
    (void)nl_close(peer);
}

bool netlink_is_peer_fd(int fd) {
    if (fd < 0) return false;
    for (int i = 0; i < MAX_VFDS; ++i) {
        VfdEntry* other = vfd_get(i);
        if (other && other->kind == VFD_NETLINK && other->nl_peer_fd == fd) {
            return true;
        }
    }
    return false;
}

}  // namespace smtrt
