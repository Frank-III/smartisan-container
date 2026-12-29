// Host unit test for purely in-process virtual AF_NETLINK sockets (netlink.cc).
#define SMT_NETLINK_HOST_TEST 1

#include <cassert>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <linux/if_arp.h>
#include <linux/if_link.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include "vfs.h"
#include "netlink.h"

namespace smtrt {
// Minimal VFD table & libc wrappers for standalone host test of netlink.cc
void s_memset(void* dst, int v, size_t n) { std::memset(dst, v, n); }
void s_memcpy(void* dst, const void* src, size_t n) { std::memcpy(dst, src, n); }
static VfdEntry g_test_vfds[MAX_VFDS];
VfdEntry* vfd_get(int fd) { return (fd >= 0 && fd < MAX_VFDS) ? &g_test_vfds[fd] : nullptr; }
void vfd_clear(int fd) { if (fd >= 0 && fd < MAX_VFDS) std::memset(&g_test_vfds[fd], 0, sizeof(VfdEntry)); }
void vfd_dup(int oldfd, int newfd) {
    if (oldfd >= 0 && oldfd < MAX_VFDS && newfd >= 0 && newfd < MAX_VFDS)
        g_test_vfds[newfd] = g_test_vfds[oldfd];
}
}  // namespace smtrt

#include "netlink.cc"

using namespace smtrt;

