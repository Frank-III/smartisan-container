#include <android/log.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <jni.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <poll.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>

#include "../../../../hal/display_proto.h"

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "SmtBridge", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "SmtBridge", __VA_ARGS__)

namespace {

using namespace smtdisplay;

std::mutex g_win_mutex;
ANativeWindow* g_window = nullptr;

std::mutex g_lifecycle_mutex;
std::mutex g_sock_mutex;
int g_server_fd = -1;
int g_client_fd = -1;
int g_shm_fd = -1;
void* g_shm_mem = nullptr;
size_t g_shm_size = 0;
std::atomic<bool> g_running{false};
std::atomic<uint64_t> g_nonblack_frames{0};
std::thread g_thread;

static void blit_to_window() {
    std::lock_guard<std::mutex> lock(g_win_mutex);
    if (!g_window || !g_shm_mem) return;

    auto* hdr = static_cast<DisplayShmHeader*>(g_shm_mem);
    int32_t w = static_cast<int32_t>(std::min(hdr->width, MAX_WIDTH));
    int32_t h = static_cast<int32_t>(std::min(hdr->height, MAX_HEIGHT));
    if (w <= 0 || h <= 0) return;

    const auto* src = reinterpret_cast<const uint32_t*>(
        static_cast<const uint8_t*>(g_shm_mem) + sizeof(DisplayShmHeader));

    // Detect when SurfaceFlinger presents its first real non-black frame so the splash can fade out.
    if (g_nonblack_frames.load(std::memory_order_relaxed) == 0) {
        size_t total = static_cast<size_t>(w) * static_cast<size_t>(h);
        size_t nonblack = 0;
        for (size_t i = 0; i < total; i += 257) {
            if ((src[i] & 0x00ffffffu) != 0) {
                if (++nonblack >= 16) {
                    g_nonblack_frames.fetch_add(1, std::memory_order_release);
                    break;
                }
            }
        }
    } else {
        g_nonblack_frames.fetch_add(1, std::memory_order_release);
    }

    ANativeWindow_setBuffersGeometry(g_window, w, h, WINDOW_FORMAT_RGBA_8888);
    ANativeWindow_Buffer buf{};
    if (ANativeWindow_lock(g_window, &buf, nullptr) != 0) return;

    auto* dst = static_cast<uint32_t*>(buf.bits);
    int32_t copy_w = std::min(w, buf.width);
    int32_t copy_h = std::min(h, buf.height);
    for (int32_t y = 0; y < copy_h; ++y) {
        memcpy(dst + y * buf.stride, src + y * w, static_cast<size_t>(copy_w) * 4);
    }
    ANativeWindow_unlockAndPost(g_window);
}

static bool send_shm_fd(int cfd, int shm_fd) {
    uint8_t dummy = 1;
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
    struct cmsghdr* cm = CMSG_FIRSTHDR(&mh);
    cm->cmsg_level = SOL_SOCKET;
    cm->cmsg_type = SCM_RIGHTS;
    cm->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(cm), &shm_fd, sizeof(int));
    return sendmsg(cfd, &mh, 0) > 0;
}

static void server_loop() {
    LOGI("Display bridge server thread started");
    while (g_running.load(std::memory_order_acquire)) {
        struct pollfd pfd{g_server_fd, POLLIN, 0};
        int pr = poll(&pfd, 1, 200);
        if (pr <= 0) continue;

        int cfd = accept(g_server_fd, nullptr, nullptr);
        if (cfd < 0) continue;
        LOGI("Guest smt-composer connected (fd=%d)", cfd);

        if (!send_shm_fd(cfd, g_shm_fd)) {
            LOGE("Failed to send framebuffer memfd");
            close(cfd);
            continue;
        }
        {
            std::lock_guard<std::mutex> sl(g_sock_mutex);
            if (g_client_fd >= 0) close(g_client_fd);
            g_client_fd = cfd;
        }

        // Wait for 1-byte frame notifications from guest compositor and blit!
        while (g_running.load(std::memory_order_acquire)) {
            struct pollfd cpfd{cfd, POLLIN, 0};
            int cr = poll(&cpfd, 1, 200);
            if (cr < 0) break;
            if (cr == 0) continue;
            if (cpfd.revents & (POLLHUP | POLLERR)) break;
            if (cpfd.revents & POLLIN) {
                uint8_t ping[32];
                ssize_t n = read(cfd, ping, sizeof(ping));
                if (n <= 0) break;
                blit_to_window();
            }
        }
        {
            std::lock_guard<std::mutex> sl(g_sock_mutex);
            if (g_client_fd == cfd) g_client_fd = -1;
        }
        close(cfd);
        LOGI("Guest smt-composer disconnected");
    }
}

}  // namespace

