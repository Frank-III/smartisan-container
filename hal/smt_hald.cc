// smt-hald: Native Android 17 AIDL container HAL daemon for Smartisan OS.
// Runs inside smtrt and registers lightweight container implementations of
// platform/HAL Binder services (starting with apexservice, then graphics HALs).

#include "smt_allocator.h"
#include "smt_composer3.h"
#include "smt_netd.h"
#include "smt_vold.h"

#include <aidl/android/apex/BnApexService.h>
#include <aidl/android/hardware/health/BnHealth.h>
#include <aidl/android/hardware/power/BnPower.h>
#include <aidl/android/system/suspend/BnSuspendControlService.h>
#include <aidl/android/system/suspend/BnSystemSuspend.h>
#include <aidl/android/system/suspend/BnWakeLock.h>
#include <aidl/android/system/suspend/internal/BnSuspendControlServiceInternal.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <android/log.h>
#include <sys/stat.h>
#include <sys/system_properties.h>

#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <dlfcn.h>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#define LOG_TAG "smt-hald"
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace {

using ::aidl::android::apex::ApexInfo;
using ::aidl::android::apex::ApexInfoList;
using ::aidl::android::apex::ApexSessionInfo;
using ::aidl::android::apex::ApexSessionParams;
using ::aidl::android::apex::BnApexService;
using ::aidl::android::apex::CompressedApexInfoList;
using ::ndk::ScopedAStatus;

struct ApexDirSpec {
    const char* dir;
    ApexInfo::Partition partition;
};

static std::vector<ApexInfo> scan_preinstalled_apexes() {
    std::vector<ApexInfo> out;
    const ApexDirSpec specs[] = {
        {"/system/apex", ApexInfo::Partition::SYSTEM},
        {"/system_ext/apex", ApexInfo::Partition::SYSTEM_EXT},
        {"/product/apex", ApexInfo::Partition::PRODUCT},
        {"/vendor/apex", ApexInfo::Partition::VENDOR},
    };
    for (const auto& sp : specs) {
        DIR* d = opendir(sp.dir);
        if (!d) continue;
        while (struct dirent* e = readdir(d)) {
            const char* name = e->d_name;
            size_t len = strlen(name);
            if (len < 6) continue;
            bool is_apex = (len > 5 && strcmp(name + len - 5, ".apex") == 0);
            bool is_capex = (len > 6 && strcmp(name + len - 6, ".capex") == 0);
            if (!is_apex && !is_capex) continue;

            std::string mod(name, is_apex ? (len - 5) : (len - 6));
            if (mod == "com.android.art.debug") mod = "com.android.art";

            std::string full_path = std::string(sp.dir) + "/" + name;
            ApexInfo info;
            info.moduleName = mod;
            info.modulePath = full_path;
            info.preinstalledModulePath = full_path;
            info.versionCode = 1;
            info.versionName = "1.0";
            info.isFactory = true;
            info.isActive = true;
            info.hasClassPathJars = false;
            info.activeApexChanged = false;
            info.partition = sp.partition;
            out.push_back(std::move(info));
        }
        closedir(d);
    }
    ALOGI("Scanned %zu preinstalled APEX packages", out.size());
    return out;
}

static std::vector<ApexInfo> scan_active_flattened_apexes(const std::vector<ApexInfo>& zips) {
    if (!zips.empty()) return zips;
    std::vector<ApexInfo> out;
    DIR* d = opendir("/apex");
    if (!d) return out;
    while (struct dirent* e = readdir(d)) {
        const char* name = e->d_name;
        if (name[0] == '.') continue;
        if (strchr(name, '@') != nullptr) continue;  // skip versioned bind-mount aliases
        std::string apex_dir = std::string("/apex/") + name;
        struct stat st{};
        if (stat(apex_dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) continue;
        ApexInfo info;
        info.moduleName = name;
        info.modulePath = apex_dir;
        // Must start with /system/ so PackageManager's InitAppsHelper.resolveApexToScanPartition()
        // maps /apex/<moduleName> to SYSTEM_PARTITION and scans its priv-app/ & app/ APKs!
        info.preinstalledModulePath = std::string("/system/apex/") + name + ".apex";
        info.versionCode = 1;
        info.versionName = "1.0";
        info.isFactory = true;
        info.isActive = true;
        info.hasClassPathJars = false;
        info.activeApexChanged = false;
        info.partition = ApexInfo::Partition::SYSTEM;
        out.push_back(std::move(info));
    }
    closedir(d);
    ALOGI("Scanned %zu active flattened /apex packages", out.size());
    return out;
}

class SmtApexService : public BnApexService {
  public:
    SmtApexService()
        : all_zips_(scan_preinstalled_apexes()),
          active_(scan_active_flattened_apexes(all_zips_)) {}

    ScopedAStatus submitStagedSession(const ApexSessionParams&, ApexInfoList* out_packages) override {
        if (out_packages) out_packages->apexInfos.clear();
        return ScopedAStatus::ok();
    }
    ScopedAStatus markStagedSessionReady(int32_t) override { return ScopedAStatus::ok(); }
    ScopedAStatus markStagedSessionSuccessful(int32_t) override { return ScopedAStatus::ok(); }
    ScopedAStatus getSessions(std::vector<ApexSessionInfo>* ret) override {
        if (ret) ret->clear();
        return ScopedAStatus::ok();
    }
    ScopedAStatus getStagedSessionInfo(int32_t, ApexSessionInfo* ret) override {
        if (ret) *ret = ApexSessionInfo{};
        return ScopedAStatus::ok();
    }
    ScopedAStatus getStagedApexInfos(const ApexSessionParams&, std::vector<ApexInfo>* ret) override {
        if (ret) ret->clear();
        return ScopedAStatus::ok();
    }
    ScopedAStatus getActivePackages(std::vector<ApexInfo>* ret) override {
        if (ret) *ret = active_;
        return ScopedAStatus::ok();
    }
    ScopedAStatus getAllPackages(std::vector<ApexInfo>* ret) override {
        if (ret) *ret = all_zips_;
        return ScopedAStatus::ok();
    }
    ScopedAStatus abortStagedSession(int32_t) override { return ScopedAStatus::ok(); }
    ScopedAStatus revertActiveSessions() override { return ScopedAStatus::ok(); }
    ScopedAStatus snapshotCeData(int32_t, int32_t, const std::string&) override {
        return ScopedAStatus::ok();
    }
    ScopedAStatus restoreCeData(int32_t, int32_t, const std::string&) override {
        return ScopedAStatus::ok();
    }
    ScopedAStatus destroyDeSnapshots(int32_t) override { return ScopedAStatus::ok(); }
    ScopedAStatus destroyCeSnapshots(int32_t, int32_t) override { return ScopedAStatus::ok(); }
    ScopedAStatus destroyCeSnapshotsNotSpecified(int32_t, const std::vector<int32_t>&) override {
        return ScopedAStatus::ok();
    }
    ScopedAStatus unstagePackages(const std::vector<std::string>&) override {
        return ScopedAStatus::ok();
    }
    ScopedAStatus stagePackages(const std::vector<std::string>&) override {
        return ScopedAStatus::ok();
    }
    ScopedAStatus resumeRevertIfNeeded() override { return ScopedAStatus::ok(); }
    ScopedAStatus recollectPreinstalledData() override { return ScopedAStatus::ok(); }
    ScopedAStatus markBootCompleted() override { return ScopedAStatus::ok(); }
    ScopedAStatus calculateSizeForCompressedApex(const CompressedApexInfoList&,
                                                 int64_t* ret) override {
        if (ret) *ret = 0;
        return ScopedAStatus::ok();
    }
    ScopedAStatus reserveSpaceForCompressedApex(const CompressedApexInfoList&) override {
        return ScopedAStatus::ok();
    }
    ScopedAStatus installAndActivatePackage(const std::string&, bool, ApexInfo* ret) override {
        if (ret) *ret = ApexInfo{};
        return ScopedAStatus::ok();
    }

  private:
    std::vector<ApexInfo> all_zips_;
    std::vector<ApexInfo> active_;
};

class SmtPower : public ::aidl::android::hardware::power::BnPower {
  public:
    using Mode = ::aidl::android::hardware::power::Mode;
    using Boost = ::aidl::android::hardware::power::Boost;
    using SessionTag = ::aidl::android::hardware::power::SessionTag;
    using SessionConfig = ::aidl::android::hardware::power::SessionConfig;
    using ChannelConfig = ::aidl::android::hardware::power::ChannelConfig;
    using SupportInfo = ::aidl::android::hardware::power::SupportInfo;
    using CpuHeadroomParams = ::aidl::android::hardware::power::CpuHeadroomParams;
    using CpuHeadroomResult = ::aidl::android::hardware::power::CpuHeadroomResult;
    using GpuHeadroomParams = ::aidl::android::hardware::power::GpuHeadroomParams;
    using GpuHeadroomResult = ::aidl::android::hardware::power::GpuHeadroomResult;
    using CompositionData = ::aidl::android::hardware::power::CompositionData;
    using CompositionUpdate = ::aidl::android::hardware::power::CompositionUpdate;
    using IPowerHintSession = ::aidl::android::hardware::power::IPowerHintSession;

    ScopedAStatus setMode(Mode, bool) override { return ScopedAStatus::ok(); }
    ScopedAStatus isModeSupported(Mode, bool* ret) override {
        if (ret) *ret = false;
        return ScopedAStatus::ok();
    }
    ScopedAStatus setBoost(Boost, int32_t) override { return ScopedAStatus::ok(); }
    ScopedAStatus isBoostSupported(Boost, bool* ret) override {
        if (ret) *ret = false;
        return ScopedAStatus::ok();
    }
    ScopedAStatus createHintSession(int32_t, int32_t, const std::vector<int32_t>&, int64_t,
                                    std::shared_ptr<IPowerHintSession>*) override {
        return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }
    ScopedAStatus getHintSessionPreferredRate(int64_t*) override {
        return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }
    ScopedAStatus createHintSessionWithConfig(int32_t, int32_t, const std::vector<int32_t>&,
                                              int64_t, SessionTag, SessionConfig*,
                                              std::shared_ptr<IPowerHintSession>*) override {
        return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }
    ScopedAStatus getSessionChannel(int32_t, int32_t, ChannelConfig*) override {
        return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }
    ScopedAStatus closeSessionChannel(int32_t, int32_t) override { return ScopedAStatus::ok(); }
    ScopedAStatus getSupportInfo(SupportInfo* ret) override {
        if (ret) *ret = SupportInfo{};
        return ScopedAStatus::ok();
    }
    ScopedAStatus getCpuHeadroom(const CpuHeadroomParams&, CpuHeadroomResult*) override {
        return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }
    ScopedAStatus getGpuHeadroom(const GpuHeadroomParams&, GpuHeadroomResult*) override {
        return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }
    ScopedAStatus sendCompositionData(const std::vector<CompositionData>&) override {
        return ScopedAStatus::ok();
    }
    ScopedAStatus sendCompositionUpdate(const CompositionUpdate&) override {
        return ScopedAStatus::ok();
    }
};

class SmtHealth : public ::aidl::android::hardware::health::BnHealth {
  public:
    using HealthInfo = ::aidl::android::hardware::health::HealthInfo;
    using BatteryStatus = ::aidl::android::hardware::health::BatteryStatus;
    using BatteryHealth = ::aidl::android::hardware::health::BatteryHealth;
    using BatteryCapacityLevel = ::aidl::android::hardware::health::BatteryCapacityLevel;
    using BatteryChargingState = ::aidl::android::hardware::health::BatteryChargingState;
    using BatteryChargingPolicy = ::aidl::android::hardware::health::BatteryChargingPolicy;
    using BatteryHealthData = ::aidl::android::hardware::health::BatteryHealthData;
    using DiskStats = ::aidl::android::hardware::health::DiskStats;
    using StorageInfo = ::aidl::android::hardware::health::StorageInfo;
    using HingeInfo = ::aidl::android::hardware::health::HingeInfo;
    using IHealthInfoCallback = ::aidl::android::hardware::health::IHealthInfoCallback;

    static HealthInfo make_info() {
        HealthInfo hi{};
        hi.chargerAcOnline = true;
        hi.chargerUsbOnline = false;
        hi.chargerWirelessOnline = false;
        hi.chargerDockOnline = false;
        hi.maxChargingCurrentMicroamps = 2000000;
        hi.maxChargingVoltageMicrovolts = 5000000;
        hi.batteryStatus = BatteryStatus::FULL;
        hi.batteryHealth = BatteryHealth::GOOD;
        hi.batteryPresent = true;
        hi.batteryLevel = 100;
        hi.batteryVoltageMillivolts = 4200;
        hi.batteryTemperatureTenthsCelsius = 250;
        hi.batteryCurrentMicroamps = 0;
        hi.batteryCycleCount = 1;
        hi.batteryFullChargeUah = 4500000;
        hi.batteryChargeCounterUah = 4500000;
        hi.batteryTechnology = "Li-ion";
        hi.batteryCurrentAverageMicroamps = 0;
        hi.batteryCapacityLevel = BatteryCapacityLevel::FULL;
        hi.batteryChargeTimeToFullNowSeconds = 0;
        hi.batteryFullChargeDesignCapacityUah = 4500000;
        hi.chargingState = BatteryChargingState::NORMAL;
        hi.chargingPolicy = BatteryChargingPolicy::DEFAULT;
        return hi;
    }

    ScopedAStatus registerCallback(const std::shared_ptr<IHealthInfoCallback>& cb) override {
        if (cb) {
            {
                std::lock_guard<std::mutex> lk(mu_);
                cbs_.push_back(cb);
            }
            cb->healthInfoChanged(make_info());
        }
        return ScopedAStatus::ok();
    }
    ScopedAStatus unregisterCallback(const std::shared_ptr<IHealthInfoCallback>& cb) override {
        std::lock_guard<std::mutex> lk(mu_);
        for (auto it = cbs_.begin(); it != cbs_.end(); ++it) {
            if (*it == cb) {
                cbs_.erase(it);
                break;
            }
        }
        return ScopedAStatus::ok();
    }
    ScopedAStatus update() override {
        std::vector<std::shared_ptr<IHealthInfoCallback>> copy;
        {
            std::lock_guard<std::mutex> lk(mu_);
            copy = cbs_;
        }
        HealthInfo hi = make_info();
        for (auto& cb : copy) {
            if (cb) cb->healthInfoChanged(hi);
        }
        return ScopedAStatus::ok();
    }
    ScopedAStatus getChargeCounterUah(int32_t* ret) override {
        if (ret) *ret = 4500000;
        return ScopedAStatus::ok();
    }
    ScopedAStatus getCurrentNowMicroamps(int32_t* ret) override {
        if (ret) *ret = 0;
        return ScopedAStatus::ok();
    }
    ScopedAStatus getCurrentAverageMicroamps(int32_t* ret) override {
        if (ret) *ret = 0;
        return ScopedAStatus::ok();
    }
    ScopedAStatus getCapacity(int32_t* ret) override {
        if (ret) *ret = 100;
        return ScopedAStatus::ok();
    }
    ScopedAStatus getEnergyCounterNwh(int64_t* ret) override {
        if (ret) *ret = 18000000000LL;
        return ScopedAStatus::ok();
    }
    ScopedAStatus getChargeStatus(BatteryStatus* ret) override {
        if (ret) *ret = BatteryStatus::FULL;
        return ScopedAStatus::ok();
    }
    ScopedAStatus getStorageInfo(std::vector<StorageInfo>* ret) override {
        if (ret) ret->clear();
        return ScopedAStatus::ok();
    }
    ScopedAStatus getDiskStats(std::vector<DiskStats>* ret) override {
        if (ret) ret->clear();
        return ScopedAStatus::ok();
    }
    ScopedAStatus getHealthInfo(HealthInfo* ret) override {
        if (ret) *ret = make_info();
        return ScopedAStatus::ok();
    }
    ScopedAStatus setChargingPolicy(BatteryChargingPolicy) override {
        return ScopedAStatus::ok();
    }
    ScopedAStatus getChargingPolicy(BatteryChargingPolicy* ret) override {
        if (ret) *ret = BatteryChargingPolicy::DEFAULT;
        return ScopedAStatus::ok();
    }
    ScopedAStatus getBatteryHealthData(BatteryHealthData* ret) override {
        if (ret) *ret = {};
        return ScopedAStatus::ok();
    }
    ScopedAStatus getHingeInfo(std::vector<HingeInfo>* ret) override {
        if (ret) ret->clear();
        return ScopedAStatus::ok();
    }

  private:
    std::mutex mu_;
    std::vector<std::shared_ptr<IHealthInfoCallback>> cbs_;
};

class SmtWakeLock : public ::aidl::android::system::suspend::BnWakeLock {
  public:
    ScopedAStatus release() override { return ScopedAStatus::ok(); }
};

class SmtSystemSuspend : public ::aidl::android::system::suspend::BnSystemSuspend {
  public:
    ScopedAStatus acquireWakeLock(
        ::aidl::android::system::suspend::WakeLockType, const std::string&,
        std::shared_ptr<::aidl::android::system::suspend::IWakeLock>* ret) override {
        if (ret) *ret = ndk::SharedRefBase::make<SmtWakeLock>();
        return ScopedAStatus::ok();
    }
};

class SmtSuspendControl : public ::aidl::android::system::suspend::BnSuspendControlService {
  public:
    ScopedAStatus registerCallback(
        const std::shared_ptr<::aidl::android::system::suspend::ISuspendCallback>&,
        bool* ret) override {
        if (ret) *ret = true;
        return ScopedAStatus::ok();
    }
    ScopedAStatus registerWakelockCallback(
        const std::shared_ptr<::aidl::android::system::suspend::IWakelockCallback>&,
        const std::string&, bool* ret) override {
        if (ret) *ret = true;
        return ScopedAStatus::ok();
    }
};

class SmtSuspendControlInternal
    : public ::aidl::android::system::suspend::internal::BnSuspendControlServiceInternal {
  public:
    ScopedAStatus enableAutosuspend(const ::ndk::SpAIBinder&, bool* ret) override {
        if (ret) *ret = true;
        return ScopedAStatus::ok();
    }
    ScopedAStatus forceSuspend(bool* ret) override {
        if (ret) *ret = false;
        return ScopedAStatus::ok();
    }
    ScopedAStatus getWakeLockStats(
        std::vector<::aidl::android::system::suspend::internal::WakeLockInfo>* ret) override {
        if (ret) ret->clear();
        return ScopedAStatus::ok();
    }
    ScopedAStatus getWakeLockStatsFiltered(
        int32_t,
        std::vector<::aidl::android::system::suspend::internal::WakeLockInfo>* ret) override {
        if (ret) ret->clear();
        return ScopedAStatus::ok();
    }
    ScopedAStatus getWakeupStats(
        std::vector<::aidl::android::system::suspend::internal::WakeupInfo>* ret) override {
        if (ret) ret->clear();
        return ScopedAStatus::ok();
    }
    ScopedAStatus getSuspendStats(
        ::aidl::android::system::suspend::internal::SuspendInfo* ret) override {
        if (ret) *ret = {};
        return ScopedAStatus::ok();
    }
    ScopedAStatus getKernelWakelockDurationStats(
        ::aidl::android::system::suspend::internal::AggregatedKernelWakelockInfo* ret) override {
        if (ret) *ret = {};
        return ScopedAStatus::ok();
    }
};

static void* stub_on_create(void* args) { return args; }
static void stub_on_destroy(void*) {}
static binder_status_t stub_on_transact(AIBinder*, transaction_code_t, const AParcel*,
                                        AParcel* out) {
    if (out) {
        // Write EX_NONE (0) followed by zeroed default return fields so callers like
        // AudioPolicyService/CaptureStateTracker succeed once instead of retrying in a loop.
        for (int i = 0; i < 16; ++i) AParcel_writeInt32(out, 0);
    }
    return STATUS_OK;
}

static std::vector<::ndk::SpAIBinder> g_stub_binders;
static void register_fast_fail_service(const char* svc_name, const char* descriptor) {
    AIBinder_Class* cls =
        AIBinder_Class_define(descriptor, stub_on_create, stub_on_destroy, stub_on_transact);
    AIBinder* b = AIBinder_new(cls, nullptr);
    if (b) {
        if (AServiceManager_addService(b, svc_name) == STATUS_OK) {
            ALOGI("Registered fast-fail container stub %s (%s)", svc_name, descriptor);
        }
        g_stub_binders.emplace_back(b);
    }
}

}  // namespace

int main() {
    ALOGI("smt-hald starting...");
    ABinderProcess_setThreadPoolMaxThreadCount(8);
    ABinderProcess_startThreadPool();

    auto apex = ndk::SharedRefBase::make<SmtApexService>();
    binder_status_t st = AServiceManager_addService(apex->asBinder().get(), "apexservice");
    if (st != STATUS_OK) {
        ALOGE("Failed to register apexservice: %d", st);
        return 1;
    }
    ALOGI("Registered apexservice successfully!");

    auto vold = ndk::SharedRefBase::make<smt_hal::SmtVold>();
    st = AServiceManager_addService(vold->asBinder().get(), "vold");
    if (st == STATUS_OK) {
        ALOGI("Registered vold!");
    } else {
        ALOGE("Failed to register vold: %d", st);
    }

    auto storaged = ndk::SharedRefBase::make<smt_hal::SmtStoraged>();
    if (AServiceManager_addService(storaged->asBinder().get(), "storaged") == STATUS_OK) {
        ALOGI("Registered storaged!");
    }

    auto netd = ndk::SharedRefBase::make<smt_hal::SmtNetd>();
    if (AServiceManager_addService(netd->asBinder().get(), "netd") == STATUS_OK) {
        ALOGI("Registered netd!");
    }

    auto dns = ndk::SharedRefBase::make<smt_hal::SmtDnsResolver>();
    if (AServiceManager_addService(dns->asBinder().get(), "dnsresolver") == STATUS_OK) {
        ALOGI("Registered dnsresolver!");
    }

    // Register container software KeyMint/SecureClock/SharedSecret in-process (-1 permanent daemon).
    {
        void* km = dlopen("/vendor/lib64/hw/libsmt_keymint.so", RTLD_NOW);
        if (km) {
            using RegFn = int (*)();
            auto fn = reinterpret_cast<RegFn>(dlsym(km, "smt_register_keymint_services"));
            if (fn && fn() == 0) {
                ALOGI("Registered in-process KeyMint/SecureClock/SharedSecret via libsmt_keymint.so!");
            } else {
                ALOGE("libsmt_keymint.so smt_register_keymint_services failed!");
            }
        } else {
            ALOGE("dlopen(/vendor/lib64/hw/libsmt_keymint.so) failed: %s", dlerror());
        }
    }

    // Fast-fail container binder stubs so AudioService & BiometricService boot immediately.
    register_fast_fail_service("media.audio_flinger", "android.media.IAudioFlingerService");
    register_fast_fail_service("media.audio_policy", "android.media.IAudioPolicyService");
    register_fast_fail_service("android.service.gatekeeper.IGateKeeperService",
                               "android.service.gatekeeper.IGateKeeperService");

    auto power = ndk::SharedRefBase::make<SmtPower>();
    st = AServiceManager_addService(
        power->asBinder().get(), "android.hardware.power.IPower/default");
    if (st == STATUS_OK) {
        ALOGI("Registered android.hardware.power.IPower/default!");
    } else {
        ALOGE("Failed to register IPower/default: %d", st);
    }

    auto health = ndk::SharedRefBase::make<SmtHealth>();
    st = AServiceManager_addService(
        health->asBinder().get(), "android.hardware.health.IHealth/default");
    if (st == STATUS_OK) {
        ALOGI("Registered android.hardware.health.IHealth/default!");
    } else {
        ALOGE("Failed to register IHealth/default: %d", st);
    }

    auto suspend = ndk::SharedRefBase::make<SmtSystemSuspend>();
    st = AServiceManager_addService(
        suspend->asBinder().get(), "android.system.suspend.ISystemSuspend/default");
    if (st != STATUS_OK) {
        ALOGE("Failed to register ISystemSuspend/default: %d", st);
    } else {
        ALOGI("Registered android.system.suspend.ISystemSuspend/default!");
    }

    auto suspend_ctrl = ndk::SharedRefBase::make<SmtSuspendControl>();
    st = AServiceManager_addService(suspend_ctrl->asBinder().get(), "suspend_control");
    if (st == STATUS_OK) {
        ALOGI("Registered suspend_control!");
    }

    auto suspend_ctrl_int = ndk::SharedRefBase::make<SmtSuspendControlInternal>();
    st = AServiceManager_addService(suspend_ctrl_int->asBinder().get(), "suspend_control_internal");
    if (st == STATUS_OK) {
        ALOGI("Registered suspend_control_internal!");
    }

    auto allocator = ndk::SharedRefBase::make<smt_hal::SmtAllocator>();
    st = AServiceManager_addService(
        allocator->asBinder().get(), "android.hardware.graphics.allocator.IAllocator/default");
    if (st != STATUS_OK) {
        ALOGE("Failed to register IAllocator/default: %d", st);
    } else {
        ALOGI("Registered android.hardware.graphics.allocator.IAllocator/default!");
    }

    uint32_t disp_w = 1080, disp_h = 2340, disp_dpi = 400;
    char prop_buf[PROP_VALUE_MAX] = {};
    if (__system_property_get("persist.smartisan.container.display", prop_buf) > 0) {
        sscanf(prop_buf, "%ux%u", &disp_w, &disp_h);
    }
    if (__system_property_get("ro.sf.lcd_density", prop_buf) > 0) {
        int d = atoi(prop_buf);
        if (d >= 120 && d <= 640) disp_dpi = static_cast<uint32_t>(d);
    }
    auto composer = ndk::SharedRefBase::make<smt_hal::SmtComposer>(disp_w, disp_h, disp_dpi);
    st = AServiceManager_addService(
        composer->asBinder().get(), "android.hardware.graphics.composer3.IComposer/default");
    if (st != STATUS_OK) {
        ALOGE("Failed to register IComposer/default: %d", st);
    } else {
        ALOGI("Registered android.hardware.graphics.composer3.IComposer/default (%ux%u@%udpi)!",
              disp_w, disp_h, disp_dpi);
    }

    ABinderProcess_joinThreadPool();
    return 0;
}
