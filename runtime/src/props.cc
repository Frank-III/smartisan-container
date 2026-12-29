#include "props.h"
#include "arena.h"
#include "common.h"
#include "vfs.h"

#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <linux/futex.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <signal.h>
#include <unistd.h>

// Minimal Android Bionic property_area v2 writer (matches bionic/libc/system_properties).
// Creates <rootfs>/dev/__properties__/u:object_r:default_prop:s0 and properties_serial
// plus property_info so Bionic's __system_property_get() reads properties directly from mmap
// without any syscall or kernel driver!

namespace smtrt {

namespace {

constexpr uint32_t PROP_AREA_MAGIC = 0x504f5250;     // "PROP"
constexpr uint32_t PROP_AREA_VERSION = 0xfc6ed0ab;   // Bionic v2
constexpr size_t PROP_AREA_SIZE = 128 * 1024;        // 128 KiB per context file
constexpr size_t PROP_VALUE_MAX = 92;

struct PropAreaHeader {
    uint32_t bytes_used;
    std::atomic<uint32_t> serial;
    uint32_t magic;
    uint32_t version;
    uint32_t reserved[28];
    char data[1];
};

struct PropBt {
    uint32_t namelen;
    std::atomic<uint32_t> prop;
    std::atomic<uint32_t> left;
    std::atomic<uint32_t> right;
    std::atomic<uint32_t> children;
    char name[0];
};

struct PropInfo {
    std::atomic<uint32_t> serial;
    union {
        char value[PROP_VALUE_MAX];
        struct {
            char error_message[56];
            uint32_t offset;
        } long_property;
    };
    char name[0];
};

static inline uint32_t align4(uint32_t v) { return (v + 3u) & ~3u; }

struct PropAreaWriter {
    PropAreaHeader* hdr = nullptr;
    uint32_t data_size = 0;

    bool init(void* mem, size_t total_size) {
        s_memset(mem, 0, total_size);
        hdr = static_cast<PropAreaHeader*>(mem);
        hdr->magic = PROP_AREA_MAGIC;
        hdr->version = PROP_AREA_VERSION;
        data_size = static_cast<uint32_t>(total_size - offsetof(PropAreaHeader, data));
        // Reserve root PropBt + PROP_VALUE_MAX dirty backup area (matches Bionic prop_area.h).
        hdr->bytes_used = static_cast<uint32_t>(sizeof(PropBt)) + align4(PROP_VALUE_MAX);
        return true;
    }

    uint32_t alloc_obj(uint32_t size) {
        size = align4(size);
        if (hdr->bytes_used + size > data_size) return 0;
        uint32_t off = hdr->bytes_used;
        hdr->bytes_used += size;
        return off;
    }

    PropBt* bt_at(uint32_t off) {
        return reinterpret_cast<PropBt*>(hdr->data + off);
    }

    PropInfo* info_at(uint32_t off) {
        return reinterpret_cast<PropInfo*>(hdr->data + off);
    }

    uint32_t new_bt(const char* name, uint32_t namelen) {
        uint32_t off = alloc_obj(static_cast<uint32_t>(sizeof(PropBt)) + namelen + 1);
        if (!off) return 0;
        PropBt* bt = bt_at(off);
        bt->namelen = namelen;
        s_memcpy(bt->name, name, namelen);
        bt->name[namelen] = '\0';
        return off;
    }

    static int cmp_prop_name(const char* a, uint32_t alen, const char* b, uint32_t blen) {
        if (alen < blen) return -1;
        if (alen > blen) return 1;
        return s_strncmp(a, b, alen);
    }

