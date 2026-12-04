/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "FmRadio.h"

#include <aidl/android/hardware/broadcastradio/AmFmRegionConfig.h>
#include <aidl/android/hardware/broadcastradio/BnBroadcastRadio.h>
#include <aidl/android/hardware/broadcastradio/ITunerCallback.h>
#include <aidl/android/hardware/broadcastradio/ProgramInfo.h>
#include <aidl/android/hardware/broadcastradio/Properties.h>

#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace aidl::android::hardware::broadcastradio {

class BroadcastRadio final : public BnBroadcastRadio, private FmRadioListener {
  public:
    BroadcastRadio();
    ~BroadcastRadio() override;

    ndk::ScopedAStatus getAmFmRegionConfig(bool full, AmFmRegionConfig* returnConfigs) override;
    ndk::ScopedAStatus getDabRegionConfig(std::vector<DabTableEntry>* returnConfigs) override;
    ndk::ScopedAStatus getImage(int32_t id, std::vector<uint8_t>* returnImage) override;
    ndk::ScopedAStatus getProperties(Properties* returnProperties) override;

    ndk::ScopedAStatus setTunerCallback(const std::shared_ptr<ITunerCallback>& callback) override;
    ndk::ScopedAStatus unsetTunerCallback() override;
    ndk::ScopedAStatus tune(const ProgramSelector& program) override;
    ndk::ScopedAStatus seek(bool directionUp, bool skipSubChannel) override;
    ndk::ScopedAStatus step(bool directionUp) override;
    ndk::ScopedAStatus cancel() override;
    ndk::ScopedAStatus startProgramListUpdates(const ProgramFilter& filter) override;
    ndk::ScopedAStatus stopProgramListUpdates() override;
    ndk::ScopedAStatus isConfigFlagSet(ConfigFlag flag, bool* returnIsSet) override;
    ndk::ScopedAStatus setConfigFlag(ConfigFlag flag, bool value) override;
    ndk::ScopedAStatus setParameters(const std::vector<VendorKeyValue>& parameters,
                                     std::vector<VendorKeyValue>* returnParameters) override;
    ndk::ScopedAStatus getParameters(const std::vector<std::string>& keys,
                                     std::vector<VendorKeyValue>* returnParameters) override;
    ndk::ScopedAStatus registerAnnouncementListener(
            const std::shared_ptr<IAnnouncementListener>& listener,
            const std::vector<AnnouncementType>& enabled,
            std::shared_ptr<ICloseHandle>* returnCloseHandle) override;
    binder_status_t dump(int fd, const char** args, uint32_t numArgs) override;

  private:
    struct Region {
        FmRadio::Config config;
        AmFmRegionConfig regionConfig;
    };

    // FmRadioListener, called from fm_helium event threads
    void onTuneStatus(uint32_t frequencyKhz) override;
    void onSignalStrength(int8_t rssi) override;
    void onSearchComplete() override;
    void onStereoStatus(bool stereo) override;
    void onRdsLockStatus(bool locked) override;
    void onProgramService(uint16_t pi, uint8_t pty, const std::string& ps) override;
    void onRadioText(uint16_t pi, uint8_t pty, const std::string& rt) override;
    void onHardwareError() override;

    static void onCallbackDied(void* cookie);

    ndk::ScopedAStatus tuneInternal(uint32_t frequencyKhz, const ProgramSelector& selector);
    void resetStationLocked();
    void updateRdsLocked(uint16_t pi, uint8_t pty);
    ProgramInfo buildProgramInfoLocked() const;
    void notifyProgramInfo(std::unique_lock<std::mutex>& lk);

    const Region mRegion;
    const Properties mProperties;

    // Serializes radio operations. Never held by fm_helium event handlers.
    std::mutex mOperationMutex;

    // Guards the state below. Never held while sending commands to the radio.
    std::mutex mMutex;
    std::shared_ptr<ITunerCallback> mCallback;
    ndk::ScopedAIBinder_DeathRecipient mCallbackDeathRecipient;
    std::optional<ProgramSelector> mPendingTune;
    bool mSeeking = false;
    bool mTuned = false;
    uint32_t mFrequencyKhz = 0;
    bool mStereo = false;
    bool mRdsSync = false;
    int8_t mRssi = 0;
    std::optional<uint16_t> mPi;
    uint8_t mPty = 0;
    std::string mPs;
    std::string mRt;

    // Last, so it is torn down before the state its listener callbacks touch.
    FmRadio mRadio{this};
};

}  // namespace aidl::android::hardware::broadcastradio
