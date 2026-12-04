/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

namespace aidl::android::hardware::broadcastradio {

/*
 * Transport to vendor.qti.hardware.fm IFmHci. The AIDL service is preferred,
 * the HIDL 1.0 one is used as a fallback.
 */
class FmHci {
  public:
    using EventCallback = std::function<void(const std::vector<uint8_t>& event)>;

    static std::unique_ptr<FmHci> open(EventCallback callback);

    virtual ~FmHci() = default;
    virtual bool send(const std::vector<uint8_t>& packet) = 0;
    virtual void close() = 0;

    void onInitializationComplete(bool success);
    void onEvent(const std::vector<uint8_t>& event);

  protected:
    explicit FmHci(EventCallback callback) : mCallback(std::move(callback)) {}
    virtual bool initialize() = 0;
    bool waitForInitialization();

  private:
    EventCallback mCallback;
    std::mutex mInitMutex;
    std::condition_variable mInitCv;
    std::optional<bool> mInitResult;
};

}  // namespace aidl::android::hardware::broadcastradio