    PropBt* find_or_insert_child(PropBt* root, const char* name, uint32_t namelen) {
        std::atomic<uint32_t>* cur_ptr = &root->children;
        uint32_t cur = cur_ptr->load(std::memory_order_relaxed);
        if (cur == 0) {
            uint32_t n = new_bt(name, namelen);
            if (!n) return nullptr;
            cur_ptr->store(n, std::memory_order_release);
            return bt_at(n);
        }
        while (true) {
            PropBt* node = bt_at(cur);
            int cmp = cmp_prop_name(name, namelen, node->name, node->namelen);
            if (cmp == 0) return node;
            std::atomic<uint32_t>* next_ptr = (cmp < 0) ? &node->left : &node->right;
            uint32_t next = next_ptr->load(std::memory_order_relaxed);
            if (next == 0) {
                uint32_t n = new_bt(name, namelen);
                if (!n) return nullptr;
                next_ptr->store(n, std::memory_order_release);
                return bt_at(n);
            }
            cur = next;
        }
    }

    bool set(const char* name, const char* value) {
        if (!hdr || !name || !value) return false;
        size_t vlen = s_strlen(value);
        if (vlen >= PROP_VALUE_MAX) vlen = PROP_VALUE_MAX - 1;
        size_t nlen = s_strlen(name);

        PropBt* cur = bt_at(0);
        const char* p = name;
        while (*p) {
            const char* dot = p;
            while (*dot && *dot != '.') ++dot;
            uint32_t seg_len = static_cast<uint32_t>(dot - p);
            cur = find_or_insert_child(cur, p, seg_len);
            if (!cur) return false;
            p = (*dot == '.') ? (dot + 1) : dot;
        }

        uint32_t pi_off = cur->prop.load(std::memory_order_relaxed);
        if (pi_off == 0) {
            pi_off = alloc_obj(static_cast<uint32_t>(sizeof(PropInfo) + nlen + 1));
            if (!pi_off) return false;
            PropInfo* pi = info_at(pi_off);
            s_memcpy(pi->name, name, nlen + 1);
            s_memcpy(pi->value, value, vlen);
            pi->value[vlen] = '\0';
            pi->serial.store(static_cast<uint32_t>(vlen << 24), std::memory_order_release);
            cur->prop.store(pi_off, std::memory_order_release);
            syscall(SYS_futex, &pi->serial, FUTEX_WAKE, INT_MAX, nullptr, nullptr, 0);
        } else {
            PropInfo* pi = info_at(pi_off);
            uint32_t s = pi->serial.load(std::memory_order_relaxed);
            // Bionic treats bit 0 of serial as the dirty bit (kDirtyBit = 1):
            // serial MUST always be even when clean, otherwise __system_property_read_callback
            // reads from dirty_backup_area (zeros) instead of pi->value!
            uint32_t next_s = ((s + 2u) & 0x00fffffeu);
            s_memcpy(pi->value, value, vlen);
            pi->value[vlen] = '\0';
            pi->serial.store(next_s | static_cast<uint32_t>(vlen << 24),
                             std::memory_order_release);
            syscall(SYS_futex, &pi->serial, FUTEX_WAKE, INT_MAX, nullptr, nullptr, 0);
        }
        hdr->serial.fetch_add(1, std::memory_order_release);
        return true;
    }
};

static PropAreaWriter g_default_props;
static PropAreaHeader* g_serial_area = nullptr;
static pthread_mutex_t g_props_mutex = PTHREAD_MUTEX_INITIALIZER;
static char g_persist_props_path[1024] = {};

struct PersistPropKV {
    char name[128];
    char value[PROP_VALUE_MAX];
};
static constexpr size_t MAX_PERSIST_PROPS = 256;
static PersistPropKV g_persist_props[MAX_PERSIST_PROPS];
static size_t g_persist_props_count = 0;

static void record_persist_prop_locked(const char* name, const char* value, bool flush_disk) {
    if (!name || strncmp(name, "persist.", 8) != 0) return;
    size_t idx = g_persist_props_count;
    for (size_t i = 0; i < g_persist_props_count; ++i) {
        if (strcmp(g_persist_props[i].name, name) == 0) {
            idx = i;
            break;
        }
    }
    if (idx == g_persist_props_count) {
        if (g_persist_props_count >= MAX_PERSIST_PROPS) return;
        ++g_persist_props_count;
    }
    s_strlcpy(g_persist_props[idx].name, name, sizeof(g_persist_props[idx].name));
    s_strlcpy(g_persist_props[idx].value, value ? value : "", sizeof(g_persist_props[idx].value));
    if (!flush_disk || !g_persist_props_path[0]) return;
    char tmp_path[1040];
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", g_persist_props_path);
    int fd = open(tmp_path, O_CREAT | O_TRUNC | O_WRONLY | O_CLOEXEC, 0600);
    if (fd < 0) return;
    for (size_t i = 0; i < g_persist_props_count; ++i) {
        char line[320];
        int n = snprintf(line, sizeof(line), "%s=%s\n",
                         g_persist_props[i].name, g_persist_props[i].value);
        if (n > 0) (void)write(fd, line, static_cast<size_t>(n));
    }
    fsync(fd);
    close(fd);
    rename(tmp_path, g_persist_props_path);
}

static bool set_prop_and_wake(const char* name, const char* value) {
    pthread_mutex_lock(&g_props_mutex);
    bool ok = g_default_props.set(name, value);
    if (ok && g_default_props.hdr) {
        if (name && strncmp(name, "persist.", 8) == 0) {
            record_persist_prop_locked(name, value, true);
        }
        // Also advance properties_serial and wake all Bionic __system_property_wait futex waiters!
        if (g_serial_area) {
            g_serial_area->serial.fetch_add(1, std::memory_order_release);
            syscall(SYS_futex, &g_serial_area->serial, FUTEX_WAKE, INT_MAX, nullptr, nullptr, 0);
        }
        syscall(SYS_futex, &g_default_props.hdr->serial, FUTEX_WAKE, INT_MAX, nullptr, nullptr, 0);
    }
    pthread_mutex_unlock(&g_props_mutex);
    return ok;
}

static void load_prop_file(const char* path, bool record_persist = false) {
    FILE* f = fopen(path, "r");
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        char* p = line;
        while (*p == ' ' || *p == '\t') ++p;
        if (*p == '#' || *p == '\n' || *p == '\r' || *p == '\0') continue;
        char* eq = strchr(p, '=');
        if (!eq) continue;
        *eq = '\0';
        char* val = eq + 1;
        size_t vlen = strlen(val);
        while (vlen > 0 && (val[vlen - 1] == '\n' || val[vlen - 1] == '\r')) {
            val[--vlen] = '\0';
        }
        g_default_props.set(p, val);
        if (record_persist && strncmp(p, "persist.", 8) == 0) {
            record_persist_prop_locked(p, val, false);
        }
    }
    fclose(f);
}

// Create a minimal property_info trie file (version 1) that maps every property prefix ""
// to context "u:object_r:default_prop:s0" so Bionic's ContextsSerialized finds our single
// property area file for EVERY property name!
static bool write_property_info(const char* path) {
    // PropertyInfoAreaHeader layout from system/core/property_service/libpropertyinfoserializer:
    //   uint32_t current_version = 1
    //   uint32_t minimum_supported_version = 1
    //   uint32_t size
    //   uint32_t contexts_offset
    //   uint32_t types_offset
    //   uint32_t root_offset
    // Followed by:
    //   contexts table: uint32_t count = 1, uint32_t offset[0] -> "u:object_r:default_prop:s0\0"
    //   types table: uint32_t count = 1, uint32_t offset[0] -> "string\0"
    //   root TrieNodeInternal:
    //     uint32_t property_entry_offset -> PropertyEntry { name_offset, namelen=0, context_index=0, type_index=0 }
    //     uint32_t num_child_nodes = 0, uint32_t child_nodes_offset = 0
    //     uint32_t num_prefixes = 0, uint32_t prefix_entries_offset = 0
    //     uint32_t num_exact_matches = 0, uint32_t exact_match_entries_offset = 0
    uint8_t buf[512];
    s_memset(buf, 0, sizeof(buf));
    uint32_t* w = reinterpret_cast<uint32_t*>(buf);

    uint32_t off = 6 * 4;  // header = 24 bytes
    uint32_t ctx_table_off = off;
    uint32_t ctx_str_off = ctx_table_off + 8;
    const char* ctx_str = "u:object_r:default_prop:s0";
    size_t ctx_len = s_strlen(ctx_str) + 1;

    w[ctx_table_off / 4] = 1;
    w[ctx_table_off / 4 + 1] = ctx_str_off;
    s_memcpy(buf + ctx_str_off, ctx_str, ctx_len);

    uint32_t types_table_off = align4(ctx_str_off + static_cast<uint32_t>(ctx_len));
    uint32_t type_str_off = types_table_off + 8;
    const char* type_str = "string";
    size_t type_len = s_strlen(type_str) + 1;
    w[types_table_off / 4] = 1;
    w[types_table_off / 4 + 1] = type_str_off;
    s_memcpy(buf + type_str_off, type_str, type_len);

    uint32_t empty_str_off = align4(type_str_off + static_cast<uint32_t>(type_len));
    buf[empty_str_off] = '\0';

    uint32_t entry_off = align4(empty_str_off + 1);
    // PropertyEntry: { name_offset, namelen, context_index, type_index }
    w[entry_off / 4 + 0] = empty_str_off;
    w[entry_off / 4 + 1] = 0;
    w[entry_off / 4 + 2] = 0;  // context_index = 0 -> default_prop
    w[entry_off / 4 + 3] = 0;  // type_index = 0 -> string

    uint32_t root_off = entry_off + 16;
    // TrieNodeInternal: 7 uint32_t fields (28 bytes)
    w[root_off / 4 + 0] = entry_off;  // property_entry
    w[root_off / 4 + 1] = 0;          // num_child_nodes
    w[root_off / 4 + 2] = 0;          // child_nodes
    w[root_off / 4 + 3] = 0;          // num_prefixes
    w[root_off / 4 + 4] = 0;          // prefix_entries
    w[root_off / 4 + 5] = 0;          // num_exact_matches
    w[root_off / 4 + 6] = 0;          // exact_match_entries

    uint32_t total_size = root_off + 28;
    w[0] = 1;  // current_version
    w[1] = 1;  // minimum_supported_version
    w[2] = total_size;
    w[3] = ctx_table_off;
    w[4] = types_table_off;
    w[5] = root_off;

    int fd = open(path, O_CREAT | O_TRUNC | O_RDWR, 0644);
    if (fd < 0) return false;
    (void)fchmod(fd, 0644);
    ssize_t wr = write(fd, buf, total_size);
    close(fd);
    return wr == static_cast<ssize_t>(total_size);
}

}  // namespace

