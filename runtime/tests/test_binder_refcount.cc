#include "../src/arena.h"
#include "../src/binder.h"
#include "../src/vfs.h"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

namespace smtrt {
static VfdEntry g_test_vfds[1024];
VfdEntry* vfd_get(int fd) {
    if (fd < 0 || fd >= 1024) return nullptr;
    return &g_test_vfds[fd];
}
}  // namespace smtrt

// Minimal binder ABI definitions matching runtime/src/binder.cc.
namespace {

using binder_size_t = uint64_t;
using binder_uintptr_t = uint64_t;

#define B_PACK_CHARS(c1, c2, c3, c4) ((((c1) << 24)) | (((c2) << 16)) | (((c3) << 8)) | (c4))
#define B_TYPE_LARGE 0x85
constexpr uint32_t BINDER_TYPE_BINDER = B_PACK_CHARS('s', 'b', '*', B_TYPE_LARGE);
constexpr uint32_t BINDER_TYPE_HANDLE = B_PACK_CHARS('s', 'h', '*', B_TYPE_LARGE);
constexpr uint32_t TF_ONE_WAY = 0x01;

struct binder_write_read {
    binder_size_t write_size;
    binder_size_t write_consumed;
    binder_uintptr_t write_buffer;
    binder_size_t read_size;
    binder_size_t read_consumed;
    binder_uintptr_t read_buffer;
};

struct binder_transaction_data {
    union {
        uint32_t handle;
        binder_uintptr_t ptr;
    } target;
    binder_uintptr_t cookie;
    uint32_t code;
    uint32_t flags;
    int32_t sender_pid;
    uint32_t sender_euid;
    binder_size_t data_size;
    binder_size_t offsets_size;
    union {
        struct {
            binder_uintptr_t buffer;
            binder_uintptr_t offsets;
        } ptr;
        uint8_t buf[8];
    } data;
};

struct binder_object_header {
    uint32_t type;
};

struct flat_binder_object {
    struct binder_object_header hdr;
    uint32_t flags;
    union {
        binder_uintptr_t binder;
        uint32_t handle;
    };
    binder_uintptr_t cookie;
};

struct binder_ptr_cookie {
    binder_uintptr_t ptr;
    binder_uintptr_t cookie;
};

struct binder_handle_cookie {
    uint32_t handle;
    binder_uintptr_t cookie;
} __attribute__((packed));

#define BINDER_WRITE_READ _IOWR('b', 1, struct binder_write_read)
#define BINDER_SET_CONTEXT_MGR _IOW('b', 7, int32_t)

#define BR_TRANSACTION _IOR('r', 2, struct binder_transaction_data)
#define BR_DEAD_REPLY _IO('r', 5)
#define BR_TRANSACTION_COMPLETE _IO('r', 6)
#define BR_INCREFS _IOR('r', 7, struct binder_ptr_cookie)
#define BR_ACQUIRE _IOR('r', 8, struct binder_ptr_cookie)
#define BR_RELEASE _IOR('r', 9, struct binder_ptr_cookie)
#define BR_DECREFS _IOR('r', 10, struct binder_ptr_cookie)
#define BR_NOOP _IO('r', 12)
#define BR_SPAWN_LOOPER _IO('r', 13)
#define BR_DEAD_BINDER _IOR('r', 15, binder_uintptr_t)
#define BR_CLEAR_DEATH_NOTIFICATION_DONE _IOR('r', 16, binder_uintptr_t)

#define BC_TRANSACTION _IOW('c', 0, struct binder_transaction_data)
#define BC_FREE_BUFFER _IOW('c', 3, binder_uintptr_t)
#define BC_INCREFS _IOW('c', 4, uint32_t)
#define BC_ACQUIRE _IOW('c', 5, uint32_t)
#define BC_RELEASE _IOW('c', 6, uint32_t)
#define BC_DECREFS _IOW('c', 7, uint32_t)
#define BC_INCREFS_DONE _IOW('c', 8, struct binder_ptr_cookie)
#define BC_ACQUIRE_DONE _IOW('c', 9, struct binder_ptr_cookie)
#define BC_ENTER_LOOPER _IO('c', 12)
#define BC_REQUEST_DEATH_NOTIFICATION _IOW('c', 14, struct binder_handle_cookie)
#define BC_CLEAR_DEATH_NOTIFICATION _IOW('c', 15, struct binder_handle_cookie)

struct ReadResult {
    int saw_increfs = 0;
    int saw_acquire = 0;
    int saw_release = 0;
    int saw_decrefs = 0;
    int saw_txn = 0;
    int saw_dead_reply = 0;
    int saw_dead_binder = 0;
    int saw_clear_death_done = 0;
    uint64_t last_death_cookie = 0;
    binder_transaction_data last_txn{};
    binder_ptr_cookie last_pc{};
};

void write_cmd_only(int fd, const void* wbuf, size_t wlen) {
    binder_write_read bwr{};
    bwr.write_buffer = reinterpret_cast<uintptr_t>(wbuf);
    bwr.write_size = wlen;
    long r = smtrt::binder_ioctl(fd, BINDER_WRITE_READ, reinterpret_cast<unsigned long>(&bwr));
    assert(r == 0);
    assert(bwr.write_consumed == wlen);
}

ReadResult drain_read(int fd, const void* wbuf = nullptr, size_t wlen = 0) {
    uint8_t rbuf[512];
    binder_write_read bwr{};
    bwr.write_buffer = reinterpret_cast<uintptr_t>(wbuf);
    bwr.write_size = wlen;
    bwr.read_buffer = reinterpret_cast<uintptr_t>(rbuf);
    bwr.read_size = sizeof(rbuf);
    long r = smtrt::binder_ioctl(fd, BINDER_WRITE_READ, reinterpret_cast<unsigned long>(&bwr));
    assert(r == 0);

    ReadResult res{};
    const uint8_t* p = rbuf;
    const uint8_t* end = rbuf + bwr.read_consumed;
    while (p + sizeof(uint32_t) <= end) {
        uint32_t cmd = 0;
        std::memcpy(&cmd, p, sizeof(cmd));
        p += sizeof(cmd);
        switch (cmd) {
            case BR_NOOP:
            case BR_SPAWN_LOOPER:
            case BR_TRANSACTION_COMPLETE:
                break;
            case BR_INCREFS:
                std::memcpy(&res.last_pc, p, sizeof(res.last_pc));
                p += sizeof(res.last_pc);
                res.saw_increfs++;
                break;
            case BR_ACQUIRE:
                std::memcpy(&res.last_pc, p, sizeof(res.last_pc));
                p += sizeof(res.last_pc);
                res.saw_acquire++;
                break;
            case BR_RELEASE:
                std::memcpy(&res.last_pc, p, sizeof(res.last_pc));
                p += sizeof(res.last_pc);
                res.saw_release++;
                break;
            case BR_DECREFS:
                std::memcpy(&res.last_pc, p, sizeof(res.last_pc));
                p += sizeof(res.last_pc);
                res.saw_decrefs++;
                break;
            case BR_TRANSACTION:
                std::memcpy(&res.last_txn, p, sizeof(res.last_txn));
                p += sizeof(res.last_txn);
                res.saw_txn++;
                break;
            case BR_DEAD_REPLY:
                res.saw_dead_reply++;
                break;
            case BR_DEAD_BINDER:
                std::memcpy(&res.last_death_cookie, p, sizeof(res.last_death_cookie));
                p += sizeof(res.last_death_cookie);
                res.saw_dead_binder++;
                break;
            case BR_CLEAR_DEATH_NOTIFICATION_DONE:
                std::memcpy(&res.last_death_cookie, p, sizeof(res.last_death_cookie));
                p += sizeof(res.last_death_cookie);
                res.saw_clear_death_done++;
                break;
            default:
                assert(false && "unexpected BR command");
        }
    }
    return res;
}

void send_binder_to_ctxmgr(int sender_fd, uint64_t ptr, uint64_t cookie) {
    flat_binder_object fbo{};
    fbo.hdr.type = BINDER_TYPE_BINDER;
    fbo.flags = 0;
    fbo.binder = ptr;
    fbo.cookie = cookie;
    binder_size_t off = 0;

    struct {
        uint32_t cmd;
        binder_transaction_data tr;
    } __attribute__((packed)) pkt{};
    pkt.cmd = BC_TRANSACTION;
    pkt.tr.target.handle = 0;
    pkt.tr.code = 1;
    pkt.tr.flags = TF_ONE_WAY;
    pkt.tr.data_size = sizeof(fbo);
    pkt.tr.offsets_size = sizeof(off);
    pkt.tr.data.ptr.buffer = reinterpret_cast<uintptr_t>(&fbo);
    pkt.tr.data.ptr.offsets = reinterpret_cast<uintptr_t>(&off);
    write_cmd_only(sender_fd, &pkt, sizeof(pkt));
}

void send_done(int fd, uint32_t cmd, uint64_t ptr, uint64_t cookie) {
    struct {
        uint32_t cmd;
        binder_ptr_cookie pc;
    } __attribute__((packed)) pkt{cmd, {ptr, cookie}};
    write_cmd_only(fd, &pkt, sizeof(pkt));
}

void send_handle_cmd(int fd, uint32_t cmd, uint32_t handle) {
    struct {
        uint32_t cmd;
        uint32_t handle;
    } __attribute__((packed)) pkt{cmd, handle};
    write_cmd_only(fd, &pkt, sizeof(pkt));
}

void send_free_buffer(int fd, uint64_t buf) {
    struct {
        uint32_t cmd;
        binder_uintptr_t buf;
    } __attribute__((packed)) pkt{BC_FREE_BUFFER, buf};
    write_cmd_only(fd, &pkt, sizeof(pkt));
}

}  // namespace

