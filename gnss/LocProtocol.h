// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <initializer_list>
#include <optional>
#include <variant>
#include <vector>

namespace v500::gnss {

inline constexpr uint64_t kPositionEvents = 0x001;
inline constexpr uint64_t kSatelliteEvents = 0x002;
inline constexpr uint64_t kEngineEvents = 0x080;
inline constexpr uint64_t kSessionEvents = 0x100;
inline constexpr uint32_t kPositionInProgress = 1;
inline constexpr uint32_t kEngineOff = 2;
inline constexpr uint32_t kSessionStarted = 1;
inline constexpr uint32_t kSessionFinished = 2;

struct Position {
    uint32_t sessionStatus;
    uint8_t sessionId;
    std::optional<double> latitudeDegrees;
    std::optional<double> longitudeDegrees;
    std::optional<float> horizontalAccuracyMeters;
    std::optional<uint32_t> technologyMask;
    std::optional<uint64_t> utcTimestampMs;

    bool isSatelliteFix() const;
};

struct Satellite {
    std::optional<uint32_t> constellation;
    std::optional<uint16_t> svid;
    std::optional<uint8_t> healthStatus;
    std::optional<uint32_t> processStatus;
    std::optional<uint8_t> informationMask;
    std::optional<float> elevationDegrees;
    std::optional<float> azimuthDegrees;
    std::optional<float> signalToNoiseDbHz;

    bool isGpsUsedInFix() const;
};

struct SatelliteReport {
    bool altitudeAssumed;
    std::optional<std::vector<Satellite>> satellites;
};

struct EngineState {
    uint32_t state;
};

struct SessionState {
    uint32_t state;
    std::optional<uint8_t> sessionId;
};

using Indication = std::variant<Position, SatelliteReport, EngineState, SessionState>;

std::optional<Indication> decodeIndication(const uint8_t* data, size_t size);

struct Event {
    Indication indication;
    std::optional<int64_t> elapsedRealtimeNs;
};

struct QmiResult {
    int transportError = 0;
    uint16_t result = 0;
    uint16_t qmiError = 0;

    // The QMI error word is meaningful only for a failed result.
    bool ok() const { return !transportError && !result; }
};

// Access one client from one worker. The receive deadlines cannot interrupt a kernel send.
class LocClient {
  public:
    LocClient() = default;
    ~LocClient();
    LocClient(const LocClient&) = delete;
    LocClient& operator=(const LocClient&) = delete;

    int connect();
    void disconnect();
    QmiResult registerEvents(uint64_t mask);
    QmiResult start(uint8_t sessionId);
    QmiResult startPeriodic(uint8_t sessionId, uint32_t minIntervalMs = 1000);
    QmiResult stop(uint8_t sessionId);
    int nextEvent(Event& event, std::chrono::milliseconds timeout);

  private:
    struct RequestField {
        uint8_t id;
        uint8_t width;
        uint64_t value;
    };

    QmiResult sendRequest(uint16_t id, std::initializer_list<RequestField> fields);

    int fd_ = -1;
    uint32_t node_ = 0;
    uint32_t port_ = 0;
    uint16_t transaction_ = 0;
    std::deque<Event> pendingEvents_;
};

}  // namespace v500::gnss
