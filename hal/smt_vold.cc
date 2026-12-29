#include "smt_vold.h"

#include <android/log.h>
#include <cstdio>
#include <sys/stat.h>
#include <sys/statvfs.h>

#define LOG_TAG "smt-vold"
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)

namespace smt_hal {

using ::ndk::ScopedAStatus;

static void mkdir_p(const char* path) {
    char buf[512];
    snprintf(buf, sizeof(buf), "%s", path);
    for (char* p = buf + 1; *p; ++p) {
        if (*p == '/') {
            *p = '\0';
            mkdir(buf, 0775);
            *p = '/';
        }
    }
    mkdir(buf, 0775);
}

SmtVold::SmtVold() {
    unlocked_users_.insert(0);
    ensureUserDirs(0);
}

void SmtVold::ensureUserDirs(int32_t userId) {
    char p[256];
    snprintf(p, sizeof(p), "/data/user/%d", userId);
    mkdir_p(p);
    snprintf(p, sizeof(p), "/data/user_de/%d", userId);
    mkdir_p(p);
    snprintf(p, sizeof(p), "/data/system_ce/%d", userId);
    mkdir_p(p);
    snprintf(p, sizeof(p), "/data/system_de/%d", userId);
    mkdir_p(p);
    snprintf(p, sizeof(p), "/data/misc_ce/%d", userId);
    mkdir_p(p);
    snprintf(p, sizeof(p), "/data/misc_de/%d", userId);
    mkdir_p(p);
    snprintf(p, sizeof(p), "/data/media/%d", userId);
    mkdir_p(p);
    snprintf(p, sizeof(p), "/storage/emulated/%d", userId);
    mkdir_p(p);
}

void SmtVold::notifyEmulatedVolume(int32_t userId) {
    std::shared_ptr<IVoldListener> l;
    {
        std::lock_guard<std::mutex> lk(mu_);
        l = listener_;
    }
    if (!l) return;
    std::string vol = "emulated;" + std::to_string(userId);
    l->onVolumeCreated(vol, VOLUME_TYPE_EMULATED, "", "", userId);
    l->onVolumePathChanged(vol, "/storage/emulated");
    l->onVolumeInternalPathChanged(vol, "/data/media");
    l->onVolumeStateChanged(vol, VOLUME_STATE_MOUNTED, userId);
}

ScopedAStatus SmtVold::setListener(const std::shared_ptr<IVoldListener>& listener) {
    std::lock_guard<std::mutex> lk(mu_);
    listener_ = listener;
    ALOGI("StorageManagerService registered IVoldListener");
    return ScopedAStatus::ok();
}

ScopedAStatus SmtVold::abortFuse() { return ScopedAStatus::ok(); }
ScopedAStatus SmtVold::monitor() { return ScopedAStatus::ok(); }
ScopedAStatus SmtVold::reset() {
    ensureUserDirs(0);
    notifyEmulatedVolume(0);
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::shutdown() { return ScopedAStatus::ok(); }

ScopedAStatus SmtVold::onUserAdded(int32_t userId, int32_t, int32_t) {
    ensureUserDirs(userId);
    notifyEmulatedVolume(userId);
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::onUserRemoved(int32_t) { return ScopedAStatus::ok(); }
ScopedAStatus SmtVold::onUserStarted(int32_t userId) {
    ensureUserDirs(userId);
    notifyEmulatedVolume(userId);
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::onUserStopped(int32_t) { return ScopedAStatus::ok(); }
ScopedAStatus SmtVold::addAppIds(const std::vector<std::string>&, const std::vector<int32_t>&) {
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::addSandboxIds(const std::vector<int32_t>&, const std::vector<std::string>&) {
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::onSecureKeyguardStateChanged(bool) { return ScopedAStatus::ok(); }
ScopedAStatus SmtVold::partition(const std::string&, int32_t, int32_t) {
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::forgetPartition(const std::string&, const std::string&) {
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::mount(const std::string& volId, int32_t, int32_t mountUserId,
                             const std::shared_ptr<IVoldMountCallback>&) {
    std::shared_ptr<IVoldListener> l;
    {
        std::lock_guard<std::mutex> lk(mu_);
        l = listener_;
    }
    if (l) {
        l->onVolumePathChanged(volId, "/storage/emulated");
        l->onVolumeInternalPathChanged(volId, "/data/media");
        l->onVolumeStateChanged(volId, VOLUME_STATE_MOUNTED, mountUserId);
    }
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::unmount(const std::string&) { return ScopedAStatus::ok(); }
ScopedAStatus SmtVold::format(const std::string&, const std::string&) {
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::benchmark(const std::string&,
                                 const std::shared_ptr<IVoldTaskListener>& listener) {
    if (listener) {
        ::aidl::android::os::PersistableBundle b;
        listener->onFinished(0, b);
    }
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::moveStorage(const std::string&, const std::string&,
                                   const std::shared_ptr<IVoldTaskListener>& listener) {
    if (listener) {
        ::aidl::android::os::PersistableBundle b;
        listener->onFinished(0, b);
    }
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::remountUid(int32_t, int32_t) { return ScopedAStatus::ok(); }
ScopedAStatus SmtVold::remountAppStorageDirs(int32_t, int32_t, const std::vector<std::string>&) {
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::unmountAppStorageDirs(int32_t, int32_t, const std::vector<std::string>&) {
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::setupAppDir(const std::string& path, int32_t) {
    mkdir_p(path.c_str());
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::fixupAppDir(const std::string& path, int32_t) {
    mkdir_p(path.c_str());
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::ensureAppDirsCreated(const std::vector<std::string>& paths, int32_t) {
    for (const auto& p : paths) mkdir_p(p.c_str());
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::createObb(const std::string&, int32_t, std::string* ret) {
    if (ret) *ret = "";
    return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}
ScopedAStatus SmtVold::destroyObb(const std::string&) { return ScopedAStatus::ok(); }
ScopedAStatus SmtVold::fstrim(int32_t, const std::shared_ptr<IVoldTaskListener>& listener) {
    if (listener) {
        ::aidl::android::os::PersistableBundle b;
        listener->onFinished(0, b);
    }
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::runIdleMaint(bool, const std::shared_ptr<IVoldTaskListener>& listener) {
    if (listener) {
        ::aidl::android::os::PersistableBundle b;
        listener->onFinished(0, b);
    }
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::abortIdleMaint(const std::shared_ptr<IVoldTaskListener>& listener) {
    if (listener) {
        ::aidl::android::os::PersistableBundle b;
        listener->onFinished(0, b);
    }
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::getStorageLifeTime(int32_t* ret) {
    if (ret) *ret = 5;
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::setGCUrgentPace(int32_t, int32_t, float, float, int32_t, int32_t, int32_t) {
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::setMaxLockElapsedTime(int32_t) { return ScopedAStatus::ok(); }
ScopedAStatus SmtVold::refreshLatestWrite() { return ScopedAStatus::ok(); }
ScopedAStatus SmtVold::getWriteAmount(int32_t* ret) {
    if (ret) *ret = 0;
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::mountAppFuse(int32_t, int32_t, ::ndk::ScopedFileDescriptor*) {
    return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}
ScopedAStatus SmtVold::unmountAppFuse(int32_t, int32_t) { return ScopedAStatus::ok(); }
ScopedAStatus SmtVold::fbeEnable() { return ScopedAStatus::ok(); }
ScopedAStatus SmtVold::initUser0() {
    ensureUserDirs(0);
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::mountFstab(const std::string&, const std::string&, bool,
                                  const std::vector<std::string>&) {
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::encryptFstab(const std::string&, const std::string&, bool,
                                    const std::string&, bool, const std::vector<std::string>&,
                                    const std::vector<bool>&, int64_t) {
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::setStorageBindingSeed(const std::vector<uint8_t>&) {
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::createUserStorageKeys(int32_t userId, bool) {
    ensureUserDirs(userId);
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::destroyUserStorageKeys(int32_t) { return ScopedAStatus::ok(); }
ScopedAStatus SmtVold::setCeStorageProtection(int32_t, const std::vector<uint8_t>&) {
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::getUnlockedUsers(std::vector<int32_t>* ret) {
    if (ret) {
        std::lock_guard<std::mutex> lk(mu_);
        ret->assign(unlocked_users_.begin(), unlocked_users_.end());
    }
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::unlockCeStorage(int32_t userId, const std::vector<uint8_t>&) {
    ensureUserDirs(userId);
    std::lock_guard<std::mutex> lk(mu_);
    unlocked_users_.insert(userId);
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::lockCeStorage(int32_t userId) {
    std::lock_guard<std::mutex> lk(mu_);
    unlocked_users_.erase(userId);
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::prepareUserStorage(const std::optional<std::string>&, int32_t userId,
                                          int32_t) {
    ensureUserDirs(userId);
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::destroyUserStorage(const std::optional<std::string>&, int32_t, int32_t) {
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::prepareSandboxForApp(const std::string&, int32_t, const std::string&,
                                            int32_t) {
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::destroySandboxForApp(const std::string&, const std::string&, int32_t) {
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::startCheckpoint(int32_t) { return ScopedAStatus::ok(); }
ScopedAStatus SmtVold::needsCheckpoint(bool* ret) {
    if (ret) *ret = false;
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::needsRollback(bool* ret) {
    if (ret) *ret = false;
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::isCheckpointing(bool* ret) {
    if (ret) *ret = false;
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::abortChanges(const std::string&, bool) { return ScopedAStatus::ok(); }
ScopedAStatus SmtVold::commitChanges() { return ScopedAStatus::ok(); }
ScopedAStatus SmtVold::syncStorage() { return ScopedAStatus::ok(); }
ScopedAStatus SmtVold::prepareCheckpoint() { return ScopedAStatus::ok(); }
ScopedAStatus SmtVold::restoreCheckpoint(const std::string&) { return ScopedAStatus::ok(); }
ScopedAStatus SmtVold::restoreCheckpointPart(const std::string&, int32_t) {
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::markBootAttempt() { return ScopedAStatus::ok(); }
ScopedAStatus SmtVold::supportsCheckpoint(bool* ret) {
    if (ret) *ret = false;
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::supportsBlockCheckpoint(bool* ret) {
    if (ret) *ret = false;
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::supportsFileCheckpoint(bool* ret) {
    if (ret) *ret = false;
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::resetCheckpoint() { return ScopedAStatus::ok(); }
ScopedAStatus SmtVold::earlyBootEnded() { return ScopedAStatus::ok(); }
ScopedAStatus SmtVold::createStubVolume(const std::string&, const std::string&, const std::string&,
                                        const std::string&, const std::string&, int32_t,
                                        std::string* ret) {
    if (ret) *ret = "";
    return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}
ScopedAStatus SmtVold::destroyStubVolume(const std::string&) { return ScopedAStatus::ok(); }
ScopedAStatus SmtVold::openAppFuseFile(int32_t, int32_t, int32_t, int32_t,
                                       ::ndk::ScopedFileDescriptor*) {
    return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}
ScopedAStatus SmtVold::incFsEnabled(bool* ret) {
    if (ret) *ret = false;
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::mountIncFs(const std::string&, const std::string&, int32_t,
                                  const std::string&, IncFsParcel*) {
    return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}
ScopedAStatus SmtVold::unmountIncFs(const std::string&) { return ScopedAStatus::ok(); }
ScopedAStatus SmtVold::setIncFsMountOptions(const IncFsParcel&, bool, bool, const std::string&) {
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::bindMount(const std::string&, const std::string&) {
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::destroyDsuMetadataKey(const std::string&) { return ScopedAStatus::ok(); }
ScopedAStatus SmtVold::getStorageSize(int64_t* ret) {
    if (ret) {
        struct statvfs sv{};
        if (statvfs("/data", &sv) == 0 && sv.f_blocks > 0 && sv.f_frsize > 0) {
            *ret = static_cast<int64_t>(sv.f_blocks) * static_cast<int64_t>(sv.f_frsize);
        } else {
            *ret = 16LL * 1024 * 1024 * 1024;
        }
    }
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::getStorageRemainingLifetime(int32_t* ret) {
    if (ret) *ret = 95;
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::getWriteBoosterBufferSize(int32_t* ret) {
    if (ret) *ret = 0;
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::getWriteBoosterBufferAvailablePercent(int32_t* ret) {
    if (ret) *ret = 0;
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::setWriteBoosterBufferFlush(bool, bool* ret) {
    if (ret) *ret = false;
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::setWriteBoosterBufferOn(bool, bool* ret) {
    if (ret) *ret = false;
    return ScopedAStatus::ok();
}
ScopedAStatus SmtVold::getWriteBoosterLifeTimeEstimate(int32_t* ret) {
    if (ret) *ret = 0;
    return ScopedAStatus::ok();
}

}  // namespace smt_hal
