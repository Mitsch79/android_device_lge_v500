// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "SmgrProtocol.h"

namespace v500::smgr {

struct ClockSample {
    uint32_t ticks;
    int64_t boottimeNs;

    int64_t timestamp(uint32_t sampleTicks) const;
};

std::optional<ClockSample> readClockSample();
std::array<float, 3> androidVector(const Sample& sample);
float lux(const Sample& sample);

}  // namespace v500::smgr