extern "C" {

JNIEXPORT jboolean JNICALL
Java_com_smartisan_container_DisplayBridge_nativeStart(
    JNIEnv* env, jclass, jstring jSockName, jint width, jint height) {
    std::lock_guard<std::mutex> life(g_lifecycle_mutex);
    if (g_running.load()) return JNI_TRUE;

    const char* sock_name = env->GetStringUTFChars(jSockName, nullptr);
    g_shm_size = sizeof(DisplayShmHeader) + static_cast<size_t>(MAX_WIDTH) * MAX_HEIGHT * 4;
    g_shm_fd = static_cast<int>(syscall(SYS_memfd_create, "smt_display_fb", 0));
    if (g_shm_fd < 0 || ftruncate(g_shm_fd, static_cast<off_t>(g_shm_size)) != 0) {
        LOGE("memfd_create/ftruncate failed");
        env->ReleaseStringUTFChars(jSockName, sock_name);
        return JNI_FALSE;
    }
    g_shm_mem = mmap(nullptr, g_shm_size, PROT_READ | PROT_WRITE, MAP_SHARED, g_shm_fd, 0);
    if (g_shm_mem == MAP_FAILED) {
        g_shm_mem = nullptr;
        close(g_shm_fd);
        g_shm_fd = -1;
        env->ReleaseStringUTFChars(jSockName, sock_name);
        return JNI_FALSE;
    }

    auto* hdr = static_cast<DisplayShmHeader*>(g_shm_mem);
    memset(hdr, 0, sizeof(*hdr));
    hdr->magic = DISPLAY_MAGIC;
    hdr->width = static_cast<uint32_t>(std::clamp<int>(width, 320, MAX_WIDTH));
    hdr->height = static_cast<uint32_t>(std::clamp<int>(height, 480, MAX_HEIGHT));
    hdr->stride = hdr->width * 4;

    g_server_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    addr.sun_path[0] = '\0';
    size_t nlen = strlen(sock_name);
    memcpy(addr.sun_path + 1, sock_name, std::min(nlen, sizeof(addr.sun_path) - 2));
    socklen_t slen = static_cast<socklen_t>(
        offsetof(struct sockaddr_un, sun_path) + 1 + std::min(nlen, sizeof(addr.sun_path) - 2));
    env->ReleaseStringUTFChars(jSockName, sock_name);

    if (g_server_fd < 0 ||
        bind(g_server_fd, reinterpret_cast<struct sockaddr*>(&addr), slen) < 0 ||
        listen(g_server_fd, 4) < 0) {
        LOGE("bind/listen display bridge socket failed");
        if (g_server_fd >= 0) close(g_server_fd);
        g_server_fd = -1;
        return JNI_FALSE;
    }

    g_running.store(true, std::memory_order_release);
    g_thread = std::thread(server_loop);
    return JNI_TRUE;
}

JNIEXPORT void JNICALL
Java_com_smartisan_container_DisplayBridge_nativeSetSurface(
    JNIEnv* env, jclass, jobject surface) {
    bool has_new_surface = false;
    {
        std::lock_guard<std::mutex> lock(g_win_mutex);
        if (g_window) {
            ANativeWindow_release(g_window);
            g_window = nullptr;
        }
        if (surface) {
            g_window = ANativeWindow_fromSurface(env, surface);
            has_new_surface = (g_window != nullptr);
        }
    }
    if (has_new_surface) {
        // Immediately repaint the last guest framebuffer on attach/reattach (after backgrounding,
        // screen off/on, rotation, or bar hide/show) so static pages never show a black frame!
        blit_to_window();
    }
}

JNIEXPORT void JNICALL
Java_com_smartisan_container_DisplayBridge_nativeResize(
    JNIEnv*, jclass, jint width, jint height) {
    if (!g_shm_mem) return;
    auto* hdr = static_cast<DisplayShmHeader*>(g_shm_mem);
    hdr->width = static_cast<uint32_t>(std::clamp<int>(width, 320, MAX_WIDTH));
    hdr->height = static_cast<uint32_t>(std::clamp<int>(height, 480, MAX_HEIGHT));
    hdr->stride = hdr->width * 4;

    std::lock_guard<std::mutex> sl(g_sock_mutex);
    if (g_client_fd >= 0) {
        InputPacket pkt{INPUT_RESIZE, static_cast<int32_t>(hdr->width),
                        static_cast<int32_t>(hdr->height), 0};
        (void)send(g_client_fd, &pkt, sizeof(pkt), MSG_DONTWAIT | MSG_NOSIGNAL);
    }
    blit_to_window();
}

JNIEXPORT void JNICALL
Java_com_smartisan_container_DisplayBridge_nativeSendInput(
    JNIEnv*, jclass, jint type, jint x, jint y, jint param) {
    std::lock_guard<std::mutex> sl(g_sock_mutex);
    if (g_client_fd >= 0) {
        InputPacket pkt{static_cast<uint32_t>(type), x, y, param};
        (void)send(g_client_fd, &pkt, sizeof(pkt), MSG_DONTWAIT | MSG_NOSIGNAL);
    }
}

JNIEXPORT jlong JNICALL
Java_com_smartisan_container_DisplayBridge_nativeGetFrameCount(JNIEnv*, jclass) {
    return static_cast<jlong>(g_nonblack_frames.load(std::memory_order_acquire));
}

JNIEXPORT void JNICALL
Java_com_smartisan_container_DisplayBridge_nativeKillProcessGroup(JNIEnv*, jclass, jint pgid) {
    if (pgid <= 1) return;
    pid_t self = getpid();
    if (pgid == self) return;  // Never signal our own host UI process!
    kill(-pgid, SIGTERM);
    usleep(50000);
    kill(-pgid, SIGKILL);
    kill(pgid, SIGKILL);
}

JNIEXPORT void JNICALL
Java_com_smartisan_container_DisplayBridge_nativeStop(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> life(g_lifecycle_mutex);
    g_running.store(false, std::memory_order_release);
    g_nonblack_frames.store(0, std::memory_order_release);
    if (g_thread.joinable()) g_thread.join();
    {
        std::lock_guard<std::mutex> sl(g_sock_mutex);
        if (g_client_fd >= 0) { close(g_client_fd); g_client_fd = -1; }
        if (g_server_fd >= 0) { close(g_server_fd); g_server_fd = -1; }
    }
    if (g_shm_mem) { munmap(g_shm_mem, g_shm_size); g_shm_mem = nullptr; }
    if (g_shm_fd >= 0) { close(g_shm_fd); g_shm_fd = -1; }
}

}  // extern "C"