bool props_init_rootfs(const char* rootfs, const char* lower_rootfs,
                       uint32_t width, uint32_t height, uint32_t dpi) {
    char dir[1024];
    snprintf(dir, sizeof(dir), "%s/dev", rootfs);
    mkdir(dir, 0755);
    snprintf(dir, sizeof(dir), "%s/dev/__properties__", rootfs);
    mkdir(dir, 0755);
    chmod(dir, 0755);

    char pinfo[1024];
    snprintf(pinfo, sizeof(pinfo), "%s/dev/__properties__/property_info", rootfs);
    if (!write_property_info(pinfo)) {
        log_fmt("[smtrt] failed to write %s\n", pinfo);
        return false;
    }

    // Create properties_serial file and keep it mapped so global serial updates wake waiters!
    char pserial[1024];
    snprintf(pserial, sizeof(pserial), "%s/dev/__properties__/properties_serial", rootfs);
    int sfd = open(pserial, O_CREAT | O_TRUNC | O_RDWR | O_CLOEXEC, 0644);
    if (sfd < 0) return false;
    (void)fchmod(sfd, 0644);
    if (ftruncate(sfd, PROP_AREA_SIZE) != 0) { close(sfd); return false; }
    void* smem = mmap(nullptr, PROP_AREA_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, sfd, 0);
    close(sfd);
    if (smem != MAP_FAILED) {
        PropAreaWriter sw;
        sw.init(smem, PROP_AREA_SIZE);
        g_serial_area = static_cast<PropAreaHeader*>(smem);
    }

    // Create default_prop area file.
    char pdef[1024];
    snprintf(pdef, sizeof(pdef), "%s/dev/__properties__/u:object_r:default_prop:s0", rootfs);
    int dfd = open(pdef, O_CREAT | O_TRUNC | O_RDWR, 0644);
    if (dfd < 0) return false;
    (void)fchmod(dfd, 0644);
    if (ftruncate(dfd, PROP_AREA_SIZE) != 0) { close(dfd); return false; }
    void* dmem = mmap(nullptr, PROP_AREA_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, dfd, 0);
    close(dfd);
    if (dmem == MAP_FAILED) return false;

    g_default_props.init(dmem, PROP_AREA_SIZE);

    // Load standard Android build.prop files from rootfs.
    const char* prop_files[] = {
        "system/etc/prop.default",
        "system/build.prop",
        "system_ext/etc/build.prop",
        "product/etc/build.prop",
        "vendor/default.prop",
        "vendor/build.prop",
        "default.prop",
    };
    char fpath[1024];
    const char* bases[2] = {lower_rootfs, rootfs};
    for (const char* base : bases) {
        if (!base || base[0] == '\0') continue;
        for (const char* rel : prop_files) {
            snprintf(fpath, sizeof(fpath), "%s/%s", base, rel);
            load_prop_file(fpath);
        }
    }

    // Load persisted guest persist.* properties from prior runs BEFORE applying hard container invariants.
    {
        char pdir[1024];
        snprintf(pdir, sizeof(pdir), "%s/data", rootfs);
        mkdir(pdir, 0775);
        snprintf(pdir, sizeof(pdir), "%s/data/property", rootfs);
        mkdir(pdir, 0775);
        snprintf(g_persist_props_path, sizeof(g_persist_props_path),
                 "%s/data/property/smt_persist_props.txt", rootfs);
        g_persist_props_count = 0;
        load_prop_file(g_persist_props_path, true);
    }

    // Override container-specific properties for smooth phone (non-foldable) Smartisan demo.
    char tmp[64];
    snprintf(tmp, sizeof(tmp), "%u", dpi);
    g_default_props.set("ro.sf.lcd_density", tmp);
    snprintf(tmp, sizeof(tmp), "%ux%u", width, height);
    g_default_props.set("persist.smartisan.container.display", tmp);
    g_default_props.set("ro.property_service.version", "2");
    g_default_props.set("ro.build.version.sdk", "37");
    g_default_props.set("ro.build.version.release", "17");
    // Keep ro.build.tags honest from build.prop (test-keys); Lineage Trust notices are
    // switched off cleanly via LineageSettings (trust_interface_hinted / trust_warnings).
    g_default_props.set("persist.sys.smartisan.systemui", "hosted");
    g_default_props.set("ro.build.version.security_patch", "2026-11-01");
    g_default_props.set("ro.vendor.build.security_patch", "2026-11-01");
    g_default_props.set("ro.boot.verifiedbootstate", "orange");
    g_default_props.set("ro.boot.vbmeta.device_state", "unlocked");
    g_default_props.set("ro.boot.vbmeta.digest",
                        "0000000000000000000000000000000000000000000000000000000000000000");
    g_default_props.set("apexd.status", "ready");
    g_default_props.set("ro.vendor.api_level", "202604");
    g_default_props.set("ro.board.api_level", "202604");
    g_default_props.set("ro.product.first_api_level", "36");
#if defined(__aarch64__)
    g_default_props.set("ro.product.cpu.abi", "arm64-v8a");
    g_default_props.set("ro.product.cpu.abilist", "arm64-v8a");
    g_default_props.set("ro.product.cpu.abilist64", "arm64-v8a");
    g_default_props.set("ro.product.cpu.abilist32", "");
#else
    g_default_props.set("ro.product.cpu.abi", "x86_64");
    g_default_props.set("ro.product.cpu.abilist", "x86_64");
    g_default_props.set("ro.product.cpu.abilist64", "x86_64");
    g_default_props.set("ro.product.cpu.abilist32", "");
#endif
    g_default_props.set("ro.zygote", "zygote64");
    g_default_props.set("ro.smartisan.os", "true");
    g_default_props.set("ro.smartisan.container", "1");
    g_default_props.set("ro.setupwizard.mode", "DISABLED");
    g_default_props.set("ro.boot.selinux", "permissive");
    g_default_props.set("ro.hardware.gralloc", "default");
    g_default_props.set("ro.hardware.egl", "angle");
    g_default_props.set("ro.hardware.vulkan", "pastel");
    g_default_props.set("ro.opengles.version", "196610");
    g_default_props.set("debug.sf.nobootanimation", "1");
    if (const char* tz = getenv("SMT_TZ")) {
        if (tz[0] != '\0') g_default_props.set("persist.sys.timezone", tz);
    }
    g_default_props.set("ro.crypto.state", "unsupported");
    g_default_props.set("sys.use_memfd", "true");
    g_default_props.set("persist.zygote.app_data_isolation", "false");
    g_default_props.set("persist.sys.vold_app_data_isolation_enabled", "false");
    g_default_props.set("persist.sys.fuse", "false");
    g_default_props.set("sys.boot_completed", "0");
    g_default_props.set("dev.bootcomplete", "0");
    g_default_props.set("init.svc.servicemanager", "running");
    g_default_props.set("hwservicemanager.ready", "false");
    g_default_props.set("hwservicemanager.disabled", "true");
    g_default_props.set("ro.hwservicemanager.disabled", "true");
    // Keep guest process count strictly below host Android's 32-process Phantom Process Killer limit,
    // keep ro.adb.secure honest (1) while keeping USB/ADB disabled in the container.
    g_default_props.set("ro.adb.secure", "1");
    g_default_props.set("persist.sys.usb.config", "none");
    g_default_props.set("sys.usb.config", "none");
    g_default_props.set("persist.sys.usb.config.extra", "none");
    g_default_props.set("persist.device_config.runtime_native.usap_pool_enabled", "false");
    // Serialize broadcast dispatch (1 process queue at a time), defer non-persistent BOOT_COMPLETED
    // receivers until apps are opened, and trim cached background processes immediately!
    g_default_props.set("persist.sys.activity_manager_native_boot.bcast_max_running_process_queues", "1");
    g_default_props.set("persist.sys.activity_manager_native_boot.bcast_extra_running_urgent_process_queues", "0");
    g_default_props.set("persist.sys.activity_manager_native_boot.bcast_max_running_active_broadcasts", "4");
    g_default_props.set("persist.device_config.activity_manager.max_cached_processes", "0");
    g_default_props.set("persist.device_config.activity_manager.defer_boot_completed_broadcast", "1");
    g_default_props.set("persist.device_config.activity_manager.no_kill_cached_processes_until_boot_completed", "false");
    g_default_props.set("persist.device_config.activity_manager.no_kill_cached_processes_post_boot_completed_duration_millis", "0");
    g_default_props.set("config.disable_bluetooth", "true");
    g_default_props.set("config.disable_cameraservice", "true");
    g_default_props.set("config.disable_networktime", "true");
    g_default_props.set("config.disable_systemtextclassifier", "true");
    g_default_props.set("ro.radio.noril", "yes");
    // Skip 152-APK first-boot AOT dexopt so first launch lands on Smartisan Launcher in seconds!
    g_default_props.set("pm.dexopt.first-boot", "skip");
    g_default_props.set("pm.dexopt.boot-after-ota", "skip");
    g_default_props.set("pm.dexopt.boot-after-mainline-update", "skip");
    g_default_props.set("pm.dexopt.install", "verify");
    g_default_props.set("dalvik.vm.systemuicompilerfilter", "verify");
    g_default_props.set("dalvik.vm.usejit", "true");
    g_default_props.set("dalvik.vm.heapstartsize", "16m");
    g_default_props.set("dalvik.vm.heapgrowthlimit", "256m");
    g_default_props.set("dalvik.vm.heapsize", "512m");
    g_default_props.set("dalvik.vm.heaptargetutilization", "0.75");
    g_default_props.set("dalvik.vm.heapminfree", "2m");
    g_default_props.set("dalvik.vm.heapmaxfree", "8m");
    g_default_props.set("ro.config.isolated_compilation_enabled", "false");

    return true;
}

