/*
 * Smartisan OS Container KeyMint V5 HAL service.
 * Honest software KeyMint instance (SecurityLevel::SOFTWARE) matching AOSP default
 * KeyMint service, never posing as hardware-backed TEE/attestation.
 * Compiled as libsmt_keymint.so and loaded in-process by smt-hald to save 1 permanent daemon!
 *
 * NOTE: AOSP's AndroidKeymaster / SoftKeymasterContext is single-threaded (standalone
 * keymint-service sets threadPoolMaxThreadCount=0). Because smt-hald runs an 8-thread
 * binder pool, every KeyMint / Operation / SecureClock / SharedSecret / RKP entry point
 * (including ~LockedKeyMintOperation destroying AndroidKeyMintOperation!) is serialized
 * through g_km_mtx.
 */
#define LOG_TAG "android.hardware.security.keymint-service"

#include <android-base/logging.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>

#include <AndroidKeyMintDevice.h>
#include <AndroidRemotelyProvisionedComponentDevice.h>
#include <AndroidSecureClock.h>
#include <AndroidSharedSecret.h>
#include <keymaster/soft_keymaster_logger.h>

#include <memory>
#include <mutex>
#include <string>

using aidl::android::hardware::security::keymint::AndroidKeyMintDevice;
using aidl::android::hardware::security::keymint::AndroidRemotelyProvisionedComponentDevice;
using aidl::android::hardware::security::keymint::AttestationKey;
using aidl::android::hardware::security::keymint::BeginResult;
using aidl::android::hardware::security::keymint::BnKeyMintDevice;
using aidl::android::hardware::security::keymint::BnKeyMintOperation;
using aidl::android::hardware::security::keymint::BnRemotelyProvisionedComponent;
using aidl::android::hardware::security::keymint::DeviceInfo;
using aidl::android::hardware::security::keymint::HardwareAuthToken;
using aidl::android::hardware::security::keymint::IKeyMintOperation;
using aidl::android::hardware::security::keymint::KeyCharacteristics;
using aidl::android::hardware::security::keymint::KeyCreationResult;
using aidl::android::hardware::security::keymint::KeyFormat;
using aidl::android::hardware::security::keymint::KeyMintHardwareInfo;
using aidl::android::hardware::security::keymint::KeyParameter;
using aidl::android::hardware::security::keymint::KeyPurpose;
using aidl::android::hardware::security::keymint::MacedPublicKey;
using aidl::android::hardware::security::keymint::ProtectedData;
using aidl::android::hardware::security::keymint::RpcHardwareInfo;
using aidl::android::hardware::security::keymint::SecurityLevel;
using aidl::android::hardware::security::secureclock::AndroidSecureClock;
using aidl::android::hardware::security::secureclock::BnSecureClock;
using aidl::android::hardware::security::secureclock::TimeStampToken;
using aidl::android::hardware::security::sharedsecret::AndroidSharedSecret;
using aidl::android::hardware::security::sharedsecret::BnSharedSecret;
using aidl::android::hardware::security::sharedsecret::SharedSecretParameters;
using ::ndk::ScopedAStatus;

namespace {

static std::mutex g_km_mtx;

class LockedKeyMintOperation : public BnKeyMintOperation {
  public:
    explicit LockedKeyMintOperation(std::shared_ptr<IKeyMintOperation> inner)
        : inner_(std::move(inner)) {}
    ~LockedKeyMintOperation() override {
        std::lock_guard<std::mutex> lk(g_km_mtx);
        inner_.reset();
    }
    ScopedAStatus updateAad(const std::vector<uint8_t>& input,
                            const std::optional<HardwareAuthToken>& authToken,
                            const std::optional<TimeStampToken>& timestampToken) override {
        std::lock_guard<std::mutex> lk(g_km_mtx);
        return inner_->updateAad(input, authToken, timestampToken);
    }
    ScopedAStatus update(const std::vector<uint8_t>& input,
                         const std::optional<HardwareAuthToken>& authToken,
                         const std::optional<TimeStampToken>& timestampToken,
                         std::vector<uint8_t>* output) override {
        std::lock_guard<std::mutex> lk(g_km_mtx);
        return inner_->update(input, authToken, timestampToken, output);
    }
    ScopedAStatus finish(const std::optional<std::vector<uint8_t>>& input,
                         const std::optional<std::vector<uint8_t>>& signature,
                         const std::optional<HardwareAuthToken>& authToken,
                         const std::optional<TimeStampToken>& timestampToken,
                         const std::optional<std::vector<uint8_t>>& confirmationToken,
                         std::vector<uint8_t>* output) override {
        std::lock_guard<std::mutex> lk(g_km_mtx);
        return inner_->finish(input, signature, authToken, timestampToken, confirmationToken, output);
    }
    ScopedAStatus abort() override {
        std::lock_guard<std::mutex> lk(g_km_mtx);
        return inner_->abort();
    }

