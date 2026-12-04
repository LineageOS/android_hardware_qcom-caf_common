/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "FmHci.h"

#include <aidl/vendor/qti/hardware/fm/BnFmHciCallbacks.h>
#include <aidl/vendor/qti/hardware/fm/IFmHci.h>
#include <android-base/logging.h>
#include <android/binder_manager.h>
#include <hwbinder/ProcessState.h>
#include <vendor/qti/hardware/fm/1.0/IFmHci.h>

#include <chrono>

namespace aidl::android::hardware::broadcastradio {

namespace {

using namespace std::chrono_literals;

constexpr auto kInitTimeout = 5s;

/*
 * Shared between FmHci and the callback binders, so that late transactions
 * from the FM HAL after FmHci is gone are dropped instead of touching freed
 * memory.
 */
struct Dispatch {
    std::mutex lock;
    FmHci* hci;

    void initializationComplete(bool success) {
        std::lock_guard<std::mutex> lk(lock);
        if (hci) hci->onInitializationComplete(success);
    }

    void event(const std::vector<uint8_t>& event) {
        std::lock_guard<std::mutex> lk(lock);
        if (hci) hci->onEvent(event);
    }
};

/* ---------------------------------------------------------------------- */
/* AIDL: vendor.qti.hardware.fm.IFmHci                                     */
/* ---------------------------------------------------------------------- */

namespace aidlfm = ::aidl::vendor::qti::hardware::fm;

const std::string kAidlFmHciInstance = std::string(aidlfm::IFmHci::descriptor) + "/default";

class AidlCallbacks final : public aidlfm::BnFmHciCallbacks {
  public:
    explicit AidlCallbacks(std::shared_ptr<Dispatch> dispatch) : mDispatch(std::move(dispatch)) {}

    ::ndk::ScopedAStatus hciEventReceived(const std::vector<uint8_t>& event) override {
        mDispatch->event(event);
        return ::ndk::ScopedAStatus::ok();
    }

    ::ndk::ScopedAStatus initializationComplete(aidlfm::Status status) override {
        mDispatch->initializationComplete(status == aidlfm::Status::SUCCESS);
        return ::ndk::ScopedAStatus::ok();
    }

  private:
    std::shared_ptr<Dispatch> mDispatch;
};

class AidlFmHci final : public FmHci {
  public:
    AidlFmHci(EventCallback callback, std::shared_ptr<aidlfm::IFmHci> remote,
              std::shared_ptr<Dispatch> dispatch)
        : FmHci(std::move(callback)), mRemote(std::move(remote)), mDispatch(std::move(dispatch)) {
        mDispatch->hci = this;
    }

    ~AidlFmHci() override {
        std::lock_guard<std::mutex> lk(mDispatch->lock);
        mDispatch->hci = nullptr;
    }

    bool initialize() override {
        mDeathRecipient = ::ndk::ScopedAIBinder_DeathRecipient(
                AIBinder_DeathRecipient_new([](void*) { LOG(FATAL) << "FM HCI AIDL HAL died"; }));
        AIBinder_linkToDeath(mRemote->asBinder().get(), mDeathRecipient.get(), nullptr);

        mCallbacks = ::ndk::SharedRefBase::make<AidlCallbacks>(mDispatch);
        return check(mRemote->initialize(mCallbacks), "initialize");
    }

    bool send(const std::vector<uint8_t>& packet) override {
        return check(mRemote->sendHciCommand(packet), "sendHciCommand");
    }

    void close() override {
        check(mRemote->close(), "close");
        AIBinder_unlinkToDeath(mRemote->asBinder().get(), mDeathRecipient.get(), nullptr);
    }

  private:
    static bool check(const ::ndk::ScopedAStatus& status, const char* method) {
        if (!status.isOk()) {
            LOG(ERROR) << "IFmHci::" << method << " failed: " << status.getDescription();
            return false;
        }
        return true;
    }

    std::shared_ptr<aidlfm::IFmHci> mRemote;
    std::shared_ptr<AidlCallbacks> mCallbacks;
    ::ndk::ScopedAIBinder_DeathRecipient mDeathRecipient;
    std::shared_ptr<Dispatch> mDispatch;
};

/* ---------------------------------------------------------------------- */
/* HIDL: vendor.qti.hardware.fm@1.0::IFmHci                                */
/* ---------------------------------------------------------------------- */

namespace hidlfm = ::vendor::qti::hardware::fm::V1_0;

using ::android::sp;
using ::android::wp;
using ::android::hardware::hidl_death_recipient;
using ::android::hardware::hidl_vec;
using ::android::hardware::Return;
using ::android::hardware::Void;
using ::android::hidl::base::V1_0::IBase;

class HidlCallbacks final : public hidlfm::IFmHciCallbacks {
  public:
    explicit HidlCallbacks(std::shared_ptr<Dispatch> dispatch) : mDispatch(std::move(dispatch)) {}

