/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "BroadcastRadio.h"

#include <android-base/logging.h>
#include <android-base/properties.h>
#include <android-base/stringprintf.h>
#include <broadcastradio-utils-aidl/Utils.h>

#include <algorithm>
#include <cstdio>

namespace aidl::android::hardware::broadcastradio {

using ::android::base::GetProperty;
using ::android::base::StringPrintf;
using ::ndk::ScopedAStatus;

namespace {

constexpr char kRegionProperty[] = "ro.vendor.broadcastradio.region";

// Range the hardware can be configured to, see FmTransceiver's band limits
const AmFmBandRange kFmFullBandRange = {76000, 108000, 50, 0};

ScopedAStatus error(Result result, const char* message) {
    LOG(WARNING) << message;
    return ScopedAStatus::fromServiceSpecificErrorWithMessage(utils::resultToInt(result), message);
}

uint32_t spacingKhz(FmRadio::Spacing spacing) {
    switch (spacing) {
        case FmRadio::Spacing::KHZ200:
            return 200;
        case FmRadio::Spacing::KHZ100:
            return 100;
        case FmRadio::Spacing::KHZ50:
            return 50;
    }
    return 100;
}

auto makeRegion(uint32_t lowerKhz, uint32_t upperKhz, FmRadio::Spacing spacing,
                FmRadio::Emphasis emphasis, FmRadio::RdsStd rdsStd) {
    AmFmRegionConfig regionConfig = {};
    regionConfig.ranges = {{static_cast<int32_t>(lowerKhz), static_cast<int32_t>(upperKhz),
                            static_cast<int32_t>(spacingKhz(spacing)),
                            static_cast<int32_t>(spacingKhz(spacing))}};
    regionConfig.fmDeemphasis = emphasis == FmRadio::Emphasis::US75
                                        ? AmFmRegionConfig::DEEMPHASIS_D75
                                        : AmFmRegionConfig::DEEMPHASIS_D50;
    regionConfig.fmRds = rdsStd == FmRadio::RdsStd::RBDS  ? AmFmRegionConfig::RBDS
                         : rdsStd == FmRadio::RdsStd::RDS ? AmFmRegionConfig::RDS
                                                          : 0;

    return std::make_pair(
            FmRadio::Config{
                    .emphasis = emphasis,
                    .spacing = spacing,
                    .rdsStd = rdsStd,
                    .lowerLimitKhz = lowerKhz,
                    .upperLimitKhz = upperKhz,
            },
            regionConfig);
}

auto loadRegion() {
    std::string region = GetProperty(kRegionProperty, "eu");

    if (region == "us") {
        return makeRegion(87500, 108000, FmRadio::Spacing::KHZ200, FmRadio::Emphasis::US75,
                          FmRadio::RdsStd::RBDS);
    } else if (region == "jp") {
        return makeRegion(76000, 95000, FmRadio::Spacing::KHZ100, FmRadio::Emphasis::EU50,
                          FmRadio::RdsStd::RDS);
    } else if (region == "jp-wide") {
        return makeRegion(76000, 108000, FmRadio::Spacing::KHZ100, FmRadio::Emphasis::EU50,
                          FmRadio::RdsStd::RDS);
    } else if (region != "eu") {
        LOG(WARNING) << "Unknown region " << region << ", using eu";
    }
    return makeRegion(87500, 108000, FmRadio::Spacing::KHZ100, FmRadio::Emphasis::EU50,
                      FmRadio::RdsStd::RDS);
}

Properties makeProperties() {
    Properties prop = {};
    prop.maker = "Qualcomm";
    prop.product = "FM Radio";
    prop.version = "1.0";
    prop.serial = "";
    prop.supportedIdentifierTypes = {IdentifierType::AMFM_FREQUENCY_KHZ, IdentifierType::RDS_PI};
    return prop;
}

int32_t rssiToSignalQuality(int8_t rssi) {
    // -100 dBm and below is unusable, -40 dBm and above is a perfect signal
    return std::clamp((rssi + 100) * 100 / 60, 0, 100);
}

}  // namespace

BroadcastRadio::BroadcastRadio()
    : mRegion([] {
          auto [config, regionConfig] = loadRegion();
          return Region{config, regionConfig};
      }()),
      mProperties(makeProperties()),
      mCallbackDeathRecipient(AIBinder_DeathRecipient_new(onCallbackDied)) {}

BroadcastRadio::~BroadcastRadio() {
    std::lock_guard<std::mutex> opLk(mOperationMutex);
    mRadio.disable();
}

ScopedAStatus BroadcastRadio::getAmFmRegionConfig(bool full, AmFmRegionConfig* returnConfigs) {
    if (full) {
        *returnConfigs = {};
        returnConfigs->ranges = {kFmFullBandRange};
        returnConfigs->fmDeemphasis =
                AmFmRegionConfig::DEEMPHASIS_D50 | AmFmRegionConfig::DEEMPHASIS_D75;
        returnConfigs->fmRds = AmFmRegionConfig::RDS | AmFmRegionConfig::RBDS;
    } else {
        *returnConfigs = mRegion.regionConfig;
    }
    return ScopedAStatus::ok();
}

ScopedAStatus BroadcastRadio::getDabRegionConfig(std::vector<DabTableEntry>*) {
    return error(Result::NOT_SUPPORTED, "DAB not supported");
}

ScopedAStatus BroadcastRadio::getImage(int32_t, std::vector<uint8_t>* returnImage) {
    returnImage->clear();
    return ScopedAStatus::ok();
}

ScopedAStatus BroadcastRadio::getProperties(Properties* returnProperties) {
    *returnProperties = mProperties;
    return ScopedAStatus::ok();
}

ScopedAStatus BroadcastRadio::setTunerCallback(const std::shared_ptr<ITunerCallback>& callback) {
    if (callback == nullptr) {
        return error(Result::INVALID_ARGUMENTS, "cannot set tuner callback to null");
    }

    std::lock_guard<std::mutex> opLk(mOperationMutex);

    if (!mRadio.isEnabled()) {
        {
            std::lock_guard<std::mutex> lk(mMutex);
            resetStationLocked();
            mTuned = false;
        }
        if (!mRadio.enable(mRegion.config)) {
            return error(Result::INTERNAL_ERROR, "failed to enable FM receiver");
        }
    }

    bool tuned;
    {
        std::unique_lock<std::mutex> lk(mMutex);
        if (mCallback) {
            AIBinder_unlinkToDeath(mCallback->asBinder().get(), mCallbackDeathRecipient.get(),
                                   this);
        }
        mCallback = callback;
        AIBinder_linkToDeath(mCallback->asBinder().get(), mCallbackDeathRecipient.get(), this);

        tuned = mTuned;
        if (tuned) notifyProgramInfo(lk);
    }

    if (!tuned) {
        // FmTransceiver.configure() tunes to the lower band limit
        uint32_t frequency = mRegion.config.lowerLimitKhz;
        return tuneInternal(frequency, utils::makeSelectorAmfm(frequency));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus BroadcastRadio::unsetTunerCallback() {
    std::lock_guard<std::mutex> opLk(mOperationMutex);

    {
        std::lock_guard<std::mutex> lk(mMutex);
        if (mCallback) {
            AIBinder_unlinkToDeath(mCallback->asBinder().get(), mCallbackDeathRecipient.get(),
                                   this);
        }
        mCallback = nullptr;
        mPendingTune.reset();
        mSeeking = false;
    }

    mRadio.disable();
    return ScopedAStatus::ok();
}

void BroadcastRadio::onCallbackDied(void* cookie) {
    LOG(WARNING) << "Tuner callback died";
    static_cast<BroadcastRadio*>(cookie)->unsetTunerCallback();
}

ScopedAStatus BroadcastRadio::tune(const ProgramSelector& program) {
    {
        std::lock_guard<std::mutex> lk(mMutex);
        if (mCallback == nullptr) {
            return error(Result::INVALID_STATE, "callback is not registered");
        }
    }

    if (!utils::isValid(program)) {
        return error(Result::INVALID_ARGUMENTS, "selector is not valid");
    }
    if (!utils::isSupported(mProperties, program) || !utils::hasAmFmFrequency(program)) {
        return error(Result::NOT_SUPPORTED, "selector is not supported");
    }

    uint32_t frequency = utils::getAmFmFrequency(program);
    const auto& config = mRegion.config;
    if (frequency < config.lowerLimitKhz || frequency > config.upperLimitKhz ||
        (frequency - config.lowerLimitKhz) % spacingKhz(config.spacing) != 0) {
        return error(Result::INVALID_ARGUMENTS, "frequency is not in the current band");
    }

    std::lock_guard<std::mutex> opLk(mOperationMutex);
    return tuneInternal(frequency, program);
}

ScopedAStatus BroadcastRadio::tuneInternal(uint32_t frequencyKhz, const ProgramSelector& selector) {
    bool seeking;
    {
        std::lock_guard<std::mutex> lk(mMutex);
        seeking = mSeeking;
        mSeeking = false;
        mPendingTune = selector;
    }

    if (seeking) mRadio.cancelSearch();

    if (!mRadio.tune(frequencyKhz)) {
        std::lock_guard<std::mutex> lk(mMutex);
        mPendingTune.reset();
        return error(Result::INTERNAL_ERROR, "failed to tune");
    }
    return ScopedAStatus::ok();
}

ScopedAStatus BroadcastRadio::seek(bool directionUp, bool /* skipSubChannel */) {
    std::lock_guard<std::mutex> opLk(mOperationMutex);

    {
        std::lock_guard<std::mutex> lk(mMutex);
        if (mCallback == nullptr) {
            return error(Result::INVALID_STATE, "callback is not registered");
        }
        mPendingTune.reset();
        mSeeking = true;
    }

    if (!mRadio.seek(directionUp)) {
        std::lock_guard<std::mutex> lk(mMutex);
        mSeeking = false;
        return error(Result::INTERNAL_ERROR, "failed to seek");
    }
    return ScopedAStatus::ok();
}

ScopedAStatus BroadcastRadio::step(bool directionUp) {
    std::lock_guard<std::mutex> opLk(mOperationMutex);

    const auto& config = mRegion.config;
    const uint32_t spacing = spacingKhz(config.spacing);
    uint32_t frequency;
    {
        std::lock_guard<std::mutex> lk(mMutex);
        if (mCallback == nullptr) {
            return error(Result::INVALID_STATE, "callback is not registered");
        }
        frequency = mTuned ? mFrequencyKhz : config.lowerLimitKhz;
    }

    frequency = std::clamp(frequency, config.lowerLimitKhz, config.upperLimitKhz);
    if (directionUp) {
        frequency = frequency + spacing > config.upperLimitKhz ? config.lowerLimitKhz
                                                               : frequency + spacing;
    } else {
        frequency = frequency < config.lowerLimitKhz + spacing ? config.upperLimitKhz
                                                               : frequency - spacing;
    }
    // Keep on the channel raster
    frequency -= (frequency - config.lowerLimitKhz) % spacing;

    return tuneInternal(frequency, utils::makeSelectorAmfm(frequency));
}

ScopedAStatus BroadcastRadio::cancel() {
    std::lock_guard<std::mutex> opLk(mOperationMutex);

    bool seeking;
    {
        std::lock_guard<std::mutex> lk(mMutex);
        seeking = mSeeking;
        mSeeking = false;
        mPendingTune.reset();
    }

    if (seeking) mRadio.cancelSearch();
    return ScopedAStatus::ok();
}

ScopedAStatus BroadcastRadio::startProgramListUpdates(const ProgramFilter&) {
    return error(Result::NOT_SUPPORTED, "program list not supported");
}

ScopedAStatus BroadcastRadio::stopProgramListUpdates() {
    return ScopedAStatus::ok();
}

ScopedAStatus BroadcastRadio::isConfigFlagSet(ConfigFlag, bool*) {
    return error(Result::NOT_SUPPORTED, "config flags not supported");
}

ScopedAStatus BroadcastRadio::setConfigFlag(ConfigFlag, bool) {
    return error(Result::NOT_SUPPORTED, "config flags not supported");
}

ScopedAStatus BroadcastRadio::setParameters(const std::vector<VendorKeyValue>&,
                                            std::vector<VendorKeyValue>* returnParameters) {
    returnParameters->clear();
    return ScopedAStatus::ok();
}

ScopedAStatus BroadcastRadio::getParameters(const std::vector<std::string>&,
                                            std::vector<VendorKeyValue>* returnParameters) {
    returnParameters->clear();
    return ScopedAStatus::ok();
}

ScopedAStatus BroadcastRadio::registerAnnouncementListener(
        const std::shared_ptr<IAnnouncementListener>&, const std::vector<AnnouncementType>&,
        std::shared_ptr<ICloseHandle>* returnCloseHandle) {
    *returnCloseHandle = nullptr;
    return error(Result::NOT_SUPPORTED, "announcements not supported");
}

void BroadcastRadio::onTuneStatus(uint32_t frequencyKhz) {
    std::unique_lock<std::mutex> lk(mMutex);

    if (!mTuned || frequencyKhz != mFrequencyKhz) resetStationLocked();
    mTuned = true;
    mFrequencyKhz = frequencyKhz;
    mPendingTune.reset();
    // FmReceiverJNI.tuneCallback(): a tune event while seeking completes the seek
    mSeeking = false;

    notifyProgramInfo(lk);
}

void BroadcastRadio::onSignalStrength(int8_t rssi) {
    std::unique_lock<std::mutex> lk(mMutex);
    if (!mTuned || mRssi == rssi) return;
    mRssi = rssi;
    notifyProgramInfo(lk);
}

void BroadcastRadio::onSearchComplete() {
    std::unique_lock<std::mutex> lk(mMutex);
    mSeeking = false;
    if (mTuned) notifyProgramInfo(lk);
}

void BroadcastRadio::onStereoStatus(bool stereo) {
    std::unique_lock<std::mutex> lk(mMutex);
    if (!mTuned || mStereo == stereo) return;
    mStereo = stereo;
    notifyProgramInfo(lk);
}

void BroadcastRadio::onRdsLockStatus(bool locked) {
    std::lock_guard<std::mutex> lk(mMutex);
    mRdsSync = locked;
}

void BroadcastRadio::onProgramService(uint16_t pi, uint8_t pty, const std::string& ps) {
    std::unique_lock<std::mutex> lk(mMutex);
    if (!mTuned || (mPi == pi && mPty == pty && mPs == ps)) return;
    updateRdsLocked(pi, pty);
    mPs = ps;
    notifyProgramInfo(lk);
}

void BroadcastRadio::onRadioText(uint16_t pi, uint8_t pty, const std::string& rt) {
    std::unique_lock<std::mutex> lk(mMutex);
    if (!mTuned || (mPi == pi && mPty == pty && mRt == rt)) return;
    updateRdsLocked(pi, pty);
    mRt = rt;
    notifyProgramInfo(lk);
}

void BroadcastRadio::onHardwareError() {
    std::unique_lock<std::mutex> lk(mMutex);
    auto callback = mCallback;
    auto pendingTune = mPendingTune;
    mPendingTune.reset();
    mSeeking = false;
    lk.unlock();

    if (callback && pendingTune) callback->onTuneFailed(Result::INTERNAL_ERROR, *pendingTune);
}

void BroadcastRadio::resetStationLocked() {
    mStereo = false;
    mRdsSync = false;
    mRssi = 0;
    mPi.reset();
    mPty = 0;
    mPs.clear();
    mRt.clear();
}

void BroadcastRadio::updateRdsLocked(uint16_t pi, uint8_t pty) {
    if (mPi.has_value() && *mPi != pi) {
        // Different station on the same frequency, drop stale text
        mPs.clear();
        mRt.clear();
    }
    mPi = pi;
    mPty = pty;
}

ProgramInfo BroadcastRadio::buildProgramInfoLocked() const {
    ProgramInfo info = {};

    info.selector = utils::makeSelectorAmfm(mFrequencyKhz);
    if (mPi.has_value()) {
        info.selector.secondaryIds.push_back(
                utils::makeIdentifier(IdentifierType::RDS_PI, *mPi));
    }
    info.logicallyTunedTo =
            utils::makeIdentifier(IdentifierType::AMFM_FREQUENCY_KHZ, mFrequencyKhz);
    info.physicallyTunedTo = info.logicallyTunedTo;

    info.infoFlags = ProgramInfo::FLAG_TUNABLE;
    if (mStereo) info.infoFlags |= ProgramInfo::FLAG_STEREO;
    info.signalQuality = rssiToSignalQuality(mRssi);

    if (!mPs.empty()) info.metadata.push_back(Metadata::make<Metadata::rdsPs>(mPs));
    if (!mRt.empty()) info.metadata.push_back(Metadata::make<Metadata::rdsRt>(mRt));
    if (mPty != 0) info.metadata.push_back(Metadata::make<Metadata::rdsPty>(mPty));

    return info;
}

void BroadcastRadio::notifyProgramInfo(std::unique_lock<std::mutex>& lk) {
    auto callback = mCallback;
    auto info = buildProgramInfoLocked();
    lk.unlock();

    if (callback) callback->onCurrentProgramInfoChanged(info);
}

binder_status_t BroadcastRadio::dump(int fd, const char**, uint32_t) {
    std::lock_guard<std::mutex> lk(mMutex);

    dprintf(fd, "Qualcomm FM BroadcastRadio HAL\n");
    dprintf(fd, "  Band: %u - %u kHz, spacing %u kHz\n", mRegion.config.lowerLimitKhz,
            mRegion.config.upperLimitKhz, spacingKhz(mRegion.config.spacing));
    dprintf(fd, "  Radio enabled: %d\n", mRadio.isEnabled());
    dprintf(fd, "  Callback registered: %d\n", mCallback != nullptr);
    dprintf(fd, "  Seeking: %d, pending tune: %d\n", mSeeking, mPendingTune.has_value());
    if (mTuned) {
        dprintf(fd, "  Current program info:\n    %s\n",
                buildProgramInfoLocked().toString().c_str());
    }
    return STATUS_OK;
}

}  // namespace aidl::android::hardware::broadcastradio