int main() {
    // 1. NETLINK_INET_DIAG stays EPROTONOSUPPORT (SkDestroyListener guard)
    assert(netlink_socket(SOCK_DGRAM | SOCK_CLOEXEC, NETLINK_INET_DIAG) == -EPROTONOSUPPORT);

    // 2. NETLINK_ROUTE socket (EthernetNetlinkMonitor / NsdService flow)
    long fd_l = netlink_socket(SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, NETLINK_ROUTE);
    assert(fd_l >= 0);
    int fd = static_cast<int>(fd_l);
    VfdEntry* v = vfd_get(fd);
    assert(v && v->kind == VFD_NETLINK && v->nl_peer_fd >= 0);
    assert(netlink_is_peer_fd(v->nl_peer_fd));

    // setsockopt SO_RCVBUF & SOL_NETLINK membership
    int rcvbuf = 262144;
    assert(netlink_setsockopt(v, fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf)) == 0);
    int grp = RTNLGRP_LINK;
    assert(netlink_setsockopt(v, fd, SOL_NETLINK, NETLINK_ADD_MEMBERSHIP, &grp, sizeof(grp)) == 0);

    // bind with RTMGRP_LINK, connect to kernel, getsockname
    struct sockaddr_nl sa{};
    sa.nl_family = AF_NETLINK;
    sa.nl_pid = 0;
    sa.nl_groups = RTMGRP_LINK;
    assert(netlink_bind(v, reinterpret_cast<struct sockaddr*>(&sa), sizeof(sa)) == 0);

    struct sockaddr_nl kaddr{};
    kaddr.nl_family = AF_NETLINK;
    assert(netlink_connect(v, reinterpret_cast<struct sockaddr*>(&kaddr), sizeof(kaddr)) == 0);

    struct sockaddr_nl bound{};
    socklen_t blen = sizeof(bound);
    assert(netlink_getsockname(v, reinterpret_cast<struct sockaddr*>(&bound), &blen) == 0);
    assert(bound.nl_family == AF_NETLINK);
    assert(bound.nl_pid == static_cast<uint32_t>(getpid()));
    assert(bound.nl_groups == RTMGRP_LINK);

    // Passive non-blocking read before any request -> EAGAIN (no spurious events)
    uint8_t buf[512];
    assert(netlink_read(v, fd, buf, sizeof(buf)) == -EAGAIN);

    // 3. EthernetNetlinkMonitor.requestLinkDump(): Os.write(RTM_GETLINK | NLM_F_DUMP)
    struct {
        struct nlmsghdr hdr;
        struct rtgenmsg gen;
    } req{};
    req.hdr.nlmsg_len = sizeof(req);
    req.hdr.nlmsg_type = RTM_GETLINK;
    req.hdr.nlmsg_flags = NLM_F_REQUEST | NLM_F_DUMP;
    req.hdr.nlmsg_seq = 42;
    req.gen.rtgen_family = AF_UNSPEC;
    assert(netlink_write(v, &req, sizeof(req)) == static_cast<long>(sizeof(req)));

    // Poll must see POLLIN immediately
    struct pollfd pfd{fd, POLLIN, 0};
    assert(poll(&pfd, 1, 100) == 1 && (pfd.revents & POLLIN));

    // Receive RTM_NEWLINK (lo) with kernel src_addr (nl_pid == 0)
    struct sockaddr_nl src{};
    socklen_t srclen = sizeof(src);
    long n1 = netlink_recvfrom(v, fd, buf, sizeof(buf), 0,
                               reinterpret_cast<struct sockaddr*>(&src), &srclen);
    assert(n1 >= static_cast<long>(sizeof(struct nlmsghdr) + sizeof(struct ifinfomsg)));
    assert(src.nl_family == AF_NETLINK && src.nl_pid == 0 && srclen == sizeof(src));
    struct nlmsghdr h1{};
    std::memcpy(&h1, buf, sizeof(h1));
    assert(h1.nlmsg_type == RTM_NEWLINK && h1.nlmsg_seq == 42 && h1.nlmsg_len == static_cast<uint32_t>(n1));
    struct ifinfomsg ifi{};
    std::memcpy(&ifi, buf + sizeof(h1), sizeof(ifi));
    assert(ifi.ifi_index == 1 && ifi.ifi_type == ARPHRD_LOOPBACK);

    // Receive NLMSG_DONE via recvmsg
    struct iovec riov{buf, sizeof(buf)};
    struct sockaddr_nl rsrc{};
    struct msghdr rmh{};
    rmh.msg_name = &rsrc;
    rmh.msg_namelen = sizeof(rsrc);
    rmh.msg_iov = &riov;
    rmh.msg_iovlen = 1;
    long n2 = netlink_recvmsg(v, fd, &rmh, 0);
    assert(n2 == 20);
    assert(rsrc.nl_family == AF_NETLINK && rsrc.nl_pid == 0 && rmh.msg_namelen == sizeof(rsrc));
    struct nlmsghdr h2{};
    std::memcpy(&h2, buf, sizeof(h2));
    assert(h2.nlmsg_type == NLMSG_DONE && h2.nlmsg_seq == 42);
    int32_t done_err = -1;
    std::memcpy(&done_err, buf + sizeof(h2), sizeof(done_err));
    assert(done_err == 0);

    // 4. RTM_GETADDR dump -> RTM_NEWADDR (127.0.0.1/8) + NLMSG_DONE
    req.hdr.nlmsg_type = RTM_GETADDR;
    req.hdr.nlmsg_seq = 43;
    assert(netlink_sendto(v, &req, sizeof(req), 0, reinterpret_cast<struct sockaddr*>(&kaddr), sizeof(kaddr)) ==
           static_cast<long>(sizeof(req)));
    long na1 = netlink_read(v, fd, buf, sizeof(buf));
    assert(na1 >= static_cast<long>(sizeof(struct nlmsghdr) + sizeof(struct ifaddrmsg)));
    std::memcpy(&h1, buf, sizeof(h1));
    assert(h1.nlmsg_type == RTM_NEWADDR && h1.nlmsg_seq == 43);
    long na2 = netlink_read(v, fd, buf, sizeof(buf));
    assert(na2 == 20);
    std::memcpy(&h2, buf, sizeof(h2));
    assert(h2.nlmsg_type == NLMSG_DONE && h2.nlmsg_seq == 43);

    // 5. RTM_GETROUTE dump -> empty (NLMSG_DONE directly)
    req.hdr.nlmsg_type = RTM_GETROUTE;
    req.hdr.nlmsg_seq = 44;
    assert(netlink_write(v, &req, sizeof(req)) == static_cast<long>(sizeof(req)));
    long nr = netlink_read(v, fd, buf, sizeof(buf));
    assert(nr == 20);
    std::memcpy(&h2, buf, sizeof(h2));
    assert(h2.nlmsg_type == NLMSG_DONE && h2.nlmsg_seq == 44);

    // 6. NLM_F_ACK -> NLMSG_ERROR(error=0)
    struct nlmsghdr ack_req{};
    ack_req.nlmsg_len = sizeof(ack_req);
    ack_req.nlmsg_type = RTM_NEWROUTE;
    ack_req.nlmsg_flags = NLM_F_REQUEST | NLM_F_ACK;
    ack_req.nlmsg_seq = 45;
    assert(netlink_write(v, &ack_req, sizeof(ack_req)) == static_cast<long>(sizeof(ack_req)));
    long ne = netlink_read(v, fd, buf, sizeof(buf));
    assert(ne == static_cast<long>(sizeof(struct nlmsghdr) + sizeof(struct nlmsgerr)));
    struct nlmsgerr nerr{};
    std::memcpy(&nerr, buf + sizeof(struct nlmsghdr), sizeof(nerr));
    assert(nerr.error == 0 && nerr.msg.nlmsg_seq == 45);

    // 7. Close cleans up peer fd cleanly
    int peer = v->nl_peer_fd;
    netlink_on_close(fd);
    vfd_clear(fd);
    close(fd);
    assert(!netlink_is_peer_fd(peer));

    // 8. NETLINK_KOBJECT_UEVENT passive listener
    long ufd_l = netlink_socket(SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, NETLINK_KOBJECT_UEVENT);
    assert(ufd_l >= 0);
    int ufd = static_cast<int>(ufd_l);
    VfdEntry* uv = vfd_get(ufd);
    sa.nl_groups = 1;
    assert(netlink_bind(uv, reinterpret_cast<struct sockaddr*>(&sa), sizeof(sa)) == 0);
    assert(netlink_read(uv, ufd, buf, sizeof(buf)) == -EAGAIN);
    netlink_on_close(ufd);
    vfd_clear(ufd);
    close(ufd);

    // 9. NETLINK_GENERIC CTRL_CMD_GETFAMILY returns immediate NLMSG_ERROR(-ENOENT) (no Nl80211Proxy hang)
    long gfd_l = netlink_socket(SOCK_DGRAM | SOCK_CLOEXEC, NETLINK_GENERIC);
    assert(gfd_l >= 0);
    int gfd = static_cast<int>(gfd_l);
    VfdEntry* gv = vfd_get(gfd);
    struct nlmsghdr genl_req{};
    genl_req.nlmsg_len = sizeof(genl_req);
    genl_req.nlmsg_type = 0x10;  // GENL_ID_CTRL
    genl_req.nlmsg_flags = NLM_F_REQUEST;
    genl_req.nlmsg_seq = 99;
    assert(netlink_write(gv, &genl_req, sizeof(genl_req)) == static_cast<long>(sizeof(genl_req)));
    long ng = netlink_read(gv, gfd, buf, sizeof(buf));
    assert(ng == static_cast<long>(sizeof(struct nlmsghdr) + sizeof(struct nlmsgerr)));
    std::memcpy(&nerr, buf + sizeof(struct nlmsghdr), sizeof(nerr));
    assert(nerr.error == -ENOENT && nerr.msg.nlmsg_seq == 99);
    netlink_on_close(gfd);
    vfd_clear(gfd);
    close(gfd);

    std::printf("PASS test_virtual_netlink: ROUTE(link/addr/route/ack) + UEVENT + GENERIC(-ENOENT) + INET_DIAG\n");
    return 0;
}
