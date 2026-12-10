// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "SmgrProtocol.h"

namespace v500::smgr {

// There is a single SENSOR endpoint on APQ8064 DSPS edge 3. The owner
// closes the RPMsg endpoint before shutting down remoteproc.
class SensorEndpoint {
public:
    SensorEndpoint() = default;
    ~SensorEndpoint();
    SensorEndpoint(const SensorEndpoint&) = delete;
    SensorEndpoint& operator=(const SensorEndpoint&) = delete;

    bool startDsps();
    bool hasWakeIrq() const;
    bool connect();
    bool send(std::span<const uint8_t> packet);
    int waitForMessage(int timeoutMs);
    // Positive byte count, zero on timeout, and a negative count on failure.
    int receive(std::span<uint8_t> packet, int timeoutMs);

private:
    int fd = -1;
};

}  // namespace v500::smgr
