/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "FmHci.h"

#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace aidl::android::hardware::broadcastradio {

class FmRadioListener {
  public:
    virtual ~FmRadioListener() = default;
    virtual void onTuneStatus(uint32_t frequencyKhz, bool stereo, bool rdsSync, int8_t rssi) = 0;
    virtual void onSearchComplete() = 0;
    virtual void onStereoStatus(bool stereo) = 0;
    virtual void onRdsLockStatus(bool locked) = 0;
    virtual void onProgramService(uint16_t pi, uint8_t pty, const std::string& ps) = 0;
    virtual void onRadioText(uint16_t pi, uint8_t pty, const std::string& rt) = 0;
    virtual void onHardwareError() = 0;
};

/*
 * Qualcomm FM (helium) receiver, driven with the same command sequence as
 * FM2's JNI/fm_helium.so, sent straight to the FM HCI.
 */
class FmRadio {
  public:
    enum class Emphasis : uint8_t { US75 = 0, EU50 = 1 };
    enum class Spacing : uint8_t { KHZ200 = 0, KHZ100 = 1, KHZ50 = 2 };
    enum class RdsStd : uint8_t { RBDS = 0, RDS = 1, NONE = 2 };

    struct Config {
        Emphasis emphasis;
        Spacing spacing;
        RdsStd rdsStd;
        uint32_t lowerLimitKhz;
        uint32_t upperLimitKhz;
    };

    explicit FmRadio(FmRadioListener* listener) : mListener(listener) {}
    ~FmRadio();

    bool enable(const Config& config);
    void disable();
    bool isEnabled() const { return mHci != nullptr; }

    bool tune(uint32_t frequencyKhz);
    bool seek(bool directionUp);
    bool cancelSearch();

  private:
    struct CommandResult {
        bool received;
        uint8_t status;
    };

    bool sendCommand(uint16_t opcode, const void* params, size_t len,
                     bool waitForComplete = false);
    void onEvent(const std::vector<uint8_t>& event);
    void onCommandResponse(uint16_t opcode, uint8_t status, bool complete);

    FmRadioListener* mListener;
    std::unique_ptr<FmHci> mHci;

    // Serializes commands; held across a send and its response.
    std::mutex mCommandMutex;

    std::mutex mResponseMutex;
    std::condition_variable mResponseCv;
    std::optional<uint16_t> mPendingOpcode;
    bool mPendingWantsComplete = false;
    std::optional<uint8_t> mResponseStatus;
};

}  // namespace aidl::android::hardware::broadcastradio
