#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "arena.h"
#include "common.h"

// Verify that virtual chown entries stored in SharedArena persist to
// <rootfs>/data/system/smt_vchown.bin and reload cleanly across arena_create()
// restarts (preventing installd/PackageManager reconcileAppsData from wiping
// /data/data/<pkg> on Boot 2).

namespace smtrt {
extern void test_helper_record_vchown(const char* gp, uint32_t uid, uint32_t gid);
}

int main() {
    char tmpl[] = "/tmp/smt_vchown_test_XXXXXX";
    char* root = mkdtemp(tmpl);
    assert(root != nullptr);

    // Session 1: create arena, verify file initialized, write two entries via pwrite64 matching sys.cc.
    assert(smtrt::arena_create(root, "", "/bin/true", 768, 1696, 272));
    auto* a1 = smtrt::rt().arena;
    assert(a1 != nullptr);

    char vpath[512];
    snprintf(vpath, sizeof(vpath), "%s/data/system/smt_vchown.bin", root);
    struct stat st{};
    assert(stat(vpath, &st) == 0);
    assert(st.st_size == static_cast<off_t>(16u + sizeof(a1->chown_entries)));

    // Simulate two persisted entries (com.smartisanos.launcher=10068, com.smartisanos.notes=10072).
    smtrt::SharedArena::ChownEntry e1{0x1122334455667788ULL, 10068u, 10068u};
    smtrt::SharedArena::ChownEntry e2{0x8877665544332211ULL, 10072u, 10072u};
    uint32_t s1 = static_cast<uint32_t>(e1.hash & (smtrt::SharedArena::MAX_CHOWN_ENTRIES - 1));
    uint32_t s2 = static_cast<uint32_t>(e2.hash & (smtrt::SharedArena::MAX_CHOWN_ENTRIES - 1));
    int fd = open(vpath, O_WRONLY);
    assert(fd >= 0);
    assert(pwrite(fd, &e1, sizeof(e1), static_cast<off_t>(16u + s1 * sizeof(e1))) == sizeof(e1));
    assert(pwrite(fd, &e2, sizeof(e2), static_cast<off_t>(16u + s2 * sizeof(e2))) == sizeof(e2));
    close(fd);

    // Close session 1 arena FDs and create brand-new session 2 arena against the same rootfs.
    close(smtrt::rt().arena_fd);
    close(smtrt::rt().bpool_fd);
    smtrt::rt().arena = nullptr;
    smtrt::rt().arena_fd = -1;
    smtrt::rt().bpool_fd = -1;

    assert(smtrt::arena_create(root, "", "/bin/true", 768, 1696, 272));
    auto* a2 = smtrt::rt().arena;
    assert(a2 != nullptr);
    assert(a2->chown_entries[s1].hash == e1.hash);
    assert(a2->chown_entries[s1].uid == 10068u && a2->chown_entries[s1].gid == 10068u);
    assert(a2->chown_entries[s2].hash == e2.hash);
    assert(a2->chown_entries[s2].uid == 10072u && a2->chown_entries[s2].gid == 10072u);

    unlink(vpath);
    char d1[512], d2[512];
    snprintf(d1, sizeof(d1), "%s/data/system", root);
    snprintf(d2, sizeof(d2), "%s/data", root);
    rmdir(d1);
    rmdir(d2);
    rmdir(root);

    printf("PASS test_persist_vchown: entries reloaded across Stop->Start (slots=%u,%u)\n", s1, s2);
    return 0;
}
