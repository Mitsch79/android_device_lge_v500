// SPDX-License-Identifier: Apache-2.0
#include <aidl/android/hardware/power/BnPower.h>
#include <android-base/file.h>
#include <android-base/logging.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <unistd.h>

namespace {
using namespace aidl::android::hardware::power;
using ndk::ScopedAStatus;

constexpr char kWakeup[] = "/sys/bus/i2c/devices/1-004b/power/wakeup";

class Power final : public BnPower {
public:
    ScopedAStatus setMode(Mode mode, bool enabled) override {
        if (mode == Mode::DOUBLE_TAP_TO_WAKE &&
            !android::base::WriteStringToFile(enabled ? "enabled\n" : "disabled\n", kWakeup)) {
            PLOG(ERROR) << "Setting Atmel double-tap wake";
            return ScopedAStatus::fromExceptionCode(EX_ILLEGAL_STATE);
        }
        return ScopedAStatus::ok();
    }

    ScopedAStatus isModeSupported(Mode mode, bool* supported) override {
        *supported = mode == Mode::DOUBLE_TAP_TO_WAKE && access(kWakeup, W_OK) == 0;
        return ScopedAStatus::ok();
    }

    ScopedAStatus setBoost(Boost, int32_t) override { return ScopedAStatus::ok(); }

    ScopedAStatus isBoostSupported(Boost, bool* supported) override {
        *supported = false;
        return ScopedAStatus::ok();
    }

    ScopedAStatus createHintSession(int32_t, int32_t, const std::vector<int32_t>&, int64_t,
                                    std::shared_ptr<IPowerHintSession>* session) override {
        session->reset();
        return unsupported();
    }

    ScopedAStatus createHintSessionWithConfig(int32_t tgid, int32_t uid,
            const std::vector<int32_t>& tids, int64_t duration, SessionTag, SessionConfig*,
            std::shared_ptr<IPowerHintSession>* session) override {
        return createHintSession(tgid, uid, tids, duration, session);
    }

    ScopedAStatus getHintSessionPreferredRate(int64_t* rate) override {
        *rate = -1;
        return ScopedAStatus::ok();
    }

    ScopedAStatus getSessionChannel(int32_t, int32_t, ChannelConfig*) override {
        return unsupported();
    }

    ScopedAStatus closeSessionChannel(int32_t, int32_t) override { return unsupported(); }

private:
    static ScopedAStatus unsupported() {
        return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }
};
}  // namespace

int main() {
    ABinderProcess_setThreadPoolMaxThreadCount(0);
    auto power = ndk::SharedRefBase::make<Power>();
    const std::string instance = std::string(Power::descriptor) + "/default";
    if (AServiceManager_addService(power->asBinder().get(), instance.c_str()) != STATUS_OK) {
        LOG(ERROR) << "Failed to register V500 Power HAL";
        return 1;
    }
    ABinderProcess_joinThreadPool();
    return 1;
}