static void* logdw_thread_main(void* arg) {
    int sfd = static_cast<int>(reinterpret_cast<intptr_t>(arg));
    // Android logdw packet: android_log_header_t (11 bytes) + prio(1) + tag\0 + msg\0
    uint8_t buf[4096];
    while (true) {
        ssize_t n = recv(sfd, buf, sizeof(buf) - 1, 0);
        if (n <= 0) {
            if (errno == EINTR) continue;
            break;
        }
        buf[n] = '\0';
        if (n > 12) {
            uint8_t log_id = buf[0];
            if (log_id == 2 || log_id == 7) continue;  // skip binary events/stats logs
            uint8_t prio = buf[11];
            if (prio < 2 || prio > 7) continue;
            const char* tag = reinterpret_cast<const char*>(buf + 12);
            size_t tlen = strlen(tag);
            const char* msg = (12 + tlen + 1 < static_cast<size_t>(n)) ? (tag + tlen + 1) : "";
            size_t mlen = strlen(msg);
            char clean[1024];
            size_t clen = mlen < sizeof(clean) - 1 ? mlen : sizeof(clean) - 1;
            memcpy(clean, msg, clen);
            while (clen > 0 && (clean[clen - 1] == '\n' || clean[clen - 1] == '\r')) --clen;
            clean[clen] = '\0';
            static const char pchars[] = "??VDIWEF";
            char pc = (prio < 8) ? pchars[prio] : '?';
            log_fmt("[%c/%s] %s\n", pc, tag, clean);
        } else {
            log_fmt("[logdw] short pkt n=%zd\n", n);
        }
    }
    close(sfd);
    return nullptr;
}