int main() {
    char tmpdir[] = "/tmp/smt_binder_ref_XXXXXX";
    assert(mkdtemp(tmpdir) != nullptr);
    assert(smtrt::arena_create(tmpdir, "/bin/true", "", 768, 1696, 272, 0));

    // Proc A = receiver/context manager, Proc B = owner (e.g. SurfaceFlinger).
    int fd_recv = static_cast<int>(smtrt::binder_open(0, 0));
    int fd_owner = static_cast<int>(smtrt::binder_open(0, 0));
    assert(fd_recv >= 0 && fd_owner >= 0);
    assert(smtrt::binder_mmap(fd_recv, nullptr, smtrt::BINDER_SLICE_SIZE, PROT_READ, MAP_SHARED, 0) > 0);
    assert(smtrt::binder_mmap(fd_owner, nullptr, smtrt::BINDER_SLICE_SIZE, PROT_READ, MAP_SHARED, 0) > 0);
    assert(smtrt::binder_ioctl(fd_recv, BINDER_SET_CONTEXT_MGR, 0) == 0);
    uint32_t enter = BC_ENTER_LOOPER;
    write_cmd_only(fd_recv, &enter, sizeof(enter));
    write_cmd_only(fd_owner, &enter, sizeof(enter));

    // Case 1: Normal BpBinder lifecycle + BC_ACQUIRE_DONE barrier.
    // Owner sends BBinder(0x1111, 0x2222) -> Recv acquires -> BC_FREE_BUFFER -> Recv releases ->
    // BR_RELEASE must NOT be emitted until owner sends BC_ACQUIRE_DONE!
    send_binder_to_ctxmgr(fd_owner, 0x1111, 0x2222);
    ReadResult r_owner = drain_read(fd_owner);
    assert(r_owner.saw_increfs == 1 && r_owner.saw_acquire == 1);
    assert(r_owner.saw_release == 0 && r_owner.saw_decrefs == 0);

    ReadResult r_recv = drain_read(fd_recv);
    assert(r_recv.saw_txn == 1);
    auto* fbo = reinterpret_cast<const flat_binder_object*>(r_recv.last_txn.data.ptr.buffer);
    assert(fbo->hdr.type == BINDER_TYPE_HANDLE);
    uint32_t h1 = fbo->handle;
    assert(h1 > 0);

    // Recv acquires & frees buffer, then immediately releases BEFORE owner sends BC_ACQUIRE_DONE.
    send_handle_cmd(fd_recv, BC_INCREFS, h1);
    send_handle_cmd(fd_recv, BC_ACQUIRE, h1);
    send_free_buffer(fd_recv, r_recv.last_txn.data.ptr.buffer);
    send_handle_cmd(fd_recv, BC_RELEASE, h1);
    send_handle_cmd(fd_recv, BC_DECREFS, h1);

    // Owner has NOT yet sent BC_INCREFS_DONE / BC_ACQUIRE_DONE -> neither RELEASE nor DECREFS queued!
    auto& dom = smtrt::rt().arena->binder[0];
    assert(dom.procs[1].q_count == 0);

    // Owner sends BC_ACQUIRE_DONE -> BR_RELEASE is queued immediately, BR_DECREFS still waits for BC_INCREFS_DONE!
    send_done(fd_owner, BC_ACQUIRE_DONE, 0x1111, 0x2222);
    r_owner = drain_read(fd_owner);
    assert(r_owner.saw_release == 1 && r_owner.saw_decrefs == 0);
    assert(r_owner.last_pc.ptr == 0x1111 && r_owner.last_pc.cookie == 0x2222);

    // Owner sends BC_INCREFS_DONE -> BR_DECREFS is queued and node freed!
    send_done(fd_owner, BC_INCREFS_DONE, 0x1111, 0x2222);
    r_owner = drain_read(fd_owner);
    assert(r_owner.saw_decrefs == 1);
    assert(r_owner.last_pc.ptr == 0x1111 && r_owner.last_pc.cookie == 0x2222);

    // Case 2: Unread parcel freed by BC_FREE_BUFFER without ever calling BC_ACQUIRE -> clean release!
    send_binder_to_ctxmgr(fd_owner, 0x3333, 0x4444);
    r_owner = drain_read(fd_owner);
    assert(r_owner.saw_increfs == 1 && r_owner.saw_acquire == 1);
    send_done(fd_owner, BC_INCREFS_DONE, 0x3333, 0x4444);
    send_done(fd_owner, BC_ACQUIRE_DONE, 0x3333, 0x4444);

    r_recv = drain_read(fd_recv);
    assert(r_recv.saw_txn == 1);
    send_free_buffer(fd_recv, r_recv.last_txn.data.ptr.buffer);
    r_owner = drain_read(fd_owner);
    assert(r_owner.saw_release == 1 && r_owner.saw_decrefs == 1);

    // Case 3: Concurrent second delivery races with BC_RELEASE -> node MUST stay alive until 2nd BC_FREE_BUFFER!
    send_binder_to_ctxmgr(fd_owner, 0x5555, 0x6666);
    r_owner = drain_read(fd_owner);
    assert(r_owner.saw_increfs == 1 && r_owner.saw_acquire == 1);
    send_done(fd_owner, BC_INCREFS_DONE, 0x5555, 0x6666);
    send_done(fd_owner, BC_ACQUIRE_DONE, 0x5555, 0x6666);

    r_recv = drain_read(fd_recv);
    auto* fbo3 = reinterpret_cast<const flat_binder_object*>(r_recv.last_txn.data.ptr.buffer);
    uint32_t h3 = fbo3->handle;
    send_handle_cmd(fd_recv, BC_INCREFS, h3);
    send_handle_cmd(fd_recv, BC_ACQUIRE, h3);
    send_free_buffer(fd_recv, r_recv.last_txn.data.ptr.buffer);

    // Second delivery while h3 is active:
    send_binder_to_ctxmgr(fd_owner, 0x5555, 0x6666);
    r_owner = drain_read(fd_owner);
    assert(r_owner.saw_increfs == 0 && r_owner.saw_acquire == 0);  // already acquired

    // Old BpBinder drops BEFORE second parcel is read:
    send_handle_cmd(fd_recv, BC_RELEASE, h3);
    send_handle_cmd(fd_recv, BC_DECREFS, h3);
    assert(dom.procs[1].q_count == 0);  // MUST stay alive due to pending_strong == 1!

    // Now recv reads and frees second parcel without re-acquiring -> NOW released!
    r_recv = drain_read(fd_recv);
    assert(r_recv.saw_txn == 1);
    send_free_buffer(fd_recv, r_recv.last_txn.data.ptr.buffer);
    r_owner = drain_read(fd_owner);
    assert(r_owner.saw_release == 1 && r_owner.saw_decrefs == 1);

    // Case 4: Oneway BC_TRANSACTION + immediate BC_RELEASE/BC_DECREFS (e.g. IWakeLock::release()!).
    // Owner MUST NOT receive BR_RELEASE/BR_DECREFS while the oneway BR_TRANSACTION is in-flight;
    // they MUST be delivered immediately when owner calls BC_FREE_BUFFER after finishing transact()!
    send_binder_to_ctxmgr(fd_owner, 0x9999, 0xaaaa);
    r_owner = drain_read(fd_owner);
    assert(r_owner.saw_increfs == 1 && r_owner.saw_acquire == 1);
    send_done(fd_owner, BC_INCREFS_DONE, 0x9999, 0xaaaa);
    send_done(fd_owner, BC_ACQUIRE_DONE, 0x9999, 0xaaaa);
    r_recv = drain_read(fd_recv);
    auto* fbo_ow = reinterpret_cast<const flat_binder_object*>(r_recv.last_txn.data.ptr.buffer);
    uint32_t h_ow = fbo_ow->handle;
    send_handle_cmd(fd_recv, BC_INCREFS, h_ow);
    send_handle_cmd(fd_recv, BC_ACQUIRE, h_ow);
    send_free_buffer(fd_recv, r_recv.last_txn.data.ptr.buffer);

    // Client sends oneway call to h_ow AND immediately drops all refs on h_ow:
    {
        uint32_t dummy = 0x42;
        struct {
            uint32_t cmd;
            binder_transaction_data tr;
        } __attribute__((packed)) pkt{};
        pkt.cmd = BC_TRANSACTION;
        pkt.tr.target.handle = h_ow;
        pkt.tr.code = 1;
        pkt.tr.flags = TF_ONE_WAY;
        pkt.tr.data_size = sizeof(dummy);
        pkt.tr.offsets_size = 0;
        pkt.tr.data.ptr.buffer = reinterpret_cast<uintptr_t>(&dummy);
        write_cmd_only(fd_recv, &pkt, sizeof(pkt));
    }
    (void)drain_read(fd_recv);  // consume BR_TRANSACTION_COMPLETE from oneway send
    send_handle_cmd(fd_recv, BC_RELEASE, h_ow);
    send_handle_cmd(fd_recv, BC_DECREFS, h_ow);

    // Owner receives the oneway BR_TRANSACTION, and MUST NOT see BR_RELEASE/BR_DECREFS yet!
    r_owner = drain_read(fd_owner);
    assert(r_owner.saw_txn == 1);
    assert(r_owner.saw_release == 0 && r_owner.saw_decrefs == 0);
    assert(dom.procs[1].q_count == 0);  // still held while active_txns == 1!

    // Owner finishes transact() and calls BC_FREE_BUFFER -> NOW BR_RELEASE + BR_DECREFS arrive!
    send_free_buffer(fd_owner, r_owner.last_txn.data.ptr.buffer);
    r_owner = drain_read(fd_owner);
    assert(r_owner.saw_release == 1 && r_owner.saw_decrefs == 1);
    assert(r_owner.last_pc.ptr == 0x9999 && r_owner.last_pc.cookie == 0xaaaa);

    // Case 5: Dead receiver proc cleanup via binder_close() -> owner gets BR_RELEASE + BR_DECREFS!
    send_binder_to_ctxmgr(fd_owner, 0x7777, 0x8888);
    r_owner = drain_read(fd_owner);
    assert(r_owner.saw_increfs == 1 && r_owner.saw_acquire == 1);
    send_done(fd_owner, BC_INCREFS_DONE, 0x7777, 0x8888);
    send_done(fd_owner, BC_ACQUIRE_DONE, 0x7777, 0x8888);
    r_recv = drain_read(fd_recv);
    auto* fbo4 = reinterpret_cast<const flat_binder_object*>(r_recv.last_txn.data.ptr.buffer);
    send_handle_cmd(fd_recv, BC_INCREFS, fbo4->handle);
    send_handle_cmd(fd_recv, BC_ACQUIRE, fbo4->handle);
    send_free_buffer(fd_recv, r_recv.last_txn.data.ptr.buffer);

    smtrt::binder_close(fd_recv);
    r_owner = drain_read(fd_owner);
    assert(r_owner.saw_release == 1 && r_owner.saw_decrefs == 1);

    // Case 6: Dead BinderNode forwarding (WindowInfosUpdate stability regression test!).
    // Proc C (dead_owner) sends BBinder to Proc A (ctxmgr/SF), then Proc C dies.
    // Proc A forwards that handle inside a parcel to Proc B (system_server):
    //   - Proc B MUST receive BINDER_TYPE_HANDLE (non-zero handle, NOT null BINDER_TYPE_BINDER!)
    //   - Transacting on Proc B's handle returns BR_DEAD_REPLY
    //   - Requesting death notification on dead handle queues BR_DEAD_BINDER to proc->todo (tid=0)
    //   - Releasing both A's and B's handles reclaims the dead BinderNode slot (in_use == 0).
    int fd_a = static_cast<int>(smtrt::binder_open(0, 0));
    int fd_c = static_cast<int>(smtrt::binder_open(0, 0));
    assert(fd_a >= 0 && fd_c >= 0);
    assert(smtrt::binder_mmap(fd_a, nullptr, smtrt::BINDER_SLICE_SIZE, PROT_READ, MAP_SHARED, 0) > 0);
    assert(smtrt::binder_mmap(fd_c, nullptr, smtrt::BINDER_SLICE_SIZE, PROT_READ, MAP_SHARED, 0) > 0);
    assert(smtrt::binder_ioctl(fd_a, BINDER_SET_CONTEXT_MGR, 0) == 0);
    write_cmd_only(fd_a, &enter, sizeof(enter));
    write_cmd_only(fd_c, &enter, sizeof(enter));

    // C registers a BBinder (0xdead1, 0xdead2) with A, then C dies.
    send_binder_to_ctxmgr(fd_c, 0xdead1, 0xdead2);
    (void)drain_read(fd_c);
    send_done(fd_c, BC_INCREFS_DONE, 0xdead1, 0xdead2);
    send_done(fd_c, BC_ACQUIRE_DONE, 0xdead1, 0xdead2);
    ReadResult ra = drain_read(fd_a);
    assert(ra.saw_txn == 1);
    uint32_t h_dead_in_a =
        reinterpret_cast<const flat_binder_object*>(ra.last_txn.data.ptr.buffer)->handle;
    send_handle_cmd(fd_a, BC_INCREFS, h_dead_in_a);
    send_handle_cmd(fd_a, BC_ACQUIRE, h_dead_in_a);
    send_free_buffer(fd_a, ra.last_txn.data.ptr.buffer);

    // Owner (fd_owner) also passes a target binder to A so A can send a parcel to fd_owner!
    send_binder_to_ctxmgr(fd_owner, 0xcafe1, 0xcafe2);
    (void)drain_read(fd_owner);
    send_done(fd_owner, BC_INCREFS_DONE, 0xcafe1, 0xcafe2);
    send_done(fd_owner, BC_ACQUIRE_DONE, 0xcafe1, 0xcafe2);
    ra = drain_read(fd_a);
    uint32_t h_target_in_a =
        reinterpret_cast<const flat_binder_object*>(ra.last_txn.data.ptr.buffer)->handle;
    send_handle_cmd(fd_a, BC_INCREFS, h_target_in_a);
    send_handle_cmd(fd_a, BC_ACQUIRE, h_target_in_a);
    send_free_buffer(fd_a, ra.last_txn.data.ptr.buffer);

    // Now C dies! Node must stay in_use (owner_proc == -1) because A still holds h_dead_in_a!
    smtrt::binder_close(fd_c);
    int dead_node_idx = -1;
    for (uint32_t ni = 0; ni < smtrt::MAX_BINDER_NODES; ++ni) {
        if (dom.nodes[ni].in_use && dom.nodes[ni].ptr == 0xdead1) {
            dead_node_idx = static_cast<int>(ni);
            assert(dom.nodes[ni].owner_proc == -1);
            break;
        }
    }
    assert(dead_node_idx >= 0);

    // A forwards h_dead_in_a inside a parcel to fd_owner (simulating WindowInfosUpdate!).
    {
        flat_binder_object fbo_fwd{};
        fbo_fwd.hdr.type = BINDER_TYPE_HANDLE;
        fbo_fwd.flags = 0;
        fbo_fwd.handle = h_dead_in_a;
        fbo_fwd.cookie = 0;
        binder_size_t off = 0;
        struct {
            uint32_t cmd;
            binder_transaction_data tr;
        } __attribute__((packed)) pkt{};
        pkt.cmd = BC_TRANSACTION;
        pkt.tr.target.handle = h_target_in_a;
        pkt.tr.code = 1;
        pkt.tr.flags = TF_ONE_WAY;
        pkt.tr.data_size = sizeof(fbo_fwd);
        pkt.tr.offsets_size = sizeof(off);
        pkt.tr.data.ptr.buffer = reinterpret_cast<uintptr_t>(&fbo_fwd);
        pkt.tr.data.ptr.offsets = reinterpret_cast<uintptr_t>(&off);
        write_cmd_only(fd_a, &pkt, sizeof(pkt));
    }
    (void)drain_read(fd_a);

    // fd_owner MUST receive BINDER_TYPE_HANDLE with a non-zero handle (NOT null BINDER_TYPE_BINDER)!
    r_owner = drain_read(fd_owner);
    assert(r_owner.saw_txn == 1);
    auto* fbo_got = reinterpret_cast<const flat_binder_object*>(r_owner.last_txn.data.ptr.buffer);
    assert(fbo_got->hdr.type == BINDER_TYPE_HANDLE);
    uint32_t h_dead_in_owner = fbo_got->handle;
    assert(h_dead_in_owner > 0);
    send_handle_cmd(fd_owner, BC_INCREFS, h_dead_in_owner);
    send_handle_cmd(fd_owner, BC_ACQUIRE, h_dead_in_owner);
    send_free_buffer(fd_owner, r_owner.last_txn.data.ptr.buffer);

    // Requesting death notification on dead handle queues BR_DEAD_BINDER to proc->todo (tid=0).
    {
        struct {
            uint32_t cmd;
            binder_handle_cookie hc;
        } __attribute__((packed)) dpkt{BC_REQUEST_DEATH_NOTIFICATION, {h_dead_in_owner, 0xbeef42}};
        write_cmd_only(fd_owner, &dpkt, sizeof(dpkt));
    }
    r_owner = drain_read(fd_owner);
    assert(r_owner.saw_dead_binder == 1 && r_owner.last_death_cookie == 0xbeef42);

    // Releasing both A's and owner's handles reclaims dead_node_idx!
    send_handle_cmd(fd_a, BC_RELEASE, h_dead_in_a);
    send_handle_cmd(fd_a, BC_DECREFS, h_dead_in_a);
    assert(dom.nodes[dead_node_idx].in_use == 1);  // owner still holds it
    send_handle_cmd(fd_owner, BC_RELEASE, h_dead_in_owner);
    send_handle_cmd(fd_owner, BC_DECREFS, h_dead_in_owner);
    assert(dom.nodes[dead_node_idx].in_use == 0);  // fully reclaimed!

    smtrt::binder_close(fd_a);
    smtrt::binder_close(fd_owner);
    rmdir(tmpdir);
    printf("PASS test_binder_refcount: barrier + unread_free + race + oneway_inflight + dead_proc_cleanup + dead_node_forward\n");
    return 0;
}
