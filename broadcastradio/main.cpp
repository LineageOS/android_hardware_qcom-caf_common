/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "BroadcastRadio.h"

#include <android-base/logging.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>

using ::aidl::android::hardware::broadcastradio::BroadcastRadio;

int main() {
    android::base::SetDefaultTag("BcRadioQti");
    ABinderProcess_setThreadPoolMaxThreadCount(4);
    ABinderProcess_startThreadPool();

    auto broadcastRadio = ndk::SharedRefBase::make<BroadcastRadio>();
    const std::string instance = std::string() + BroadcastRadio::descriptor + "/amfm";
    binder_status_t status =
            AServiceManager_addService(broadcastRadio->asBinder().get(), instance.c_str());
    CHECK_EQ(status, STATUS_OK) << "Failed to register " << instance;

    ABinderProcess_joinThreadPool();
    return EXIT_FAILURE;  // should not reach
}
