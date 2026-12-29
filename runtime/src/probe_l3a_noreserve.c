/* L3a probe: static binary (NO linker64, NO .so) isolating Scudo's multi-GB MAP_NORESERVE
 * anonymous reservations alone, with kernel-synced breadcrumbs BEFORE every mmap call.
 */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <unistd.h>

#define PR_SMT_TRACE 0x534D5401L

static void sync_crumb(const char* msg) {
    (void)prctl(PR_SMT_TRACE, (unsigned long)msg, 0, 0, 0);
}

int main(void) {
    const size_t sz_primary = 0x23663d000ULL;    /* ~8.85 GiB (exact Scudo primary span) */
    const size_t sz_secondary = 0x8964c000ULL;   /* ~2.15 GiB (exact Scudo secondary span) */

    sync_crumb("l3a: entered main; about to mmap 8.85GB PROT_NONE MAP_NORESERVE");
    void* p1 = mmap(NULL, sz_primary, PROT_NONE,
                    MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (p1 == MAP_FAILED) {
        int e = errno;
        sync_crumb("l3a: 8.85GB MAP_NORESERVE FAILED");
        printf("L3A_FAIL_PRIMARY errno=%d\n", e);
        fflush(stdout);
        return 10;
    }

    sync_crumb("l3a: 8.85GB OK; about to mmap 2.15GB PROT_NONE MAP_NORESERVE");
    void* p2 = mmap(NULL, sz_secondary, PROT_NONE,
                    MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (p2 == MAP_FAILED) {
        int e = errno;
        munmap(p1, sz_primary);
        sync_crumb("l3a: 2.15GB MAP_NORESERVE FAILED");
        printf("L3A_FAIL_SECONDARY errno=%d\n", e);
        fflush(stdout);
        return 11;
    }

    sync_crumb("l3a: 2.15GB OK; about to munmap both reservations");
    munmap(p2, sz_secondary);
    munmap(p1, sz_primary);

    sync_crumb("l3a: L3A_NORESERVE_OK");
    printf("L3A_NORESERVE_OK pid=%d uid=%u p1=%p p2=%p\n",
           getpid(), (unsigned)getuid(), p1, p2);
    fflush(stdout);
    return 0;
}
