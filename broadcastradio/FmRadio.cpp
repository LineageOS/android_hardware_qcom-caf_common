/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "FmRadio.h"

#include <android-base/logging.h>

#include <atomic>
#include <chrono>

extern "C" {
#include "radio-helium-commands.h"
#include "radio-helium.h"

extern const struct fm_interface_t FM_HELIUM_LIB_INTERFACE;
}

namespace aidl::android::hardware::broadcastradio {

namespace {

using namespace std::chrono_literals;

constexpr auto kEnableTimeout = 3s;
constexpr auto kDisableTimeout = 5s;

/* RDS group processing: FM_RX_RDS_GRP_{RT,PS,PS_SIMPLE}_EBL */
constexpr int kRdsGroups = 0x01 | 0x02 | 0x04;

/* fm_helium RDS callback layout */
constexpr size_t kRdsLength = 0;
constexpr size_t kRdsPty = 1;
constexpr size_t kRdsPiLsb = 2;
constexpr size_t kRdsPiMsb = 3;
constexpr size_t kRdsTextOffset = 5;
constexpr size_t kRdsPsLength = 8;

std::atomic<FmRadio*> sInstance = nullptr;

std::string trimRds(std::string s) {
    auto end = s.find_last_not_of(std::string(" \0", 2));
    return end == std::string::npos ? std::string() : s.substr(0, end + 1);
}

}  // namespace

struct FmRadioCallbacks {
    static const fm_hal_callbacks_t* get();
};

const fm_hal_callbacks_t* FmRadioCallbacks::get() {
    static const fm_hal_callbacks_t cb = [] {
        fm_hal_callbacks_t c = {};
        c.size = sizeof(c);
        c.enabled_cb = FmRadio::onEnabled;
        c.tune_cb = FmRadio::onTune;
        c.seek_cmpl_cb = FmRadio::onSeekComplete;
        c.scan_next_cb = [] {};
        c.srch_list_cb = [](uint16_t*) {};
        c.stereo_status_cb = FmRadio::onStereo;
        c.rds_avail_status_cb = FmRadio::onRdsAvailable;
        c.af_list_update_cb = [](uint16_t*) {};
        c.rt_update_cb = FmRadio::onRt;
        c.ps_update_cb = FmRadio::onPs;
        c.oda_update_cb = [] {};
        c.rt_plus_update_cb = [](char*) {};
        c.ert_update_cb = [](char*) {};
        c.disabled_cb = FmRadio::onDisabled;
        c.rds_grp_cntrs_rsp_cb = [](char*) {};
        c.rds_grp_cntrs_ext_rsp_cb = [](char*) {};
        c.fm_peek_rsp_cb = [](char*) {};
        c.fm_ssbi_peek_rsp_cb = [](char*) {};
        c.fm_agc_gain_rsp_cb = [](char*) {};
        c.fm_ch_det_th_rsp_cb = [](char*) {};
        c.ext_country_code_cb = [](char*) {};
        c.thread_evt_cb = [](unsigned int) {};
        c.fm_get_sig_thres_cb = [](int, int) {};
        c.fm_get_ch_det_thr_cb = [](int, int) {};
        c.fm_def_data_read_cb = [](int, int) {};
        c.fm_get_blend_cb = [](int, int) {};
        c.fm_set_ch_det_thr_cb = [](int) {};
        c.fm_def_data_write_cb = [](int) {};
        c.fm_set_blend_cb = [](int) {};
        c.fm_get_station_param_cb = FmRadio::onStationParam;
        c.fm_get_station_debug_param_cb = [](int, int) {};
        c.enable_slimbus_cb = [](int) {};
        c.enable_softmute_cb = [](int) {};
        return c;
    }();
    return &cb;
}

FmRadio::~FmRadio() {
    disable();
    FmRadio* self = this;
    sInstance.compare_exchange_strong(self, nullptr);
}

bool FmRadio::enable(const Config& config) {
    {
        std::lock_guard<std::mutex> lk(mStateMutex);
        if (mState == State::ON) return true;
        if (mState != State::OFF) return false;
        mState = State::TURNING_ON;
    }

    sInstance = this;

    if (FM_HELIUM_LIB_INTERFACE.hal_init(FmRadioCallbacks::get()) != 0) {
        LOG(ERROR) << "Failed to initialize fm_helium";
        std::lock_guard<std::mutex> lk(mStateMutex);
        mState = State::OFF;
        return false;
    }

    // FMRadioService enables the slimbus data port before turning FM on
    if (!setControl(HCI_FM_HELIUM_AUDIO, 1)) {
        LOG(WARNING) << "Failed to enable slimbus data port";
    }

    bool enabled = setControl(HCI_FM_HELIUM_STATE, FM_RECV);
    if (enabled) {
        std::unique_lock<std::mutex> lk(mStateMutex);
        enabled = mStateCv.wait_for(lk, kEnableTimeout, [this] { return mState != State::TURNING_ON; }) &&
                  mState == State::ON;
    }
    if (!enabled) {
        LOG(ERROR) << "Failed to enable FM receiver";
        {
            std::lock_guard<std::mutex> lk(mStateMutex);
            if (mState == State::TURNING_ON) mState = State::ON;
        }
        disable();
        return false;
    }

    // FmRxControls.fmOn(): enable soft mute
    if (!setControl(HCI_FM_HELIUM_SOFT_MUTE, 1)) {
        LOG(WARNING) << "Failed to enable soft mute";
    }

    // FmConfig.fmConfigure()
    if (!setControl(HCI_FM_HELIUM_LOWER_BAND, config.lowerLimitKhz) ||
        !setControl(HCI_FM_HELIUM_UPPER_BAND, config.upperLimitKhz) ||
        !setControl(HCI_FM_HELIUM_EMPHASIS, static_cast<int>(config.emphasis)) ||
        !setControl(HCI_FM_HELIUM_SPACING, static_cast<int>(config.spacing)) ||
        !setControl(HCI_FM_HELIUM_RDS_STD, static_cast<int>(config.rdsStd))) {
        LOG(ERROR) << "Failed to configure FM receiver";
        disable();
        return false;
    }

    // Plain seek, no dwell
    setControl(HCI_FM_HELIUM_SRCHMODE, 0);
    setControl(HCI_FM_HELIUM_SCANDWELL, 0);

    // FmReceiver.registerRdsGroupProcessing()
    if (config.rdsStd != RdsStd::NONE && !setControl(HCI_FM_HELIUM_RDSGROUP_PROC, kRdsGroups)) {
        LOG(WARNING) << "Failed to enable RDS group processing";
    }

    LOG(INFO) << "FM receiver enabled";
    return true;
}

void FmRadio::disable() {
    {
        std::lock_guard<std::mutex> lk(mStateMutex);
        if (mState == State::OFF) return;
        mState = State::TURNING_OFF;
    }

    if (!setControl(HCI_FM_HELIUM_STATE, FM_OFF)) {
        LOG(WARNING) << "Failed to disable FM receiver";
    }

    std::unique_lock<std::mutex> lk(mStateMutex);
    if (!mStateCv.wait_for(lk, kDisableTimeout, [this] { return mState == State::OFF; })) {
        LOG(ERROR) << "Timed out waiting for FM receiver to turn off";
        mState = State::OFF;
    }
    LOG(INFO) << "FM receiver disabled";
}

bool FmRadio::isEnabled() {
    std::lock_guard<std::mutex> lk(mStateMutex);
    return mState == State::ON;
}

bool FmRadio::tune(uint32_t frequencyKhz) {
    return setControl(HCI_FM_HELIUM_FREQ, frequencyKhz);
}

bool FmRadio::seek(bool directionUp) {
    return setControl(HCI_FM_HELIUM_SEEK, directionUp ? 1 : 0);
}

bool FmRadio::cancelSearch() {
    return setControl(HCI_FM_HELIUM_SRCHON, 0);
}

bool FmRadio::setControl(int cmd, int val) {
    int ret = FM_HELIUM_LIB_INTERFACE.set_fm_ctrl(cmd, val);
    if (ret < 0) {
        LOG(ERROR) << "set_fm_ctrl(0x" << std::hex << cmd << ", " << std::dec << val
                   << ") failed: " << ret;
        return false;
    }
    return true;
}

void FmRadio::onEnabled() {
    FmRadio* self = sInstance;
    if (!self) return;
    {
        std::lock_guard<std::mutex> lk(self->mStateMutex);
        if (self->mState == State::TURNING_ON) self->mState = State::ON;
    }
    self->mStateCv.notify_all();
}

// Called with fm_helium's HAL lock held: must not call back into it.
void FmRadio::onDisabled() {
    FmRadio* self = sInstance;
    if (!self) return;
    bool unexpected;
    {
        std::lock_guard<std::mutex> lk(self->mStateMutex);
        unexpected = self->mState != State::TURNING_OFF;
        self->mState = State::OFF;
    }
    self->mStateCv.notify_all();

    if (unexpected) {
        LOG(ERROR) << "FM receiver turned off unexpectedly";
        self->mListener->onHardwareError();
    }
}

void FmRadio::onTune(int freq) {
    FmRadio* self = sInstance;
    if (!self) return;
    self->mListener->onTuneStatus(freq);

    int unused;
    FM_HELIUM_LIB_INTERFACE.get_fm_ctrl(HCI_FM_HELIUM_RMSSI, &unused);
}

void FmRadio::onSeekComplete(int /* freq */) {
    if (FmRadio* self = sInstance) self->mListener->onSearchComplete();
}

void FmRadio::onStereo(bool stereo) {
    if (FmRadio* self = sInstance) self->mListener->onStereoStatus(stereo);
}

void FmRadio::onRdsAvailable(bool available) {
    if (FmRadio* self = sInstance) self->mListener->onRdsLockStatus(available);
}

void FmRadio::onPs(char* data) {
    FmRadio* self = sInstance;
    if (!self || !data) return;
    auto p = reinterpret_cast<const uint8_t*>(data);
    if (p[kRdsLength] == 0) return;
    std::string ps(reinterpret_cast<const char*>(&p[kRdsTextOffset]), kRdsPsLength);
    self->mListener->onProgramService((p[kRdsPiMsb] << 8) | p[kRdsPiLsb], p[kRdsPty] & 0x1f,
                                      trimRds(ps));
}

void FmRadio::onRt(char* data) {
    FmRadio* self = sInstance;
    if (!self || !data) return;
    auto p = reinterpret_cast<const uint8_t*>(data);
    if (p[kRdsLength] == 0) return;
    std::string rt(reinterpret_cast<const char*>(&p[kRdsTextOffset]), p[kRdsLength]);
    self->mListener->onRadioText((p[kRdsPiMsb] << 8) | p[kRdsPiLsb], p[kRdsPty] & 0x1f,
                                 trimRds(rt));
}

void FmRadio::onStationParam(int val, int status) {
    FmRadio* self = sInstance;
    if (!self || status != 0) return;
    self->mListener->onSignalStrength(static_cast<int8_t>(val));
}

}  // namespace aidl::android::hardware::broadcastradio
