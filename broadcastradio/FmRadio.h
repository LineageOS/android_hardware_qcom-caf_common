/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>

namespace aidl::android::hardware::broadcastradio {

class FmRadioListener {
  public:
    virtual ~FmRadioListener() = default;
    virtual void onTuneStatus(uint32_t frequencyKhz) = 0;
    virtual void onSignalStrength(int8_t rssi) = 0;
    virtual void onSearchComplete() = 0;
    virtual void onStereoStatus(bool stereo) = 0;
    virtual void onRdsLockStatus(bool locked) = 0;
    virtual void onProgramService(uint16_t pi, uint8_t pty, const std::string& ps) = 0;
    virtual void onRadioText(uint16_t pi, uint8_t pty, const std::string& rt) = 0;
    virtual void onHardwareError() = 0;
};

/*
 * Qualcomm FM (helium) receiver, driven through fm_helium with the same
 * sequence as FM2's JNI.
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
    bool isEnabled();

    bool tune(uint32_t frequencyKhz);
    bool seek(bool directionUp);
    bool cancelSearch();

  private:
    friend struct FmRadioCallbacks;

    enum class State { OFF, TURNING_ON, ON, TURNING_OFF };

    bool setControl(int cmd, int val);

    // fm_helium callbacks
    static void onEnabled();
    static void onDisabled();
    static void onTune(int freq);
    static void onSeekComplete(int freq);
    static void onStereo(bool stereo);
    static void onRdsAvailable(bool available);
    static void onPs(char* data);
    static void onRt(char* data);
    static void onStationParam(int val, int status);

    FmRadioListener* mListener;

    std::mutex mStateMutex;
    std::condition_variable mStateCv;
    State mState = State::OFF;
};

}  // namespace aidl::android::hardware::broadcastradio