  private:
    std::shared_ptr<IKeyMintOperation> inner_;
};

class LockedKeyMintDevice : public BnKeyMintDevice {
  public:
    explicit LockedKeyMintDevice(std::shared_ptr<AndroidKeyMintDevice> inner)
        : inner_(std::move(inner)) {}
    ScopedAStatus getHardwareInfo(KeyMintHardwareInfo* info) override {
        std::lock_guard<std::mutex> lk(g_km_mtx);
        return inner_->getHardwareInfo(info);
    }
    ScopedAStatus addRngEntropy(const std::vector<uint8_t>& data) override {
        std::lock_guard<std::mutex> lk(g_km_mtx);
        return inner_->addRngEntropy(data);
    }
    ScopedAStatus generateKey(const std::vector<KeyParameter>& keyParams,
                              const std::optional<AttestationKey>& attestationKey,
                              KeyCreationResult* creationResult) override {
        std::lock_guard<std::mutex> lk(g_km_mtx);
        return inner_->generateKey(keyParams, attestationKey, creationResult);
    }
    ScopedAStatus importKey(const std::vector<KeyParameter>& keyParams, KeyFormat keyFormat,
                            const std::vector<uint8_t>& keyData,
                            const std::optional<AttestationKey>& attestationKey,
                            KeyCreationResult* creationResult) override {
        std::lock_guard<std::mutex> lk(g_km_mtx);
        return inner_->importKey(keyParams, keyFormat, keyData, attestationKey, creationResult);
    }
    ScopedAStatus importWrappedKey(const std::vector<uint8_t>& wrappedKeyData,
                                   const std::vector<uint8_t>& wrappingKeyBlob,
                                   const std::vector<uint8_t>& maskingKey,
                                   const std::vector<KeyParameter>& unwrappingParams,
                                   int64_t passwordSid, int64_t biometricSid,
                                   KeyCreationResult* creationResult) override {
        std::lock_guard<std::mutex> lk(g_km_mtx);
        return inner_->importWrappedKey(wrappedKeyData, wrappingKeyBlob, maskingKey,
                                        unwrappingParams, passwordSid, biometricSid, creationResult);
    }
    ScopedAStatus upgradeKey(const std::vector<uint8_t>& keyBlobToUpgrade,
                             const std::vector<KeyParameter>& upgradeParams,
                             std::vector<uint8_t>* keyBlob) override {
        std::lock_guard<std::mutex> lk(g_km_mtx);
        return inner_->upgradeKey(keyBlobToUpgrade, upgradeParams, keyBlob);
    }
    ScopedAStatus deleteKey(const std::vector<uint8_t>& keyBlob) override {
        std::lock_guard<std::mutex> lk(g_km_mtx);
        return inner_->deleteKey(keyBlob);
    }
    ScopedAStatus deleteAllKeys() override {
        std::lock_guard<std::mutex> lk(g_km_mtx);
        return inner_->deleteAllKeys();
    }
    ScopedAStatus destroyAttestationIds() override {
        std::lock_guard<std::mutex> lk(g_km_mtx);
        return inner_->destroyAttestationIds();
    }
    ScopedAStatus begin(KeyPurpose purpose, const std::vector<uint8_t>& keyBlob,
                        const std::vector<KeyParameter>& params,
                        const std::optional<HardwareAuthToken>& authToken,
                        BeginResult* result) override {
        std::lock_guard<std::mutex> lk(g_km_mtx);
        ScopedAStatus st = inner_->begin(purpose, keyBlob, params, authToken, result);
        if (st.isOk() && result && result->operation) {
            result->operation =
                ndk::SharedRefBase::make<LockedKeyMintOperation>(std::move(result->operation));
        }
        return st;
    }
    ScopedAStatus deviceLocked(bool passwordOnly,
                               const std::optional<TimeStampToken>& timestampToken) override {
        std::lock_guard<std::mutex> lk(g_km_mtx);
        return inner_->deviceLocked(passwordOnly, timestampToken);
    }
    ScopedAStatus earlyBootEnded() override {
        std::lock_guard<std::mutex> lk(g_km_mtx);
        return inner_->earlyBootEnded();
    }
    ScopedAStatus convertStorageKeyToEphemeral(const std::vector<uint8_t>& storageKeyBlob,
                                               std::vector<uint8_t>* ephemeralKeyBlob) override {
        std::lock_guard<std::mutex> lk(g_km_mtx);
        return inner_->convertStorageKeyToEphemeral(storageKeyBlob, ephemeralKeyBlob);
    }
    ScopedAStatus getKeyCharacteristics(const std::vector<uint8_t>& keyBlob,
                                        const std::vector<uint8_t>& appId,
                                        const std::vector<uint8_t>& appData,
                                        std::vector<KeyCharacteristics>* keyCharacteristics) override {
        std::lock_guard<std::mutex> lk(g_km_mtx);
        return inner_->getKeyCharacteristics(keyBlob, appId, appData, keyCharacteristics);
    }
    ScopedAStatus getRootOfTrustChallenge(std::array<uint8_t, 16>* challenge) override {
        std::lock_guard<std::mutex> lk(g_km_mtx);
        return inner_->getRootOfTrustChallenge(challenge);
    }
    ScopedAStatus getRootOfTrust(const std::array<uint8_t, 16>& challenge,
                                 std::vector<uint8_t>* rootOfTrust) override {
        std::lock_guard<std::mutex> lk(g_km_mtx);
        return inner_->getRootOfTrust(challenge, rootOfTrust);
    }
    ScopedAStatus sendRootOfTrust(const std::vector<uint8_t>& rootOfTrust) override {
        std::lock_guard<std::mutex> lk(g_km_mtx);
        return inner_->sendRootOfTrust(rootOfTrust);
    }
    ScopedAStatus setAdditionalAttestationInfo(
        const std::vector<KeyParameter>& additionalAttestationInfo) override {
        std::lock_guard<std::mutex> lk(g_km_mtx);
        return inner_->setAdditionalAttestationInfo(additionalAttestationInfo);
    }

