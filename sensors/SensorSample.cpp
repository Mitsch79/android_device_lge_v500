// SPDX-License-Identifier: Apache-2.0
#include "SensorSample.h"

#include <fstream>

namespace v500::smgr {

int64_t ClockSample::timestamp(uint32_t sampleTicks) const {
    constexpr int64_t kClockFrequency = 32768;
    const uint32_t difference = sampleTicks - ticks;
    const int64_t elapsed = difference < 0x80000000u ? difference : int64_t(difference) - 0x100000000LL;
    return boottimeNs + elapsed * 1000000000 / kClockFrequency;
}

std::optional<ClockSample> readClockSample() {
    constexpr char kClock[] = "/sys/devices/platform/soc/12000000.remoteproc/clock_sync";
    for (int retry = 0; retry < 3; ++retry) {
        ClockSample clock{};
        if (std::ifstream(kClock) >> clock.ticks >> clock.boottimeNs && clock.boottimeNs > 0) {
            return clock;
        }
    }
    return std::nullopt;
}

std::array<float, 3> androidVector(const Sample& sample) {
    // The LG registry configures the chip axes in the DSP. This last transform
    // is the 14.1 Android mapping for the resulting SMGR vector.
    constexpr float kQ16 = 1.0f / 65536.0f;
    const float scale = sample.sensor == 20 ? 100.0f * kQ16 : kQ16;
    return {sample.valueQ16[1] * scale, sample.valueQ16[0] * scale, sample.valueQ16[2] * -scale};
}

float lux(const Sample& sample) {
    return sample.valueQ16[0] / 65536.0f;
}

}  // namespace v500::smgr
