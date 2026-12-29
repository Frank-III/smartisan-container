#pragma once

#include <aidl/android/os/BnVold.h>
#include <mutex>
#include <set>

namespace smt_hal {

// Container Volume Daemon (IVold) service for unrooted Smartisan OS rootfs.
class SmtVold : public ::aidl::android::os::BnVold {
  public:
    using ScopedAStatus = ::ndk::ScopedAStatus;
    using IVoldListener = ::aidl::android::os::IVoldListener;
    using IVoldMountCallback = ::aidl::android::os::IVoldMountCallback;
    using IVoldTaskListener = ::aidl::android::os::IVoldTaskListener;
    using IncFsParcel = ::aidl::android::os::incremental::IncrementalFileSystemControlParcel;

    SmtVold();

    ScopedAStatus setListener(const std::shared_ptr<IVoldListener>& listener) override;
    ScopedAStatus abortFuse() override;
    ScopedAStatus monitor() override;
    ScopedAStatus reset() override;
    ScopedAStatus shutdown() override;
    ScopedAStatus onUserAdded(int32_t userId, int32_t userSerial,
                              int32_t sharesStorageWithUserId) override;
    ScopedAStatus onUserRemoved(int32_t userId) override;
    ScopedAStatus onUserStarted(int32_t userId) override;
    ScopedAStatus onUserStopped(int32_t userId) override;
    ScopedAStatus addAppIds(const std::vector<std::string>& packageNames,
                            const std::vector<int32_t>& appIds) override;
    ScopedAStatus addSandboxIds(const std::vector<int32_t>& appIds,
                                const std::vector<std::string>& sandboxIds) override;
    ScopedAStatus onSecureKeyguardStateChanged(bool isShowing) override;
    ScopedAStatus partition(const std::string& diskId, int32_t partitionType,
                            int32_t ratio) override;
    ScopedAStatus forgetPartition(const std::string& partGuid,
                                  const std::string& fsUuid) override;
    ScopedAStatus mount(const std::string& volId, int32_t mountFlags, int32_t mountUserId,
                        const std::shared_ptr<IVoldMountCallback>& callback) override;
    ScopedAStatus unmount(const std::string& volId) override;
    ScopedAStatus format(const std::string& volId, const std::string& fsType) override;
    ScopedAStatus benchmark(const std::string& volId,
                            const std::shared_ptr<IVoldTaskListener>& listener) override;
    ScopedAStatus moveStorage(const std::string& fromVolId, const std::string& toVolId,
                              const std::shared_ptr<IVoldTaskListener>& listener) override;
    ScopedAStatus remountUid(int32_t uid, int32_t remountMode) override;
    ScopedAStatus remountAppStorageDirs(int32_t uid, int32_t pid,
                                        const std::vector<std::string>& packageNames) override;
    ScopedAStatus unmountAppStorageDirs(int32_t uid, int32_t pid,
                                        const std::vector<std::string>& packageNames) override;
    ScopedAStatus setupAppDir(const std::string& path, int32_t appUid) override;
    ScopedAStatus fixupAppDir(const std::string& path, int32_t appUid) override;
    ScopedAStatus ensureAppDirsCreated(const std::vector<std::string>& paths,
                                       int32_t appUid) override;
    ScopedAStatus createObb(const std::string& sourcePath, int32_t ownerGid,
                            std::string* ret) override;
    ScopedAStatus destroyObb(const std::string& volId) override;
    ScopedAStatus fstrim(int32_t fstrimFlags,
                         const std::shared_ptr<IVoldTaskListener>& listener) override;
    ScopedAStatus runIdleMaint(bool needGC,
                               const std::shared_ptr<IVoldTaskListener>& listener) override;
    ScopedAStatus abortIdleMaint(const std::shared_ptr<IVoldTaskListener>& listener) override;
    ScopedAStatus getStorageLifeTime(int32_t* ret) override;
    ScopedAStatus setGCUrgentPace(int32_t, int32_t, float, float, int32_t, int32_t,
                                  int32_t) override;
    ScopedAStatus setMaxLockElapsedTime(int32_t) override;
    ScopedAStatus refreshLatestWrite() override;
    ScopedAStatus getWriteAmount(int32_t* ret) override;
    ScopedAStatus mountAppFuse(int32_t, int32_t, ::ndk::ScopedFileDescriptor* ret) override;
    ScopedAStatus unmountAppFuse(int32_t, int32_t) override;
    ScopedAStatus fbeEnable() override;
    ScopedAStatus initUser0() override;
    ScopedAStatus mountFstab(const std::string&, const std::string&, bool,
                             const std::vector<std::string>&) override;
    ScopedAStatus encryptFstab(const std::string&, const std::string&, bool, const std::string&,
                               bool, const std::vector<std::string>&, const std::vector<bool>&,
                               int64_t) override;
    ScopedAStatus setStorageBindingSeed(const std::vector<uint8_t>&) override;
    ScopedAStatus createUserStorageKeys(int32_t userId, bool ephemeral) override;
    ScopedAStatus destroyUserStorageKeys(int32_t userId) override;
    ScopedAStatus setCeStorageProtection(int32_t userId, const std::vector<uint8_t>&) override;
    ScopedAStatus getUnlockedUsers(std::vector<int32_t>* ret) override;
    ScopedAStatus unlockCeStorage(int32_t userId, const std::vector<uint8_t>&) override;
    ScopedAStatus lockCeStorage(int32_t userId) override;
    ScopedAStatus prepareUserStorage(const std::optional<std::string>& uuid, int32_t userId,
                                     int32_t storageFlags) override;
    ScopedAStatus destroyUserStorage(const std::optional<std::string>& uuid, int32_t userId,
                                     int32_t storageFlags) override;
    ScopedAStatus prepareSandboxForApp(const std::string&, int32_t, const std::string&,
                                       int32_t) override;
    ScopedAStatus destroySandboxForApp(const std::string&, const std::string&, int32_t) override;
    ScopedAStatus startCheckpoint(int32_t) override;
    ScopedAStatus needsCheckpoint(bool* ret) override;
    ScopedAStatus needsRollback(bool* ret) override;
    ScopedAStatus isCheckpointing(bool* ret) override;
    ScopedAStatus abortChanges(const std::string&, bool) override;
    ScopedAStatus commitChanges() override;
    ScopedAStatus syncStorage() override;
    ScopedAStatus prepareCheckpoint() override;
    ScopedAStatus restoreCheckpoint(const std::string&) override;
    ScopedAStatus restoreCheckpointPart(const std::string&, int32_t) override;
    ScopedAStatus markBootAttempt() override;
    ScopedAStatus supportsCheckpoint(bool* ret) override;
    ScopedAStatus supportsBlockCheckpoint(bool* ret) override;
    ScopedAStatus supportsFileCheckpoint(bool* ret) override;
    ScopedAStatus resetCheckpoint() override;
    ScopedAStatus earlyBootEnded() override;
    ScopedAStatus createStubVolume(const std::string&, const std::string&, const std::string&,
                                   const std::string&, const std::string&, int32_t,
                                   std::string* ret) override;
    ScopedAStatus destroyStubVolume(const std::string&) override;
    ScopedAStatus openAppFuseFile(int32_t, int32_t, int32_t, int32_t,
                                  ::ndk::ScopedFileDescriptor* ret) override;
    ScopedAStatus incFsEnabled(bool* ret) override;
    ScopedAStatus mountIncFs(const std::string&, const std::string&, int32_t, const std::string&,
                             IncFsParcel* ret) override;
    ScopedAStatus unmountIncFs(const std::string&) override;
    ScopedAStatus setIncFsMountOptions(const IncFsParcel&, bool, bool,
                                       const std::string&) override;
    ScopedAStatus bindMount(const std::string&, const std::string&) override;
    ScopedAStatus destroyDsuMetadataKey(const std::string&) override;
    ScopedAStatus getStorageSize(int64_t* ret) override;
    ScopedAStatus getStorageRemainingLifetime(int32_t* ret) override;
    ScopedAStatus getWriteBoosterBufferSize(int32_t* ret) override;
    ScopedAStatus getWriteBoosterBufferAvailablePercent(int32_t* ret) override;
    ScopedAStatus setWriteBoosterBufferFlush(bool, bool* ret) override;
    ScopedAStatus setWriteBoosterBufferOn(bool, bool* ret) override;
    ScopedAStatus getWriteBoosterLifeTimeEstimate(int32_t* ret) override;

  private:
    void ensureUserDirs(int32_t userId);
    void notifyEmulatedVolume(int32_t userId);

    std::mutex mu_;
    std::shared_ptr<IVoldListener> listener_;
    std::set<int32_t> unlocked_users_;
};

}  // namespace smt_hal
