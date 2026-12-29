#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include "arena.h"
#include "common.h"

// Unit test for v12 guest-ranked (oom_adj) process eviction & back-off:
//   1. Core daemons + unclassified + fg(0) + visible(100) + perceptible/fg-svc(200) +
//      service(500) + Home(600) + previous/last-app-left(700) are NEVER evicted.
//   2. ONLY cached (oom_adj >= 900) processes are evicted, oldest cached first.
//   3. Per-comm restart back-off prevents thrashing a service/app that restarts right away.
//   4. Nothing evictable -> evict NOTHING (all protected apps survive).

static int32_t g_last_evicted_pid = 0;
static int g_evict_cb_count = 0;

static void on_evict_cb(int32_t pid) {
    g_last_evicted_pid = pid;
    ++g_evict_cb_count;
}

static pid_t spawn_sleeper() {
    pid_t p = fork();
    assert(p >= 0);
    if (p == 0) {
        pause();
        _exit(0);
    }
    return p;
}

static void clear_last_fg(smtrt::SharedArena* a, pid_t pid) {
    for (uint32_t i = 0; i < smtrt::MAX_PROCS; ++i) {
        if (a->procs[i].host_pid.load() == pid) {
            a->procs[i].last_fg_ms = 0;
        }
    }
}

int main() {
    // 1. Core classification checks
    assert(smtrt::proc_name_is_core("smt-init"));
    assert(smtrt::proc_name_is_core("/system/bin/servicemanager"));
    assert(smtrt::proc_name_is_core("smt-hald"));
    assert(smtrt::proc_name_is_core("surfaceflinger"));
    assert(smtrt::proc_name_is_core("system_server"));
    assert(smtrt::proc_name_is_core("ndroid.systemui"));
    assert(smtrt::proc_name_is_core("isanos.launcher"));
    assert(smtrt::proc_name_is_core("putmethod.latin"));
    assert(smtrt::proc_name_is_core("rkstack.process"));
    assert(smtrt::proc_name_is_core("roid.recentspsp"));
    assert(!smtrt::proc_name_is_core("ndroid.contacts"));
    assert(!smtrt::proc_name_is_core("san.calculator"));
    assert(!smtrt::proc_name_is_core("smartisan.clock"));

    char tmpl[] = "/tmp/smt_proc_guard_XXXXXX";
    char* root = mkdtemp(tmpl);
    assert(root != nullptr);

    assert(smtrt::arena_create(root, "", "/bin/true", 768, 1696, 272));
    auto* a = smtrt::rt().arena;
    assert(a != nullptr);
    a->boot_proc_cap = 5;
    a->max_guest_procs = 5;

    assert(smtrt::proc_register_current(0, 0, "smt-init", true) != nullptr);

    // Spawn protected processes across every non-cached Android oom_adj bucket:
    pid_t p_fg   = spawn_sleeper();  // oom_adj = 0   (fg TOP, e.g. Contacts editor)
    pid_t p_vis  = spawn_sleeper();  // oom_adj = 100 (visible)
    pid_t p_fgs  = spawn_sleeper();  // oom_adj = 200 (perceptible / fg service)
    pid_t p_svc  = spawn_sleeper();  // oom_adj = 500 (service)
    pid_t p_prev = spawn_sleeper();  // oom_adj = 700 (previous / last app left)
    pid_t p_new  = spawn_sleeper();  // unclassified (oom_adj_set == 0)

    assert(smtrt::proc_register_child(p_fg,   10044, 10044, "ndroid.contacts", false) != nullptr);
    assert(smtrt::proc_register_child(p_vis,  10050, 10050, "nos.quicksearch", false) != nullptr);
    assert(smtrt::proc_register_child(p_fgs,  10051, 10051, "smartisan.music", false) != nullptr);
    assert(smtrt::proc_register_child(p_svc,  10052, 10052, "tisanos.sidebar", false) != nullptr);
    assert(smtrt::proc_register_child(p_prev, 10053, 10053, "san.calculator",  false) != nullptr);
    assert(smtrt::proc_register_child(p_new,  10054, 10054, "smartisan.clock", false) != nullptr);

    smtrt::proc_update_oom_adj(p_fg,   0);
    smtrt::proc_update_oom_adj(p_vis,  100);
    smtrt::proc_update_oom_adj(p_fgs,  200);
    smtrt::proc_update_oom_adj(p_svc,  500);
    smtrt::proc_update_oom_adj(p_prev, 700);
    clear_last_fg(a, p_fg);
    clear_last_fg(a, p_vis);
    clear_last_fg(a, p_fgs);
    clear_last_fg(a, p_svc);
    clear_last_fg(a, p_prev);
    clear_last_fg(a, p_new);

    // 2. Neither mem-trim NOR fork-cap may evict ANY of these protected processes!
    assert(!smtrt::proc_evict_oldest_non_core(getpid(), 0, on_evict_cb));
    assert(g_evict_cb_count == 0);
    uint32_t live_after = 0;
    // live == 7 > cap(5), nothing cached -> evicts NOTHING (all protected survive!)
    assert(smtrt::proc_enforce_cap_before_fork(getpid(), on_evict_cb, &live_after));
    assert(g_evict_cb_count == 0);
    assert(kill(p_fg, 0) == 0 && kill(p_vis, 0) == 0 && kill(p_fgs, 0) == 0 &&
           kill(p_svc, 0) == 0 && kill(p_prev, 0) == 0 && kill(p_new, 0) == 0);

    // 3. Add two cached (oom_adj >= 900) processes: oldest cached MUST be evicted first!
    pid_t p_c1 = spawn_sleeper();
    pid_t p_c2 = spawn_sleeper();
    assert(smtrt::proc_register_child(p_c1, 10060, 10060, "cached.oldest", false) != nullptr);
    assert(smtrt::proc_register_child(p_c2, 10061, 10061, "cached.newer",  false) != nullptr);
    smtrt::proc_update_oom_adj(p_c1, 900);
    usleep(5000);
    smtrt::proc_update_oom_adj(p_c2, 905);
    clear_last_fg(a, p_c1);
    clear_last_fg(a, p_c2);

    assert(smtrt::proc_evict_oldest_non_core(getpid(), 0, on_evict_cb));
    assert(g_last_evicted_pid == p_c1);
    int st = 0;
    assert(waitpid(p_c1, &st, 0) == p_c1);
    assert(WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL);
    assert(kill(p_c2, 0) == 0 && kill(p_fg, 0) == 0);

    // 4. Restart back-off: if "cached.oldest" respawns immediately and becomes cached again,
    //    it is in back-off and MUST be skipped in favor of "cached.newer"!
    pid_t p_c1_respawn = spawn_sleeper();
    assert(smtrt::proc_register_child(p_c1_respawn, 10060, 10060, "cached.oldest", false) != nullptr);
    smtrt::proc_update_oom_adj(p_c1_respawn, 910);
    clear_last_fg(a, p_c1_respawn);

    assert(smtrt::proc_evict_oldest_non_core(getpid(), 0, on_evict_cb));
    assert(g_last_evicted_pid == p_c2);
    assert(waitpid(p_c2, &st, 0) == p_c2);
    assert(kill(p_c1_respawn, 0) == 0);  // spared by restart back-off!

    // Clean up remaining test sleepers
    pid_t rem[] = {p_fg, p_vis, p_fgs, p_svc, p_prev, p_new, p_c1_respawn};
    for (pid_t r : rem) { kill(r, SIGKILL); waitpid(r, &st, 0); }

    printf("PASS test_proc_guard: oom_adj_protected=1 cached_oldest_first=1 restart_backoff=1 evictions=%u\n",
           a->guard_evictions.load());
    return 0;
}