static void start_logdw_listener() {
    // Bind synchronously BEFORE spawning thread so /dev/socket/logdw is immediately ready!
    int sfd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (sfd < 0) return;
    struct sockaddr_un addr;
    s_memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    size_t alen = vfs_translate_unix_sock("/dev/socket/logdw",
                                          addr.sun_path, sizeof(addr.sun_path));
    socklen_t slen = static_cast<socklen_t>(offsetof(struct sockaddr_un, sun_path) + alen);
    if (bind(sfd, reinterpret_cast<struct sockaddr*>(&addr), slen) < 0) {
        close(sfd);
        return;
    }
    if (runtime_flags() & SMT_FLAG_THREAD_HELPERS) {
        pthread_t th{};
        if (pthread_create(&th, nullptr, logdw_thread_main,
                           reinterpret_cast<void*>(static_cast<intptr_t>(sfd))) == 0) {
            pthread_detach(th);
        } else {
            close(sfd);
        }
        return;
    }
    pid_t ppid = getpid();
    pid_t pid = fork();
    if (pid == 0) {
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        if (getppid() != ppid) _exit(0);
        logdw_thread_main(reinterpret_cast<void*>(static_cast<intptr_t>(sfd)));
        _exit(0);
    }
    close(sfd);
}

static void* props_thread_main(void* arg) {
    int sfd = static_cast<int>(reinterpret_cast<intptr_t>(arg));
    while (true) {
        int cfd = accept4(sfd, nullptr, nullptr, SOCK_CLOEXEC);
        if (cfd < 0) {
            if (errno == EINTR) continue;
            break;
        }
        uint32_t cmd = 0;
        if (read(cfd, &cmd, sizeof(cmd)) == sizeof(cmd)) {
            if (cmd == 0x00020001u) {  // PROP_MSG_SETPROP2
                uint32_t nlen = 0, vlen = 0;
                char name[256] = {}, val[256] = {};
                bool ok = false;
                if (read(cfd, &nlen, 4) == 4 && nlen < sizeof(name) &&
                    read(cfd, name, nlen) == static_cast<ssize_t>(nlen) &&
                    read(cfd, &vlen, 4) == 4 && vlen < sizeof(val) &&
                    read(cfd, val, vlen) == static_cast<ssize_t>(vlen)) {
                    name[nlen] = '\0';
                    val[vlen] = '\0';
                    ok = set_prop_and_wake(name, val);
                    if (ok && strcmp(name, "sys.boot_completed") == 0 && strcmp(val, "1") == 0) {
                        proc_mark_home_ready();
                    }
                }
                uint32_t reply = ok ? 0u : 0x1002u;  // PROP_SUCCESS vs PROP_ERROR_SET_FAILED
                (void)write(cfd, &reply, sizeof(reply));
            } else if (cmd == 1u) {  // legacy PROP_MSG_SETPROP
                char name[32] = {}, val[92] = {};
                if (read(cfd, name, 32) == 32 && read(cfd, val, 92) == 92) {
                    name[31] = '\0';
                    val[91] = '\0';
                    set_prop_and_wake(name, val);
                    if (strcmp(name, "sys.boot_completed") == 0 && strcmp(val, "1") == 0) {
                        proc_mark_home_ready();
                    }
                }
            }
        }
        close(cfd);
    }
    close(sfd);
    return nullptr;
}

