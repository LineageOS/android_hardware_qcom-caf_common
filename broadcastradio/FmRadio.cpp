/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "FmRadio.h"

#include <android-base/logging.h>

#include <algorithm>
#include <chrono>
#include <cstring>

namespace aidl::android::hardware::broadcastradio {

namespace {

using namespace std::chrono_literals;

constexpr auto kCommandTimeout = 3s;

/* Opcode OGF */
constexpr uint16_t kOgfRecvCtrl = 0x13;
constexpr uint16_t kOgfCommonCtrl = 0x15;
constexpr uint16_t kOgfDiagnostic = 0x3f;

constexpr uint16_t opcodePack(uint16_t ogf, uint16_t ocf) {
    return (ocf & 0x03ff) | (ogf << 10);
}

/* Commands */
constexpr uint16_t kCmdEnableRecv = opcodePack(kOgfRecvCtrl, 0x01);
constexpr uint16_t kCmdDisableRecv = opcodePack(kOgfRecvCtrl, 0x02);
constexpr uint16_t kCmdSetRecvConf = opcodePack(kOgfRecvCtrl, 0x04);
constexpr uint16_t kCmdSetMuteMode = opcodePack(kOgfRecvCtrl, 0x05);
constexpr uint16_t kCmdSearchStations = opcodePack(kOgfRecvCtrl, 0x0e);
constexpr uint16_t kCmdCancelSearch = opcodePack(kOgfRecvCtrl, 0x11);
constexpr uint16_t kCmdRdsGrpProcess = opcodePack(kOgfRecvCtrl, 0x13);
constexpr uint16_t kCmdTuneStation = opcodePack(kOgfCommonCtrl, 0x01);
constexpr uint16_t kCmdEnableSlimbus = opcodePack(kOgfDiagnostic, 0x0e);

/* Events */
constexpr uint8_t kEvTuneStatus = 0x01;
constexpr uint8_t kEvRdsLockStatus = 0x02;
constexpr uint8_t kEvStereoStatus = 0x03;
constexpr uint8_t kEvProgramService = 0x09;
constexpr uint8_t kEvRadioText = 0x0a;
constexpr uint8_t kEvCmdComplete = 0x0f;
constexpr uint8_t kEvCmdStatus = 0x10;
constexpr uint8_t kEvSearchComplete = 0x12;
constexpr uint8_t kEvSearchRdsComplete = 0x13;
constexpr uint8_t kEvHwError = 0x1a;

constexpr uint8_t kStatusSuccess = 0;

/* Search */
constexpr uint8_t kSearchModeSeek = 0;
constexpr uint8_t kSearchDirUp = 0;
constexpr uint8_t kSearchDirDown = 1;

/* RDS group processing: FM_RX_RDS_GRP_{RT,PS,PS_SIMPLE}_EBL */
constexpr uint32_t kRdsGroups = 0x01 | 0x02 | 0x04;

/* RDS event layout */
constexpr size_t kRdsPiLsb = 0;
constexpr size_t kRdsPiMsb = 1;
constexpr size_t kRdsPty = 2;
constexpr size_t kRdsTextOffset = 5;
constexpr size_t kRdsPsCount = 7;
constexpr size_t kRdsPsOffset = 8;
constexpr size_t kRdsPsLength = 8;
constexpr size_t kRdsRtMaxLength = 64;
constexpr uint8_t kRdsRtTerminator = 0x0d;

struct __attribute__((packed)) RecvConf {
    uint8_t emphasis;
    uint8_t chSpacing;
    uint8_t rdsStd;
    uint8_t hlsi;
    int32_t bandLowLimit;
    int32_t bandHighLimit;
};

struct __attribute__((packed)) MuteMode {
    uint8_t hardMute;
    uint8_t softMute;
};

struct __attribute__((packed)) SearchStation {
    uint8_t mode;
    uint8_t scanTime;
    uint8_t dir;
};

uint16_t readLe16(const uint8_t* p) {
    return p[0] | (p[1] << 8);
}

uint32_t readLe32(const uint8_t* p) {
    return p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

std::string trimRds(std::string s) {
    auto end = s.find_last_not_of(std::string(" \0", 2));
    return end == std::string::npos ? std::string() : s.substr(0, end + 1);
}

}  // namespace

FmRadio::~FmRadio() {
    disable();
}

bool FmRadio::enable(const Config& config) {
    if (mHci) return true;

    mHci = FmHci::open([this](const std::vector<uint8_t>& event) { onEvent(event); });
    if (!mHci) return false;

    // FMRadioService enables the slimbus data port before turning FM on
    uint8_t slimbus = 1;
    if (!sendCommand(kCmdEnableSlimbus, &slimbus, sizeof(slimbus), true)) {
        LOG(WARNING) << "Failed to enable slimbus data port";
    }

    if (!sendCommand(kCmdEnableRecv, nullptr, 0, true)) {
        LOG(ERROR) << "Failed to enable FM receiver";
        mHci->close();
        mHci.reset();
        return false;
    }

    // FmRxControls.fmOn(): enable soft mute
    MuteMode mute = {.hardMute = 0, .softMute = 1};
    if (!sendCommand(kCmdSetMuteMode, &mute, sizeof(mute))) {
        LOG(WARNING) << "Failed to enable soft mute";
    }

    // FmConfig.fmConfigure()
    RecvConf conf = {
            .emphasis = static_cast<uint8_t>(config.emphasis),
            .chSpacing = static_cast<uint8_t>(config.spacing),
            .rdsStd = static_cast<uint8_t>(config.rdsStd),
            .hlsi = 0,
            .bandLowLimit = static_cast<int32_t>(config.lowerLimitKhz),
            .bandHighLimit = static_cast<int32_t>(config.upperLimitKhz),
    };
    if (!sendCommand(kCmdSetRecvConf, &conf, sizeof(conf))) {
        LOG(ERROR) << "Failed to configure FM receiver";
        disable();
        return false;
    }

    // FmReceiver.registerRdsGroupProcessing()
    if (config.rdsStd != RdsStd::NONE) {
        uint32_t groups = kRdsGroups;
        if (!sendCommand(kCmdRdsGrpProcess, &groups, sizeof(groups))) {
            LOG(WARNING) << "Failed to enable RDS group processing";
        }
    }

    LOG(INFO) << "FM receiver enabled";
    return true;
}

void FmRadio::disable() {
    if (!mHci) return;

    if (!sendCommand(kCmdDisableRecv, nullptr, 0, true)) {
        LOG(WARNING) << "Failed to disable FM receiver";
    }

    mHci->close();
    mHci.reset();
    LOG(INFO) << "FM receiver disabled";
}

bool FmRadio::tune(uint32_t frequencyKhz) {
    int32_t freq = static_cast<int32_t>(frequencyKhz);
    return sendCommand(kCmdTuneStation, &freq, sizeof(freq));
}

bool FmRadio::seek(bool directionUp) {
    SearchStation search = {
            .mode = kSearchModeSeek,
            .scanTime = 0,
            .dir = directionUp ? kSearchDirUp : kSearchDirDown,
    };
    return sendCommand(kCmdSearchStations, &search, sizeof(search));
}

bool FmRadio::cancelSearch() {
    return sendCommand(kCmdCancelSearch, nullptr, 0);
}

bool FmRadio::sendCommand(uint16_t opcode, const void* params, size_t len, bool waitForComplete) {
    std::lock_guard<std::mutex> cmdLock(mCommandMutex);

    if (!mHci) return false;

    std::vector<uint8_t> packet(3 + len);
    packet[0] = opcode & 0xff;
    packet[1] = opcode >> 8;
    packet[2] = len;
    if (len) memcpy(&packet[3], params, len);

    {
        std::lock_guard<std::mutex> lk(mResponseMutex);
        mPendingOpcode = opcode;
        mPendingWantsComplete = waitForComplete;
        mResponseStatus.reset();
    }

    bool ok = mHci->send(packet);

    std::unique_lock<std::mutex> lk(mResponseMutex);
    if (ok && !mResponseCv.wait_for(lk, kCommandTimeout,
                                    [this] { return mResponseStatus.has_value(); })) {
        LOG(ERROR) << "Timed out waiting for response to opcode 0x" << std::hex << opcode;
        ok = false;
    }
    if (ok && *mResponseStatus != kStatusSuccess) {
        LOG(ERROR) << "Opcode 0x" << std::hex << opcode << " failed with status 0x"
                   << static_cast<int>(*mResponseStatus);
        ok = false;
    }
    mPendingOpcode.reset();
    return ok;
}

void FmRadio::onCommandResponse(uint16_t opcode, uint8_t status, bool complete) {
    {
        std::lock_guard<std::mutex> lk(mResponseMutex);
        if (mPendingOpcode != opcode || mResponseStatus.has_value()) return;
        // A successful command status is only an ack when command complete is expected
        if (!complete && mPendingWantsComplete && status == kStatusSuccess) return;
        mResponseStatus = status;
    }
    mResponseCv.notify_all();
}

void FmRadio::onEvent(const std::vector<uint8_t>& event) {
    if (event.size() < 2) return;

    uint8_t code = event[0];
    size_t len = std::min<size_t>(event[1], event.size() - 2);
    const uint8_t* p = event.data() + 2;

    switch (code) {
        case kEvCmdComplete:
            if (len >= 3) onCommandResponse(readLe16(&p[1]), len >= 4 ? p[3] : 0, true);
            break;
        case kEvCmdStatus:
            if (len >= 4) onCommandResponse(readLe16(&p[2]), p[0], false);
            break;
        case kEvTuneStatus:
            // sub_event, station_freq, serv_avble, rssi, stereo_prg, rds_sync_status, ...
            if (len >= 9) {
                mListener->onTuneStatus(readLe32(&p[1]), p[7], p[8], static_cast<int8_t>(p[6]));
            }
            break;
        case kEvStereoStatus:
            if (len >= 1) mListener->onStereoStatus(p[0]);
            break;
        case kEvRdsLockStatus:
            if (len >= 1) mListener->onRdsLockStatus(p[0]);
            break;
        case kEvSearchComplete:
        case kEvSearchRdsComplete:
            mListener->onSearchComplete();
            break;
        case kEvProgramService: {
            if (len < kRdsPsOffset + kRdsPsLength || p[kRdsPsCount] == 0) break;
            std::string ps(reinterpret_cast<const char*>(&p[kRdsPsOffset]), kRdsPsLength);
            mListener->onProgramService((p[kRdsPiMsb] << 8) | p[kRdsPiLsb], p[kRdsPty] & 0x1f,
                                        trimRds(ps));
            break;
        }
        case kEvRadioText: {
            if (len <= kRdsTextOffset) break;
            size_t textLen = 0;
            while (kRdsTextOffset + textLen < len && textLen < kRdsRtMaxLength &&
                   p[kRdsTextOffset + textLen] != kRdsRtTerminator) {
                textLen++;
            }
            if (textLen == 0) break;
            std::string rt(reinterpret_cast<const char*>(&p[kRdsTextOffset]), textLen);
            mListener->onRadioText((p[kRdsPiMsb] << 8) | p[kRdsPiLsb], p[kRdsPty] & 0x1f,
                                   trimRds(rt));
            break;
        }
        case kEvHwError:
            LOG(ERROR) << "FM hardware error";
            mListener->onHardwareError();
            break;
        default:
            break;
    }
}

}  // namespace aidl::android::hardware::broadcastradio