  private:
    std::shared_ptr<AndroidKeyMintDevice> inner_;
};

class LockedSecureClock : public BnSecureClock {
  public:
    explicit LockedSecureClock(std::shared_ptr<AndroidSecureClock> inner)
        : inner_(std::move(inner)) {}
    ScopedAStatus generateTimeStamp(int64_t challenge, TimeStampToken* token) override {
        std::lock_guard<std::mutex> lk(g_km_mtx);
        return inner_->generateTimeStamp(challenge, token);
    }

  private:
    std::shared_ptr<AndroidSecureClock> inner_;
};

class LockedSharedSecret : public BnSharedSecret {
  public:
    explicit LockedSharedSecret(std::shared_ptr<AndroidSharedSecret> inner)
        : inner_(std::move(inner)) {}
    ScopedAStatus getSharedSecretParameters(SharedSecretParameters* params) override {
        std::lock_guard<std::mutex> lk(g_km_mtx);
        return inner_->getSharedSecretParameters(params);
    }
    ScopedAStatus computeSharedSecret(const std::vector<SharedSecretParameters>& params,
                                      std::vector<uint8_t>* sharingCheck) override {
        std::lock_guard<std::mutex> lk(g_km_mtx);
        return inner_->computeSharedSecret(params, sharingCheck);
    }