    Return<void> initializationComplete(hidlfm::Status status) override {
        mDispatch->initializationComplete(status == hidlfm::Status::SUCCESS);
        return Void();
    }

    Return<void> hciEventReceived(const hidl_vec<uint8_t>& event) override {
        mDispatch->event(event);
        return Void();
    }

  private:
    std::shared_ptr<Dispatch> mDispatch;
};

class HidlDeathRecipient final : public hidl_death_recipient {
  public:
    void serviceDied(uint64_t, const wp<IBase>&) override {
        LOG(FATAL) << "FM HCI HIDL HAL died";
    }
};

class HidlFmHci final : public FmHci {
  public:
    HidlFmHci(EventCallback callback, sp<hidlfm::IFmHci> remote,
              std::shared_ptr<Dispatch> dispatch)
        : FmHci(std::move(callback)), mRemote(std::move(remote)), mDispatch(std::move(dispatch)) {
        mDispatch->hci = this;
    }

    ~HidlFmHci() override {
        std::lock_guard<std::mutex> lk(mDispatch->lock);
        mDispatch->hci = nullptr;
    }

    bool initialize() override {
        ::android::hardware::ProcessState::self()->startThreadPool();

        mDeathRecipient = new HidlDeathRecipient();
        mRemote->linkToDeath(mDeathRecipient, 0);

        mCallbacks = new HidlCallbacks(mDispatch);
        return check(mRemote->initialize(mCallbacks), "initialize");
    }

    bool send(const std::vector<uint8_t>& packet) override {
        return check(mRemote->sendHciCommand(packet), "sendHciCommand");
    }

    void close() override {
        check(mRemote->close(), "close");
        mRemote->unlinkToDeath(mDeathRecipient);
    }

  private:
    static bool check(const Return<void>& ret, const char* method) {
        if (!ret.isOk()) {
            LOG(ERROR) << "IFmHci::" << method << " failed: " << ret.description();
            return false;
        }
        return true;
    }

    sp<hidlfm::IFmHci> mRemote;
    sp<HidlCallbacks> mCallbacks;
    sp<HidlDeathRecipient> mDeathRecipient;
    std::shared_ptr<Dispatch> mDispatch;
};

}  // namespace

std::unique_ptr<FmHci> FmHci::open(EventCallback callback) {
    std::unique_ptr<FmHci> hci;
    auto dispatch = std::make_shared<Dispatch>();

    if (AServiceManager_isDeclared(kAidlFmHciInstance.c_str())) {
        auto remote = aidlfm::IFmHci::fromBinder(
                ::ndk::SpAIBinder(AServiceManager_waitForService(kAidlFmHciInstance.c_str())));
        if (remote == nullptr) {
            LOG(ERROR) << "Failed to get " << kAidlFmHciInstance;
            return nullptr;
        }
        LOG(INFO) << "Using AIDL FM HCI";
        hci = std::make_unique<AidlFmHci>(std::move(callback), std::move(remote), dispatch);
    } else {
        sp<hidlfm::IFmHci> remote = hidlfm::IFmHci::getService();
        if (remote == nullptr) {
            LOG(ERROR) << "Failed to get " << hidlfm::IFmHci::descriptor << "/default";
            return nullptr;
        }
        LOG(INFO) << "Using HIDL FM HCI";
        hci = std::make_unique<HidlFmHci>(std::move(callback), std::move(remote), dispatch);
    }

    if (!hci->initialize() || !hci->waitForInitialization()) {
        LOG(ERROR) << "Failed to initialize FM HCI";
        hci->close();
        return nullptr;
    }

    return hci;
}

bool FmHci::waitForInitialization() {
    std::unique_lock<std::mutex> lk(mInitMutex);
    if (!mInitCv.wait_for(lk, kInitTimeout, [this] { return mInitResult.has_value(); })) {
        LOG(ERROR) << "Timed out waiting for FM HCI initialization";
        return false;
    }
    return *mInitResult;
}

void FmHci::onInitializationComplete(bool success) {
    LOG(INFO) << "FM HCI initialization complete, success: " << success;
    {
        std::lock_guard<std::mutex> lk(mInitMutex);
        mInitResult = success;
    }
    mInitCv.notify_all();
}

void FmHci::onEvent(const std::vector<uint8_t>& event) {
    if (mCallback) mCallback(event);
}

}  // namespace aidl::android::hardware::broadcastradio
