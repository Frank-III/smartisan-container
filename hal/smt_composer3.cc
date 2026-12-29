#include "smt_composer3.h"
#include "display_proto.h"
#include "smt_gralloc.h"

#include <aidl/android/hardware/graphics/composer3/BnComposerClient.h>
#include <android/log.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <linux/input.h>
#include <mutex>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>
#include <unordered_map>
#include <vector>

#define LOG_TAG "smt-composer3"
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define ALOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace smt_hal {

using namespace ::aidl::android::hardware::graphics::composer3;
namespace common = ::aidl::android::hardware::graphics::common;
using ::ndk::ScopedAStatus;
using namespace smt_gralloc;

namespace {

constexpr int64_t kPrimaryDisplayId = 0;
constexpr int32_t kDefaultConfigId = 0;
constexpr int32_t kVsyncPeriodNs = 16666666;  // 60 Hz

struct CachedBuffer {
    int fd = -1;
    void* mapped = nullptr;
    SmtHandleData data{};

    void reset() {
        if (mapped && data.total_size > 0) {
            munmap(mapped, data.total_size);
        }
        if (fd >= 0) close(fd);
        fd = -1;
        mapped = nullptr;
        memset(&data, 0, sizeof(data));
    }

    bool importFrom(const ::aidl::android::hardware::common::NativeHandle& nh) {
        reset();
        if (nh.fds.empty() || nh.ints.size() < HANDLE_NUM_INTS) return false;
        int src_fd = nh.fds[0].get();
        if (src_fd < 0) return false;
        SmtHandleData hd{};
        memcpy(&hd, nh.ints.data(), sizeof(hd));
        if (hd.magic != HANDLE_MAGIC || hd.total_size == 0) return false;
        int dfd = fcntl(src_fd, F_DUPFD_CLOEXEC, 0);
        if (dfd < 0) return false;
        void* p = mmap(nullptr, hd.total_size, PROT_READ, MAP_SHARED, dfd, 0);
        if (p == MAP_FAILED) {
            close(dfd);
            return false;
        }
        fd = dfd;
        mapped = p;
        data = hd;
        return true;
    }

    ~CachedBuffer() { reset(); }
    CachedBuffer() = default;
    CachedBuffer(const CachedBuffer&) = delete;
    CachedBuffer& operator=(const CachedBuffer&) = delete;
    CachedBuffer(CachedBuffer&& o) noexcept : fd(o.fd), mapped(o.mapped), data(o.data) {
        o.fd = -1;
        o.mapped = nullptr;
        memset(&o.data, 0, sizeof(o.data));
    }
    CachedBuffer& operator=(CachedBuffer&& o) noexcept {
        if (this != &o) {
            reset();
            fd = o.fd;
            mapped = o.mapped;
            data = o.data;
            o.fd = -1;
            o.mapped = nullptr;
            memset(&o.data, 0, sizeof(o.data));
        }
        return *this;
    }
};

struct LayerState {
    int64_t id = 0;
    Composition composition = Composition::INVALID;
    common::Rect display_frame{0, 0, 0, 0};
    common::FRect source_crop{0, 0, 0, 0};
    common::BlendMode blend_mode = common::BlendMode::PREMULTIPLIED;
    Color color{0, 0, 0, 1};
    float plane_alpha = 1.0f;
    int32_t z_order = 0;
    int32_t active_slot = -1;
    std::unordered_map<int32_t, CachedBuffer> buffer_slots;
};

struct DisplayBridgeClient {
    std::mutex sock_mu;
    std::string host_sock_name;
    int sock_fd = -1;
    int shm_fd = -1;
    void* shm_mem = nullptr;
    size_t shm_size = 0;
    uint32_t width = 1080;
    uint32_t height = 2340;
    bool local_fallback = false;
    std::atomic<bool> stop_input{false};
    std::thread input_thread;

    void startInputReader() {
        if (sock_fd < 0) return;
        input_thread = std::thread([this]() {
            int evfd = -1;
            int32_t next_track = 1;
            int32_t slot_track[10] = {};
            while (!stop_input.load(std::memory_order_relaxed)) {
                int fd = -1;
                {
                    std::lock_guard<std::mutex> lk(sock_mu);
                    fd = sock_fd;
                }
                if (fd < 0) {
                    if (!host_sock_name.empty() && connectHostSocket(host_sock_name.c_str())) {
                        ALOGI("Reconnected to host display bridge @%s", host_sock_name.c_str());
                        uint8_t ping = 1;
                        std::lock_guard<std::mutex> lk(sock_mu);
                        if (sock_fd >= 0) (void)send(sock_fd, &ping, 1, MSG_DONTWAIT | MSG_NOSIGNAL);
                        continue;
                    }
                    usleep(250000);
                    continue;
                }
                smtdisplay::InputPacket pkt{};
                ssize_t n = recv(fd, &pkt, sizeof(pkt), MSG_WAITALL);
                if (n != sizeof(pkt)) {
                    if (n < 0 && errno == EINTR) continue;
                    ALOGI("Host display bridge disconnected; keeping guest alive and waiting to reconnect");
                    {
                        std::lock_guard<std::mutex> lk(sock_mu);
                        if (sock_fd == fd) {
                            close(sock_fd);
                            sock_fd = -1;
                        }
                    }
                    usleep(250000);
                    continue;
                }
                if (evfd < 0) {
                    evfd = open("/dev/input/event0", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
                }
                if (evfd < 0) continue;

                // EventHub calls EVIOCSCLOCKID(CLOCK_MONOTONIC) so evdev timestamps MUST use
                // CLOCK_MONOTONIC (using gettimeofday / CLOCK_REALTIME breaks fling/tap timing).
                auto now_monotonic = []() -> struct timeval {
                    struct timespec ts{};
                    clock_gettime(CLOCK_MONOTONIC, &ts);
                    struct timeval t{};
                    t.tv_sec = ts.tv_sec;
                    t.tv_usec = ts.tv_nsec / 1000;
                    return t;
                };
                struct timeval tv = now_monotonic();
                struct input_event evs[10];
                int cnt = 0;
                auto push = [&](uint16_t type, uint16_t code, int32_t val) {
                    if (cnt < 10) {
                        evs[cnt].time = tv;
                        evs[cnt].type = type;
                        evs[cnt].code = code;
                        evs[cnt].value = val;
                        cnt++;
                    }
                };
                auto flush_evs = [&]() {
                    if (cnt <= 0) return;
                    size_t bytes = static_cast<size_t>(cnt) * sizeof(input_event);
                    if (write(evfd, evs, bytes) < 0) {
                        close(evfd);
                        evfd = open("/dev/input/event0", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
                        if (evfd >= 0 && write(evfd, evs, bytes) < 0) {
                            close(evfd);
                            evfd = -1;
                        }
                    }
                    cnt = 0;
                };
                int slot = std::clamp(pkt.param, 0, 9);
                switch (pkt.type) {
                    case smtdisplay::INPUT_TOUCH_DOWN:
                        slot_track[slot] = next_track++;
                        push(EV_ABS, ABS_MT_SLOT, slot);
                        push(EV_ABS, ABS_MT_TRACKING_ID, slot_track[slot]);
                        push(EV_ABS, ABS_MT_POSITION_X, pkt.x);
                        push(EV_ABS, ABS_MT_POSITION_Y, pkt.y);
                        push(EV_ABS, ABS_MT_TOUCH_MAJOR, 24);
                        push(EV_ABS, ABS_MT_PRESSURE, 128);
                        push(EV_KEY, BTN_TOUCH, 1);
                        push(EV_SYN, SYN_REPORT, 0);
                        flush_evs();
                        break;
                    case smtdisplay::INPUT_TOUCH_MOVE:
                        if (slot_track[slot] != 0) {
                            push(EV_ABS, ABS_MT_SLOT, slot);
                            push(EV_ABS, ABS_MT_POSITION_X, pkt.x);
                            push(EV_ABS, ABS_MT_POSITION_Y, pkt.y);
                            push(EV_SYN, SYN_REPORT, 0);
                            flush_evs();
                        }
                        break;
                    case smtdisplay::INPUT_TOUCH_UP: {
                        slot_track[slot] = 0;
                        bool any_down = false;
                        for (int s = 0; s < 10; ++s) {
                            if (slot_track[s] != 0) { any_down = true; break; }
                        }
                        push(EV_ABS, ABS_MT_SLOT, slot);
                        push(EV_ABS, ABS_MT_TRACKING_ID, -1);
                        if (!any_down) {
                            push(EV_KEY, BTN_TOUCH, 0);
                        }
                        push(EV_SYN, SYN_REPORT, 0);
                        flush_evs();
                        break;
                    }
                    case smtdisplay::INPUT_KEY_BACK:
                    case smtdisplay::INPUT_KEY_HOME:
                    case smtdisplay::INPUT_KEY_RECENTS: {
                        uint16_t kc = (pkt.type == smtdisplay::INPUT_KEY_BACK)   ? KEY_BACK
                                      : (pkt.type == smtdisplay::INPUT_KEY_HOME) ? KEY_HOMEPAGE
                                                                                 : KEY_APPSELECT;
                        push(EV_KEY, kc, 1);
                        push(EV_SYN, SYN_REPORT, 0);
                        flush_evs();
                        usleep(15000);
                        tv = now_monotonic();
                        push(EV_KEY, kc, 0);
                        push(EV_SYN, SYN_REPORT, 0);
                        flush_evs();
                        break;
                    }
                    default:
                        break;
                }
            }
            if (evfd >= 0) close(evfd);
        });
    }

    void init(uint32_t w, uint32_t h) {
        width = w;
        height = h;
        const char* sname = getenv("SMT_DISPLAY_SOCK");
        if (sname && sname[0]) {
            host_sock_name = sname;
            if (connectHostSocket(sname)) {
                ALOGI("Connected to host display bridge @%s (%ux%u)", sname, width, height);
                startInputReader();
                return;
            }
        }
        // Fallback: local memfd or file-backed framebuffer for headless/Linux verification.
        const char* fb_path = getenv("SMT_FB_FILE");
        size_t sz = sizeof(smtdisplay::DisplayShmHeader) +
                    static_cast<size_t>(smtdisplay::MAX_WIDTH) * smtdisplay::MAX_HEIGHT * 4;
        int fd = -1;
        if (fb_path && fb_path[0]) {
            fd = open(fb_path, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
        } else {
            fd = static_cast<int>(syscall(SYS_memfd_create, "smt_fb", MFD_CLOEXEC));
        }
        if (fd >= 0 && ftruncate(fd, static_cast<off_t>(sz)) == 0) {
            void* m = mmap(nullptr, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
            if (m != MAP_FAILED) {
                shm_fd = fd;
                shm_mem = m;
                shm_size = sz;
                local_fallback = true;
                auto* hdr = static_cast<smtdisplay::DisplayShmHeader*>(shm_mem);
                hdr->magic = smtdisplay::DISPLAY_MAGIC;
                hdr->width = width;
                hdr->height = height;
                hdr->stride = width * 4;
                hdr->frame_seq.store(0);
                hdr->ready.store(1);
                ALOGI("Initialized local framebuffer (%ux%u) path=%s", width, height,
                      fb_path ? fb_path : "memfd");
                return;
            }
        }
        if (fd >= 0) close(fd);
    }

    bool connectHostSocket(const char* abstract_name) {
        int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0) return false;
        struct sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        addr.sun_path[0] = '\0';
        size_t nlen = strlen(abstract_name);
        if (nlen >= sizeof(addr.sun_path) - 1) nlen = sizeof(addr.sun_path) - 1;
        memcpy(addr.sun_path + 1, abstract_name, nlen);
        socklen_t slen = static_cast<socklen_t>(offsetof(struct sockaddr_un, sun_path) + 1 + nlen);
        if (connect(fd, reinterpret_cast<struct sockaddr*>(&addr), slen) < 0) {
            close(fd);
            return false;
        }

        // Receive DisplayShmHeader memfd via SCM_RIGHTS.
        uint8_t dummy = 0;
        struct iovec iov{&dummy, 1};
        union {
            struct cmsghdr align;
            char buf[CMSG_SPACE(sizeof(int))];
        } u{};
        struct msghdr mh{};
        mh.msg_iov = &iov;
        mh.msg_iovlen = 1;
        mh.msg_control = u.buf;
        mh.msg_controllen = sizeof(u.buf);
        if (recvmsg(fd, &mh, 0) <= 0) {
            close(fd);
            return false;
        }
        int rfd = -1;
        for (struct cmsghdr* cm = CMSG_FIRSTHDR(&mh); cm; cm = CMSG_NXTHDR(&mh, cm)) {
            if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS) {
                memcpy(&rfd, CMSG_DATA(cm), sizeof(int));
                break;
            }
        }
        if (rfd < 0) {
            close(fd);
            return false;
        }
        size_t sz = sizeof(smtdisplay::DisplayShmHeader) +
                    static_cast<size_t>(smtdisplay::MAX_WIDTH) * smtdisplay::MAX_HEIGHT * 4;
        void* m = mmap(nullptr, sz, PROT_READ | PROT_WRITE, MAP_SHARED, rfd, 0);
        if (m == MAP_FAILED) {
            close(rfd);
            close(fd);
            return false;
        }
        std::lock_guard<std::mutex> lk(sock_mu);
        if (shm_mem != nullptr) {
            // Reconnect: preserve existing mapped framebuffer contents if host sent a fresh memfd,
            // then close the redundant fd so SurfaceFlinger's shm_mem pointer never changes!
            memcpy(m, shm_mem, sizeof(smtdisplay::DisplayShmHeader) + static_cast<size_t>(width) * height * 4);
            munmap(m, sz);
            close(rfd);
            sock_fd = fd;
            return true;
        }
        sock_fd = fd;
        shm_fd = rfd;
        shm_mem = m;
        shm_size = sz;
        auto* hdr = static_cast<smtdisplay::DisplayShmHeader*>(shm_mem);
        hdr->magic = smtdisplay::DISPLAY_MAGIC;
        hdr->width = width;
        hdr->height = height;
        hdr->stride = width * 4;
        hdr->ready.store(1, std::memory_order_release);
        return true;
    }

    uint32_t* pixels() {
        if (!shm_mem) return nullptr;
        return reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(shm_mem) +
                                           sizeof(smtdisplay::DisplayShmHeader));
    }

    void publishFrame() {
        if (!shm_mem) return;
        auto* hdr = static_cast<smtdisplay::DisplayShmHeader*>(shm_mem);
        hdr->width = width;
        hdr->height = height;
        hdr->stride = width * 4;
        uint32_t seq = hdr->frame_seq.fetch_add(1, std::memory_order_acq_rel) + 1;
        {
            std::lock_guard<std::mutex> lk(sock_mu);
            if (sock_fd >= 0) {
                uint8_t ping = 1;
                (void)send(sock_fd, &ping, 1, MSG_DONTWAIT | MSG_NOSIGNAL);
            }
        }
        if (seq <= 5 || (seq % 60) == 0) {
            ALOGI("Presented REAL SurfaceFlinger frame #%u (%ux%u)", seq, width, height);
        }
    }

    ~DisplayBridgeClient() {
        stop_input.store(true);
        if (sock_fd >= 0) shutdown(sock_fd, SHUT_RDWR);
        if (input_thread.joinable()) input_thread.join();
        if (shm_mem) munmap(shm_mem, shm_size);
        if (shm_fd >= 0) close(shm_fd);
        if (sock_fd >= 0) close(sock_fd);
    }
};

class SmtComposerClient : public BnComposerClient {
  public:
    SmtComposerClient(uint32_t w, uint32_t h, uint32_t dpi) : width_(w), height_(h), dpi_(dpi) {
        bridge_.init(w, h);
        force_device_comp_ = (getenv("SMT_HWC_DEVICE_COMP") != nullptr &&
                              getenv("SMT_HWC_DEVICE_COMP")[0] == '1');
        vsync_thread_ = std::thread([this]() { vsyncLoop(); });
    }

    ~SmtComposerClient() override {
        stop_vsync_.store(true);
        if (vsync_thread_.joinable()) vsync_thread_.join();
    }

    ScopedAStatus createLayer(int64_t display, int32_t /*bufferSlotCount*/,
                              int64_t* outLayer) override {
        if (display != kPrimaryDisplayId) return err(EX_BAD_DISPLAY);
        std::lock_guard<std::mutex> lk(mtx_);
        int64_t id = next_layer_id_++;
        LayerState st;
        st.id = id;
        layers_[id] = std::move(st);
        *outLayer = id;
        return ScopedAStatus::ok();
    }

    ScopedAStatus createVirtualDisplay(int32_t, int32_t, common::PixelFormat, int32_t,
                                       VirtualDisplay*) override {
        return err(EX_UNSUPPORTED);
    }

    ScopedAStatus destroyLayer(int64_t display, int64_t layer) override {
        if (display != kPrimaryDisplayId) return err(EX_BAD_DISPLAY);
        std::lock_guard<std::mutex> lk(mtx_);
        layers_.erase(layer);
        return ScopedAStatus::ok();
    }

    ScopedAStatus destroyVirtualDisplay(int64_t) override { return err(EX_BAD_DISPLAY); }

    ScopedAStatus executeCommands(const std::vector<DisplayCommand>& commands,
                                  std::vector<CommandResultPayload>* results) override {
        std::lock_guard<std::mutex> lk(mtx_);
        if (results) results->clear();

        for (const auto& cmd : commands) {
            if (cmd.display != kPrimaryDisplayId) continue;

            // Apply layer state updates.
            for (const auto& lc : cmd.layers) {
                if (lc.layerLifecycleBatchCommandType == LayerLifecycleBatchCommandType::CREATE) {
                    LayerState st;
                    st.id = lc.layer;
                    layers_[lc.layer] = std::move(st);
                } else if (lc.layerLifecycleBatchCommandType ==
                           LayerLifecycleBatchCommandType::DESTROY) {
                    layers_.erase(lc.layer);
                    continue;
                }
                auto it = layers_.find(lc.layer);
                if (it == layers_.end()) continue;
                LayerState& ls = it->second;
                if (lc.composition) ls.composition = lc.composition->composition;
                if (lc.displayFrame) ls.display_frame = *lc.displayFrame;
                if (lc.sourceCrop) ls.source_crop = *lc.sourceCrop;
                if (lc.blendMode) ls.blend_mode = lc.blendMode->blendMode;
                if (lc.color) ls.color = *lc.color;
                if (lc.planeAlpha) ls.plane_alpha = lc.planeAlpha->alpha;
                if (lc.z) ls.z_order = lc.z->z;
                if (lc.buffer) {
                    ls.active_slot = lc.buffer->slot;
                    // In CLIENT composition mode (default), SurfaceFlinger already composites all
                    // layers into cmd.clientTarget; importing every layer's 5 MB memfd here would
                    // pin hundreds of MB of unused app buffers inside smt-hald!
                    if (force_device_comp_ && lc.buffer->handle) {
                        if (ls.buffer_slots.size() >= 4 &&
                            ls.buffer_slots.find(lc.buffer->slot) == ls.buffer_slots.end()) {
                            ls.buffer_slots.clear();
                        }
                        ls.buffer_slots[lc.buffer->slot].importFrom(*lc.buffer->handle);
                    }
                }
                if (lc.bufferSlotsToClear) {
                    for (int32_t s : *lc.bufferSlotsToClear) ls.buffer_slots.erase(s);
                }
            }

            // Apply ClientTarget buffer update (SurfaceFlinger's Skia-composited framebuffer!).
            if (cmd.clientTarget) {
                const auto& ct = *cmd.clientTarget;
                client_target_slot_ = ct.buffer.slot;
                if (ct.buffer.handle) {
                    if (client_targets_.size() >= 4 &&
                        client_targets_.find(ct.buffer.slot) == client_targets_.end()) {
                        client_targets_.clear();
                    }
                    client_targets_[ct.buffer.slot].importFrom(*ct.buffer.handle);
                }
            }

            bool do_validate = cmd.validateDisplay || cmd.presentOrValidateDisplay;
            bool do_present = cmd.presentDisplay;

            if (do_validate) {
                ChangedCompositionTypes changed;
                changed.display = kPrimaryDisplayId;
                for (auto& [lid, ls] : layers_) {
                    Composition target = force_device_comp_ ? ls.composition : Composition::CLIENT;
                    if (force_device_comp_ && target != Composition::DEVICE &&
                        target != Composition::SOLID_COLOR) {
                        target = Composition::CLIENT;
                    }
                    if (ls.composition != target) {
                        ChangedCompositionLayer ccl;
                        ccl.layer = lid;
                        ccl.composition = target;
                        changed.layers.push_back(ccl);
                        ls.composition = target;
                    }
                }
                if (!changed.layers.empty() && results) {
                    results->push_back(
                        CommandResultPayload::make<CommandResultPayload::changedCompositionTypes>(
                            std::move(changed)));
                }
                if (cmd.presentOrValidateDisplay && results) {
                    PresentOrValidate pov;
                    pov.display = kPrimaryDisplayId;
                    if (changed.layers.empty() && !force_device_comp_) {
                        // Already validated as CLIENT — or let SF validate cleanly.
                        pov.result = PresentOrValidate::Result::Validated;
                    } else {
                        pov.result = PresentOrValidate::Result::Validated;
                    }
                    results->push_back(
                        CommandResultPayload::make<CommandResultPayload::presentOrValidateResult>(
                            pov));
                }
            }

            if (do_present) {
                presentLocked();
                if (results) {
                    // Note: PresentFence.fence is non-@nullable in HWC3 AIDL, so passing -1 causes
                    // UNEXPECTED_NULL and fails executeCommands. Omitting PresentFence when there
                    // is no fence tells SurfaceFlinger the frame is already signaled (NO_FENCE).
                    ReleaseFences rf;
                    rf.display = kPrimaryDisplayId;
                    results->push_back(
                        CommandResultPayload::make<CommandResultPayload::releaseFences>(
                            std::move(rf)));
                }
            }
        }
        return ScopedAStatus::ok();
    }

    ScopedAStatus getActiveConfig(int64_t display, int32_t* ret) override {
        if (display != kPrimaryDisplayId) return err(EX_BAD_DISPLAY);
        *ret = kDefaultConfigId;
        return ScopedAStatus::ok();
    }

    ScopedAStatus getColorModes(int64_t display, std::vector<ColorMode>* ret) override {
        if (display != kPrimaryDisplayId) return err(EX_BAD_DISPLAY);
        *ret = {ColorMode::NATIVE};
        return ScopedAStatus::ok();
    }

    ScopedAStatus getDataspaceSaturationMatrix(common::Dataspace,
                                               std::vector<float>* ret) override {
        *ret = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        return ScopedAStatus::ok();
    }

    ScopedAStatus getDisplayAttribute(int64_t display, int32_t config, DisplayAttribute attr,
                                      int32_t* ret) override {
        if (display != kPrimaryDisplayId) return err(EX_BAD_DISPLAY);
        if (config != kDefaultConfigId) return err(EX_BAD_CONFIG);
        switch (attr) {
            case DisplayAttribute::WIDTH: *ret = static_cast<int32_t>(width_); break;
            case DisplayAttribute::HEIGHT: *ret = static_cast<int32_t>(height_); break;
            case DisplayAttribute::VSYNC_PERIOD: *ret = kVsyncPeriodNs; break;
            case DisplayAttribute::DPI_X: *ret = static_cast<int32_t>(dpi_ * 1000); break;
            case DisplayAttribute::DPI_Y: *ret = static_cast<int32_t>(dpi_ * 1000); break;
            case DisplayAttribute::CONFIG_GROUP: *ret = 0; break;
            default: return err(EX_BAD_PARAMETER);
        }
        return ScopedAStatus::ok();
    }

    ScopedAStatus getDisplayCapabilities(int64_t display,
                                         std::vector<DisplayCapability>* ret) override {
        if (display != kPrimaryDisplayId) return err(EX_BAD_DISPLAY);
        ret->clear();
        return ScopedAStatus::ok();
    }

    ScopedAStatus getDisplayConfigs(int64_t display, std::vector<int32_t>* ret) override {
        if (display != kPrimaryDisplayId) return err(EX_BAD_DISPLAY);
        *ret = {kDefaultConfigId};
        return ScopedAStatus::ok();
    }

    ScopedAStatus getDisplayConnectionType(int64_t display, DisplayConnectionType* ret) override {
        if (display != kPrimaryDisplayId) return err(EX_BAD_DISPLAY);
        *ret = DisplayConnectionType::INTERNAL;
        return ScopedAStatus::ok();
    }

    ScopedAStatus getDisplayIdentificationData(int64_t display,
                                               DisplayIdentification* ret) override {
        if (display != kPrimaryDisplayId) return err(EX_BAD_DISPLAY);
        ret->port = 0;
        ret->data.clear();
        return err(EX_UNSUPPORTED);
    }

    ScopedAStatus getDisplayName(int64_t display, std::string* ret) override {
        if (display != kPrimaryDisplayId) return err(EX_BAD_DISPLAY);
        *ret = "Smartisan Virtual Display";
        return ScopedAStatus::ok();
    }

    ScopedAStatus getDisplayVsyncPeriod(int64_t display, int32_t* ret) override {
        if (display != kPrimaryDisplayId) return err(EX_BAD_DISPLAY);
        *ret = kVsyncPeriodNs;
        return ScopedAStatus::ok();
    }

    ScopedAStatus getDisplayedContentSample(int64_t, int64_t, int64_t,
                                            DisplayContentSample*) override {
        return err(EX_UNSUPPORTED);
    }

    ScopedAStatus getDisplayedContentSamplingAttributes(
        int64_t, DisplayContentSamplingAttributes*) override {
        return err(EX_UNSUPPORTED);
    }

    ScopedAStatus getDisplayPhysicalOrientation(int64_t display, common::Transform* ret) override {
        if (display != kPrimaryDisplayId) return err(EX_BAD_DISPLAY);
        *ret = common::Transform::NONE;
        return ScopedAStatus::ok();
    }

    ScopedAStatus getHdrCapabilities(int64_t display, HdrCapabilities* ret) override {
        if (display != kPrimaryDisplayId) return err(EX_BAD_DISPLAY);
        *ret = HdrCapabilities{};
        return ScopedAStatus::ok();
    }

    ScopedAStatus getMaxVirtualDisplayCount(int32_t* ret) override {
        *ret = 0;
        return ScopedAStatus::ok();
    }

    ScopedAStatus getPerFrameMetadataKeys(int64_t display,
                                          std::vector<PerFrameMetadataKey>* ret) override {
        if (display != kPrimaryDisplayId) return err(EX_BAD_DISPLAY);
        ret->clear();
        return ScopedAStatus::ok();
    }

    ScopedAStatus getReadbackBufferAttributes(int64_t, ReadbackBufferAttributes*) override {
        return err(EX_UNSUPPORTED);
    }

    ScopedAStatus getReadbackBufferFence(int64_t, ndk::ScopedFileDescriptor*) override {
        return err(EX_UNSUPPORTED);
    }

    ScopedAStatus getRenderIntents(int64_t display, ColorMode,
                                   std::vector<RenderIntent>* ret) override {
        if (display != kPrimaryDisplayId) return err(EX_BAD_DISPLAY);
        *ret = {RenderIntent::COLORIMETRIC};
        return ScopedAStatus::ok();
    }

    ScopedAStatus getSupportedContentTypes(int64_t display,
                                           std::vector<ContentType>* ret) override {
        if (display != kPrimaryDisplayId) return err(EX_BAD_DISPLAY);
        ret->clear();
        return ScopedAStatus::ok();
    }

    ScopedAStatus getDisplayDecorationSupport(
        int64_t display, std::optional<common::DisplayDecorationSupport>* ret) override {
        if (display != kPrimaryDisplayId) return err(EX_BAD_DISPLAY);
        *ret = std::nullopt;
        return ScopedAStatus::ok();
    }

    ScopedAStatus registerCallback(const std::shared_ptr<IComposerCallback>& cb) override {
        {
            std::lock_guard<std::mutex> lk(cb_mtx_);
            callback_ = cb;
        }
        if (cb) {
            ALOGI("SurfaceFlinger registered Composer3 callback -> firing hotplug(0, true)");
            cb->onHotplug(kPrimaryDisplayId, true);
        }
        return ScopedAStatus::ok();
    }

    ScopedAStatus setActiveConfig(int64_t display, int32_t config) override {
        if (display != kPrimaryDisplayId) return err(EX_BAD_DISPLAY);
        if (config != kDefaultConfigId) return err(EX_BAD_CONFIG);
        return ScopedAStatus::ok();
    }

    ScopedAStatus setActiveConfigWithConstraints(int64_t display, int32_t config,
                                                 const VsyncPeriodChangeConstraints&,
                                                 VsyncPeriodChangeTimeline* timeline) override {
        if (display != kPrimaryDisplayId) return err(EX_BAD_DISPLAY);
        if (config != kDefaultConfigId) return err(EX_BAD_CONFIG);
        if (timeline) {
            timeline->newVsyncAppliedTimeNanos = nowNs();
            timeline->refreshRequired = false;
            timeline->refreshTimeNanos = 0;
        }
        return ScopedAStatus::ok();
    }

    ScopedAStatus setBootDisplayConfig(int64_t, int32_t) override { return err(EX_UNSUPPORTED); }
    ScopedAStatus clearBootDisplayConfig(int64_t) override { return err(EX_UNSUPPORTED); }
    ScopedAStatus getPreferredBootDisplayConfig(int64_t, int32_t*) override {
        return err(EX_UNSUPPORTED);
    }
    ScopedAStatus setAutoLowLatencyMode(int64_t, bool) override { return err(EX_UNSUPPORTED); }
    ScopedAStatus setClientTargetSlotCount(int64_t display, int32_t) override {
        return (display == kPrimaryDisplayId) ? ScopedAStatus::ok() : err(EX_BAD_DISPLAY);
    }
    ScopedAStatus setColorMode(int64_t display, ColorMode, RenderIntent) override {
        return (display == kPrimaryDisplayId) ? ScopedAStatus::ok() : err(EX_BAD_DISPLAY);
    }
    ScopedAStatus setContentType(int64_t, ContentType) override { return err(EX_UNSUPPORTED); }
    ScopedAStatus setDisplayedContentSamplingEnabled(int64_t, bool, FormatColorComponent,
                                                     int64_t) override {
        return err(EX_UNSUPPORTED);
    }
    ScopedAStatus setPowerMode(int64_t display, PowerMode mode) override {
        if (display != kPrimaryDisplayId) return err(EX_BAD_DISPLAY);
        ALOGI("Display 0 setPowerMode(%d)", static_cast<int>(mode));
        return ScopedAStatus::ok();
    }
    ScopedAStatus setReadbackBuffer(int64_t, const ::aidl::android::hardware::common::NativeHandle&,
                                    const ndk::ScopedFileDescriptor&) override {
        return err(EX_UNSUPPORTED);
    }
    ScopedAStatus setVsyncEnabled(int64_t display, bool enabled) override {
        if (display != kPrimaryDisplayId) return err(EX_BAD_DISPLAY);
        vsync_enabled_.store(enabled, std::memory_order_release);
        return ScopedAStatus::ok();
    }
    ScopedAStatus setIdleTimerEnabled(int64_t, int32_t) override { return err(EX_UNSUPPORTED); }
    ScopedAStatus getOverlaySupport(OverlayProperties* ret) override {
        if (ret) *ret = OverlayProperties{};
        return ScopedAStatus::ok();
    }
    ScopedAStatus getHdrConversionCapabilities(
        std::vector<common::HdrConversionCapability>* ret) override {
        if (ret) ret->clear();
        return ScopedAStatus::ok();
    }
    ScopedAStatus setHdrConversionStrategy(const common::HdrConversionStrategy&,
                                           common::Hdr* ret) override {
        if (ret) *ret = common::Hdr::INVALID;
        return ScopedAStatus::ok();
    }
    ScopedAStatus setRefreshRateChangedCallbackDebugEnabled(int64_t, bool) override {
        return ScopedAStatus::ok();
    }
    ScopedAStatus getDisplayConfigurations(int64_t display, int32_t /*maxFrameIntervalNs*/,
                                           std::vector<DisplayConfiguration>* ret) override {
        if (display != kPrimaryDisplayId) return err(EX_BAD_DISPLAY);
        DisplayConfiguration cfg;
        cfg.configId = kDefaultConfigId;
        cfg.width = static_cast<int32_t>(width_);
        cfg.height = static_cast<int32_t>(height_);
        cfg.dpi = DisplayConfiguration::Dpi{static_cast<float>(dpi_), static_cast<float>(dpi_)};
        cfg.configGroup = 0;
        cfg.vsyncPeriod = kVsyncPeriodNs;
        cfg.hdrOutputType = OutputType::SDR;
        *ret = {cfg};
        return ScopedAStatus::ok();
    }
    ScopedAStatus notifyExpectedPresent(int64_t, const ClockMonotonicTimestamp&, int32_t) override {
        return ScopedAStatus::ok();
    }
    ScopedAStatus getMaxLayerPictureProfiles(int64_t, int32_t* ret) override {
        if (ret) *ret = 0;
        return ScopedAStatus::ok();
    }
    ScopedAStatus startHdcpNegotiation(
        int64_t, const ::aidl::android::hardware::drm::HdcpLevels&) override {
        return err(EX_UNSUPPORTED);
    }
    ScopedAStatus getLuts(int64_t, const std::vector<Buffer>&, std::vector<Luts>*) override {
        return err(EX_UNSUPPORTED);
    }
    ScopedAStatus getDisplayKnownVsyncSample(int64_t, VsyncSample*) override {
        return err(EX_UNSUPPORTED);
    }

  private:
    static ScopedAStatus err(int32_t code) {
        return ScopedAStatus::fromServiceSpecificError(code);
    }

    static int64_t nowNs() {
        struct timespec ts{};
        clock_gettime(CLOCK_MONOTONIC, &ts);
        return static_cast<int64_t>(ts.tv_sec) * 1000000000LL + ts.tv_nsec;
    }

    void vsyncLoop() {
        while (!stop_vsync_.load(std::memory_order_relaxed)) {
            usleep(16666);
            if (!vsync_enabled_.load(std::memory_order_acquire)) continue;
            std::shared_ptr<IComposerCallback> cb;
            {
                std::lock_guard<std::mutex> lk(cb_mtx_);
                cb = callback_;
            }
            if (cb) {
                cb->onVsync(kPrimaryDisplayId, nowNs(), kVsyncPeriodNs);
            }
        }
    }

    void presentLocked() {
        uint32_t* dst = bridge_.pixels();
        if (!dst) return;

        // Path 1: SurfaceFlinger Skia RenderEngine ClientTarget buffer!
        auto ctit = client_targets_.find(client_target_slot_);
        if (!force_device_comp_ && ctit != client_targets_.end() && ctit->second.mapped) {
            const CachedBuffer& cb = ctit->second;
            const auto* src = static_cast<const uint32_t*>(cb.mapped);
            uint32_t copy_w = std::min(width_, cb.data.width);
            uint32_t copy_h = std::min(height_, cb.data.height);
            uint32_t src_stride = cb.data.stride;
            for (uint32_t y = 0; y < copy_h; ++y) {
                memcpy(dst + static_cast<size_t>(y) * width_,
                       src + static_cast<size_t>(y) * src_stride,
                       static_cast<size_t>(copy_w) * 4);
            }
            bridge_.publishFrame();
            return;
        }

        // Path 2: Software layer compositor for DEVICE + SOLID_COLOR layers.
        memset(dst, 0, static_cast<size_t>(width_) * height_ * 4);
        std::vector<const LayerState*> ordered;
        for (const auto& [lid, ls] : layers_) ordered.push_back(&ls);
        std::sort(ordered.begin(), ordered.end(),
                  [](const LayerState* a, const LayerState* b) { return a->z_order < b->z_order; });

        for (const LayerState* ls : ordered) {
            int32_t x0 = std::max(0, ls->display_frame.left);
            int32_t y0 = std::max(0, ls->display_frame.top);
            int32_t x1 = std::min(static_cast<int32_t>(width_), ls->display_frame.right);
            int32_t y1 = std::min(static_cast<int32_t>(height_), ls->display_frame.bottom);
            if (x1 <= x0 || y1 <= y0) continue;

            if (ls->composition == Composition::SOLID_COLOR) {
                uint8_t r = static_cast<uint8_t>(std::clamp(ls->color.r, 0.f, 1.f) * 255.f);
                uint8_t g = static_cast<uint8_t>(std::clamp(ls->color.g, 0.f, 1.f) * 255.f);
                uint8_t b = static_cast<uint8_t>(std::clamp(ls->color.b, 0.f, 1.f) * 255.f);
                uint8_t a = static_cast<uint8_t>(
                    std::clamp(ls->color.a * ls->plane_alpha, 0.f, 1.f) * 255.f);
                uint32_t px = r | (static_cast<uint32_t>(g) << 8) |
                              (static_cast<uint32_t>(b) << 16) | (static_cast<uint32_t>(a) << 24);
                for (int32_t y = y0; y < y1; ++y) {
                    uint32_t* row = dst + static_cast<size_t>(y) * width_;
                    for (int32_t x = x0; x < x1; ++x) row[x] = px;
                }
                continue;
            }
            auto bit = ls->buffer_slots.find(ls->active_slot);
            if (bit == ls->buffer_slots.end() || !bit->second.mapped) continue;
            const CachedBuffer& cb = bit->second;
            const auto* src = static_cast<const uint32_t*>(cb.mapped);
            for (int32_t y = y0; y < y1; ++y) {
                int32_t sy = y - ls->display_frame.top;
                if (sy < 0 || static_cast<uint32_t>(sy) >= cb.data.height) continue;
                const uint32_t* srow = src + static_cast<size_t>(sy) * cb.data.stride;
                uint32_t* drow = dst + static_cast<size_t>(y) * width_;
                for (int32_t x = x0; x < x1; ++x) {
                    int32_t sx = x - ls->display_frame.left;
                    if (sx < 0 || static_cast<uint32_t>(sx) >= cb.data.width) continue;
                    uint32_t spx = srow[sx];
                    uint32_t sa = (spx >> 24) & 0xffu;
                    if (sa == 255 || ls->blend_mode == common::BlendMode::NONE) {
                        drow[x] = spx | 0xff000000u;
                    } else if (sa > 0) {
                        uint32_t dpx = drow[x];
                        uint32_t inv = 255u - sa;
                        uint32_t r = std::min(255u, (spx & 0xffu) + (((dpx & 0xffu) * inv) >> 8));
                        uint32_t g = std::min(255u, ((spx >> 8) & 0xffu) + ((((dpx >> 8) & 0xffu) * inv) >> 8));
                        uint32_t b = std::min(255u, ((spx >> 16) & 0xffu) + ((((dpx >> 16) & 0xffu) * inv) >> 8));
                        drow[x] = r | (g << 8) | (b << 16) | 0xff000000u;
                    }
                }
            }
        }
        bridge_.publishFrame();
    }

    uint32_t width_;
    uint32_t height_;
    uint32_t dpi_;
    bool force_device_comp_ = false;
    DisplayBridgeClient bridge_;

    std::mutex mtx_;
    int64_t next_layer_id_ = 1;
    std::unordered_map<int64_t, LayerState> layers_;
    int32_t client_target_slot_ = -1;
    std::unordered_map<int32_t, CachedBuffer> client_targets_;

    std::mutex cb_mtx_;
    std::shared_ptr<IComposerCallback> callback_;
    std::atomic<bool> vsync_enabled_{false};
    std::atomic<bool> stop_vsync_{false};
    std::thread vsync_thread_;
};

}  // namespace

SmtComposer::SmtComposer(uint32_t width, uint32_t height, uint32_t dpi)
    : width_(width), height_(height), dpi_(dpi) {}

ScopedAStatus SmtComposer::createClient(std::shared_ptr<IComposerClient>* ret) {
    if (!ret) return ScopedAStatus::fromServiceSpecificError(EX_NO_RESOURCES);
    ALOGI("Creating SmtComposerClient (%ux%u @ %u dpi)", width_, height_, dpi_);
    *ret = ndk::SharedRefBase::make<SmtComposerClient>(width_, height_, dpi_);
    return ScopedAStatus::ok();
}

ScopedAStatus SmtComposer::getCapabilities(std::vector<Capability>* ret) {
    if (ret) ret->clear();
    return ScopedAStatus::ok();
}

}  // namespace smt_hal