bool props_start_service() {
    start_logdw_listener();
    // Bind property_service synchronously BEFORE spawning thread so it is immediately reachable.
    int sfd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (sfd < 0) return false;
    struct sockaddr_un addr;
    s_memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    size_t alen = vfs_translate_unix_sock("/dev/socket/property_service",
                                          addr.sun_path, sizeof(addr.sun_path));
    socklen_t slen = static_cast<socklen_t>(offsetof(struct sockaddr_un, sun_path) + alen);
    if (bind(sfd, reinterpret_cast<struct sockaddr*>(&addr), slen) < 0 || listen(sfd, 16) < 0) {
        log_fmt("[smtrt] property_service bind failed: %d\n", errno);
        close(sfd);
        return false;
    }

    if (runtime_flags() & SMT_FLAG_THREAD_HELPERS) {
        pthread_t th{};
        if (pthread_create(&th, nullptr, props_thread_main,
                           reinterpret_cast<void*>(static_cast<intptr_t>(sfd))) != 0) {
            close(sfd);
            return false;
        }
        pthread_detach(th);
        return true;
    }
    pid_t ppid = getpid();
    pid_t pid = fork();
    if (pid < 0) {
        close(sfd);
        return false;
    }
    if (pid == 0) {
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        if (getppid() != ppid) _exit(0);
        props_thread_main(reinterpret_cast<void*>(static_cast<intptr_t>(sfd)));
        _exit(0);
    }
    close(sfd);
    return true;
}

}  // namespace smtrt