  private:
    std::shared_ptr<AndroidSharedSecret> inner_;
};

class LockedRkp : public BnRemotelyProvisionedComponent {
  public:
    explicit LockedRkp(std::shared_ptr<AndroidRemotelyProvisionedComponentDevice> inner)
        : inner_(std::move(inner)) {}
    ScopedAStatus getHardwareInfo(RpcHardwareInfo* info) override {
        std::lock_guard<std::mutex> lk(g_km_mtx);
        return inner_->getHardwareInfo(info);
    }
    ScopedAStatus generateEcdsaP256KeyPair(bool testMode, MacedPublicKey* macedPublicKey,
                                           std::vector<uint8_t>* privateKeyHandle) override {
        std::lock_guard<std::mutex> lk(g_km_mtx);
        return inner_->generateEcdsaP256KeyPair(testMode, macedPublicKey, privateKeyHandle);
    }
    ScopedAStatus generateCertificateRequest(bool testMode,
                                             const std::vector<MacedPublicKey>& keysToSign,
                                             const std::vector<uint8_t>& endpointEncCertChain,
                                             const std::vector<uint8_t>& challenge,
                                             DeviceInfo* deviceInfo, ProtectedData* protectedData,
                                             std::vector<uint8_t>* keysToSignMac) override {
        std::lock_guard<std::mutex> lk(g_km_mtx);
        return inner_->generateCertificateRequest(testMode, keysToSign, endpointEncCertChain,
                                                  challenge, deviceInfo, protectedData,
                                                  keysToSignMac);
    }
    ScopedAStatus generateCertificateRequestV2(const std::vector<MacedPublicKey>& keysToSign,
                                               const std::vector<uint8_t>& challenge,
                                               std::vector<uint8_t>* csr) override {
        std::lock_guard<std::mutex> lk(g_km_mtx);
        return inner_->generateCertificateRequestV2(keysToSign, challenge, csr);
    }

  private:
    std::shared_ptr<AndroidRemotelyProvisionedComponentDevice> inner_;
};

static std::shared_ptr<AndroidKeyMintDevice> g_rawKeyMint;
static std::shared_ptr<LockedKeyMintDevice> g_keyMint;
static std::shared_ptr<LockedSecureClock> g_secureClock;
static std::shared_ptr<LockedSharedSecret> g_sharedSecret;
static std::shared_ptr<LockedRkp> g_rkp;

template <typename T>
void registerService(const std::shared_ptr<T>& ser) {
    auto instanceName = std::string(T::descriptor) + "/default";
    LOG(INFO) << "adding keymint service instance: " << instanceName;
    binder_status_t status =
            AServiceManager_addService(ser->asBinder().get(), instanceName.c_str());
    CHECK_EQ(status, STATUS_OK);
}

}  // namespace

extern "C" int smt_register_keymint_services() {
    static keymaster::SoftKeymasterLogger km_logger;
    g_rawKeyMint = ndk::SharedRefBase::make<AndroidKeyMintDevice>(SecurityLevel::SOFTWARE);
    g_keyMint = ndk::SharedRefBase::make<LockedKeyMintDevice>(g_rawKeyMint);
    g_secureClock = ndk::SharedRefBase::make<LockedSecureClock>(
            ndk::SharedRefBase::make<AndroidSecureClock>(g_rawKeyMint));
    g_sharedSecret = ndk::SharedRefBase::make<LockedSharedSecret>(
            ndk::SharedRefBase::make<AndroidSharedSecret>(g_rawKeyMint));
    g_rkp = ndk::SharedRefBase::make<LockedRkp>(
            ndk::SharedRefBase::make<AndroidRemotelyProvisionedComponentDevice>(g_rawKeyMint));
    registerService(g_keyMint);
    registerService(g_secureClock);
    registerService(g_sharedSecret);
    registerService(g_rkp);
    LOG(INFO) << "all 4 mutex-serialized software KeyMint services registered in-process in smt-hald";
    return 0;
}

#ifndef SMT_KEYMINT_AS_LIBRARY
int main() {
    ABinderProcess_setThreadPoolMaxThreadCount(0);
    smt_register_keymint_services();
    ABinderProcess_joinThreadPool();
    return EXIT_FAILURE;
}
#endif
