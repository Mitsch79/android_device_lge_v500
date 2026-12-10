// SPDX-License-Identifier: Apache-2.0
#include "SmgrProtocol.h"

#include <algorithm>

namespace v500::smgr {
namespace {

constexpr uint8_t kAppsSensorClient = 0x04;
constexpr uint8_t kDspSensorManager = 0x21;
constexpr uint8_t kDspSensorAlgorithms = 0x23;
constexpr size_t kHeaderSize = 12;
constexpr uint8_t kSmgrService = 0;
constexpr uint8_t kAbsoluteMotionService = 4;
constexpr size_t kReportItemSize = 21;
constexpr size_t kMaxItems = 10;
constexpr uint8_t kAppsRegistry = 0x05;
constexpr uint8_t kRegistryService = 0x0f;

struct RegistryGroup {
    uint16_t id;
    uint16_t offset;
    uint16_t size;
};

// Fixed-offset registry layout used by the 14.1 V500 sensor daemon.
constexpr RegistryGroup kGroups[] = {
    {0, 0x0000, 24},    {1040, 0x0200, 12}, {2000, 0x0300, 12},
    {2001, 0x0400, 20}, {2002, 0x0500, 24}, {2500, 0x0600, 24},
    {2600, 0x0700, 24}, {2610, 0x0800, 24}, {10, 0x0900, 5},
    {50, 0x0a00, 3},    {1000, 0x0b00, 3},  {1001, 0x0c00, 3},
    {1010, 0x0d00, 3},  {1020, 0x0e00, 32}, {2620, 0x0f00, 20},
    {2630, 0x1000, 4},  {2640, 0x1100, 8},  {2050, 0x1200, 172},
    {2650, 0x1300, 16},
};

uint16_t le16(std::span<const uint8_t> value, size_t offset = 0) {
    return value[offset] | uint16_t(value[offset + 1]) << 8;
}

uint32_t le32(std::span<const uint8_t> value, size_t offset) {
    return le16(value, offset) | uint32_t(le16(value, offset + 2)) << 16;
}

Packet requestTo(uint8_t destination, uint8_t service, uint8_t transaction, uint16_t id,
                 std::span<const uint8_t> body) {
    const auto length = static_cast<uint16_t>(body.size());
    Packet packet{destination, kAppsSensorClient, 0, transaction, 0, 0, 0, service,
                  uint8_t(id), uint8_t(id >> 8), uint8_t(length), uint8_t(length >> 8)};
    packet.insert(packet.end(), body.begin(), body.end());
    return packet;
}

Packet request(uint8_t transaction, uint16_t id, std::span<const uint8_t> body = {}) {
    return requestTo(kDspSensorManager, kSmgrService, transaction, id, body);
}

Packet periodicRequest(uint8_t transaction, uint8_t report, uint16_t frequency,
                       uint8_t sensor, uint8_t dataType, std::span<const uint8_t> calibration) {
    constexpr uint8_t itemSize = 19;
    const auto count = static_cast<uint8_t>(calibration.size());
    Packet body{
        1, 1, 0, report, 2, 1, 0, 1, 3, 2, 0, uint8_t(frequency), uint8_t(frequency >> 8),
        4, 1, 0, 0, 5, uint8_t(1 + count * itemSize), 0, count,
    };
    const uint8_t item[itemSize] = {sensor, dataType, 0, 1};
    for (uint8_t i = 0; i < count; ++i) {
        body.insert(body.end(), std::begin(item), std::end(item));
    }
    body.insert(body.end(), {0x10, uint8_t(1 + count), 0, count});
    body.insert(body.end(), calibration.begin(), calibration.end());
    return request(transaction, 2, body);
}

class TlvReader {
public:
    explicit TlvReader(std::span<const uint8_t> body) : remaining(body) {}

    bool next() {
        if (remaining.empty()) return false;
        if (remaining.size() < 3 || le16(remaining, 1) > remaining.size() - 3) {
            valid = false;
            return false;
        }
        tag = remaining[0];
        value = remaining.subspan(3, le16(remaining, 1));
        remaining = remaining.subspan(3 + value.size());
        return true;
    }

    uint8_t tag = 0;
    std::span<const uint8_t> value;
    bool valid = true;

private:
    std::span<const uint8_t> remaining;
};

bool hasSuccessfulResult(const Message& message) {
    TlvReader fields(message.body);
    bool hasResult = false;
    while (fields.next()) {
        if (fields.tag != 2) continue;
        if (hasResult || fields.value.size() != 2 || le16(fields.value) != 0) return false;
        hasResult = true;
    }
    return fields.valid && hasResult;
}

}  // namespace

Packet queryVersion(uint8_t transaction) { return request(transaction, 1); }
Packet queryInventory(uint8_t transaction) { return request(transaction, 5); }

Packet querySensor(uint8_t transaction, uint8_t sensor) {
    const uint8_t body[] = {1, 1, 0, sensor};
    return request(transaction, 6, body);
}

Packet startReport(uint8_t transaction, uint8_t report, uint16_t frequency,
                   uint8_t sensor, uint8_t dataType, bool factoryCalibrationOnly) {
    const uint8_t selection[] = {uint8_t(factoryCalibrationOnly)};
    return periodicRequest(transaction, report, frequency, sensor, dataType, selection);
}

Packet startPairedReport(uint8_t transaction, uint8_t report, uint16_t frequency, uint8_t sensor) {
    // Select both calibrations in one report so their samples share a timestamp.
    const uint8_t selection[] = {0, 1};
    return periodicRequest(transaction, report, frequency, sensor, 0, selection);
}

Packet stopReport(uint8_t transaction, uint8_t report) {
    const uint8_t body[] = {1, 1, 0, report, 2, 1, 0, 2, 3, 2, 0, 0, 0, 4, 1, 0, 0, 5, 1, 0, 0};
    return request(transaction, 2, body);
}

Packet queryAbsoluteMotionVersion(uint8_t transaction) {
    return requestTo(kDspSensorAlgorithms, kAbsoluteMotionService, transaction, 1, {});
}

Packet startAbsoluteMotion(uint8_t transaction) {
    // A zero report period requests an indication on each change of state.
    constexpr uint8_t body[] = {1, 4, 0, 0, 0, 0, 0};
    return requestTo(kDspSensorAlgorithms, kAbsoluteMotionService, transaction, 2, body);
}

Packet stopAbsoluteMotion(uint8_t transaction, uint8_t instance) {
    const uint8_t body[] = {1, 1, 0, instance};
    return requestTo(kDspSensorAlgorithms, kAbsoluteMotionService, transaction, 3, body);
}

std::optional<Message> decodeMessage(std::span<const uint8_t> packet) {
    const auto size = static_cast<size_t>(packet.size());
    if (size < kHeaderSize || size - kHeaderSize != le16(packet, 10) ||
        packet[5] > static_cast<uint8_t>(Message::Kind::Indication)) {
        return std::nullopt;
    }
    return Message{packet[0], packet[1], packet[3], packet[4], static_cast<Message::Kind>(packet[5]),
                   packet[7], le16(packet, 8), packet.subspan(kHeaderSize)};
}

bool isSuccessfulResponse(const Message& message) {
    if (message.kind != Message::Kind::Response || message.service != kSmgrService ||
        message.destination != kAppsSensorClient || message.source != kDspSensorManager) {
        return false;
    }
    return hasSuccessfulResult(message);
}

std::optional<uint8_t> reportAcknowledgement(const Message& message, uint8_t report) {
    if (message.id != 2 || !isSuccessfulResponse(message)) return std::nullopt;
    TlvReader fields(message.body);
    bool matches = false;
    std::optional<uint8_t> ack;
    while (fields.next()) {
        if (fields.tag == 3 && fields.value.size() == 1) matches = fields.value[0] == report;
        if (fields.tag == 4 && fields.value.size() == 1) ack = fields.value[0];
    }
    return fields.valid && matches ? ack : std::nullopt;
}

std::optional<std::vector<SensorDetails>> decodeSensorDetails(const Message& message) {
    if (message.id != 6 || !isSuccessfulResponse(message)) return std::nullopt;
    TlvReader fields(message.body);
    std::optional<std::vector<SensorDetails>> sensors;
    while (fields.next()) {
        if (fields.tag != 3) continue;
        if (sensors || fields.value.empty()) return std::nullopt;
        auto remaining = fields.value.subspan(1);
        sensors.emplace();
        for (uint8_t i = 0; i < fields.value[0]; ++i) {
            if (remaining.size() < 4) return std::nullopt;
            const uint8_t nameLength = remaining[2];
            if (static_cast<size_t>(remaining.size()) < size_t(4) + nameLength) return std::nullopt;
            const uint8_t vendorLength = remaining[3 + nameLength];
            const size_t numericOffset = 4 + nameLength + vendorLength;
            constexpr size_t kNumericSize = 18;
            if (static_cast<size_t>(remaining.size()) < numericOffset + kNumericSize) return std::nullopt;
            const auto* chars = reinterpret_cast<const char*>(remaining.data());
            auto numeric = remaining.subspan(numericOffset, kNumericSize);
            sensors->push_back({remaining[0], remaining[1], std::string(chars + 3, nameLength),
                                std::string(chars + 4 + nameLength, vendorLength),
                                le32(numeric, 0), le16(numeric, 4), le16(numeric, 8),
                                le32(numeric, 10), le32(numeric, 14)});
            remaining = remaining.subspan(numericOffset + kNumericSize);
        }
        if (!remaining.empty()) return std::nullopt;
    }
    return fields.valid ? sensors : std::nullopt;
}

std::optional<Report> decodeReport(const Message& message) {
    if (message.kind != Message::Kind::Indication || message.service != kSmgrService ||
        message.id != 3 || message.destination != kAppsSensorClient ||
        message.source != kDspSensorManager) {
        return std::nullopt;
    }
    Report report{};
    bool sawId = false;
    bool sawStatus = false;
    bool sawRate = false;
    bool sawSamples = false;
    TlvReader fields(message.body);
    while (fields.next()) {
        const auto value = fields.value;
        switch (fields.tag) {
        case 1:
            if (sawId || value.size() != 1) return std::nullopt;
            report.id = value[0];
            sawId = true;
            break;
        case 2:
            if (sawStatus || value.size() != 1 || value[0] != 0) return std::nullopt;
            sawStatus = true;
            break;
        case 3:
            if (sawRate || value.size() != 2) return std::nullopt;
            report.frequency = le16(value);
            sawRate = true;
            break;
        case 4:
            if (sawSamples || value.empty() || value[0] > kMaxItems ||
                value.size() != 1 + value[0] * kReportItemSize) return std::nullopt;
            sawSamples = true;
            for (size_t offset = 1; offset < static_cast<size_t>(value.size()); offset += kReportItemSize) {
                auto item = value.subspan(offset, kReportItemSize);
                report.samples.push_back({item[0], item[1], {
                    static_cast<int32_t>(le32(item, 2)), static_cast<int32_t>(le32(item, 6)),
                    static_cast<int32_t>(le32(item, 10)),
                }, le32(item, 14), item[18], item[19]});
            }
            break;
        default:
            break;
        }
    }
    if (!fields.valid || !sawId || !sawStatus || !sawRate || !sawSamples) return std::nullopt;
    return report;
}

bool isAbsoluteMotionVersion(const Message& message) {
    return message.kind == Message::Kind::Response && message.service == kAbsoluteMotionService &&
           message.id == 1 && message.source == kDspSensorAlgorithms &&
           message.destination == kAppsSensorClient && hasSuccessfulResult(message);
}

std::optional<uint8_t> decodeAbsoluteMotionResponse(const Message& message) {
    if (message.kind != Message::Kind::Response || message.service != kAbsoluteMotionService ||
        message.source != kDspSensorAlgorithms || message.destination != kAppsSensorClient ||
        (message.id != 2 && message.id != 3) || !hasSuccessfulResult(message)) {
        return std::nullopt;
    }
    TlvReader fields(message.body);
    std::optional<uint8_t> instance;
    while (fields.next()) {
        if (fields.tag == 3) {
            if (instance || fields.value.size() != 1) return std::nullopt;
            instance = fields.value[0];
        }
    }
    return fields.valid ? instance : std::nullopt;
}

std::optional<MotionReport> decodeAbsoluteMotionReport(const Message& message) {
    if (message.kind != Message::Kind::Indication || message.service != kAbsoluteMotionService ||
        message.id != 5 || message.source != kDspSensorAlgorithms ||
        message.destination != kAppsSensorClient) {
        return std::nullopt;
    }
    // The firmware reports the instance, MPM tick and motion state in that order.
    const auto body = message.body;
    if (body.size() != 18 || body[0] != 1 || le16(body, 1) != 1 ||
        body[4] != 2 || le16(body, 5) != 4 || body[11] != 3 || le16(body, 12) != 4) {
        return std::nullopt;
    }
    return MotionReport{body[3], le32(body, 7), le32(body, 14)};
}

std::optional<Packet> respondToRegistry(const Message& message, std::span<uint8_t> registry) {
    constexpr uint16_t kGroupRead = 4;
    constexpr uint16_t kGroupWrite = 5;
    const bool read = message.id == kGroupRead;
    if (message.destination != kAppsRegistry || message.service != kRegistryService ||
        message.kind != Message::Kind::Request || (!read && message.id != kGroupWrite) ||
        message.body.size() < 5 || message.body[0] != 1 || le16(message.body, 1) != 2 ||
        (read && message.body.size() != 5)) {
        return std::nullopt;
    }
    const auto groupId = le16(message.body, 3);
    std::span<uint8_t> data;
    for (const auto& group : kGroups) {
        if (group.id == groupId && size_t(group.offset) + group.size <= static_cast<size_t>(registry.size())) {
            data = registry.subspan(group.offset, group.size);
            break;
        }
    }
    bool success = !data.empty();
    if (!read) {
        constexpr size_t kDataOffset = 10;
        const auto body = message.body;
        const auto bodySize = static_cast<size_t>(body.size());
        success = success && bodySize >= kDataOffset && body[5] == 2 &&
                  le16(body, 6) == bodySize - 8 && le16(body, 8) == bodySize - kDataOffset &&
                  static_cast<size_t>(data.size()) == bodySize - kDataOffset;
        // Only the HAL's in-memory copy is writable. The factory calibration
        // on persist stays read-only.
        if (success) {
            const auto payload = body.subspan(kDataOffset);
            std::copy(payload.begin(), payload.end(), data.begin());
        }
    }
    const uint8_t result = success ? 0 : 1;
    const uint8_t error = success ? 0 : 4;
    const auto length = static_cast<uint16_t>(read ? 15 + data.size() : 5);
    Packet reply{message.source, message.destination, 1, message.transaction, message.client, 1, 0,
                 message.service, uint8_t(message.id), 0, uint8_t(length), uint8_t(length >> 8),
                 2, 2, 0, result, error};
    if (read) {
        reply.insert(reply.end(), {3, 2, 0, uint8_t(groupId), uint8_t(groupId >> 8),
                                   4, uint8_t(data.size() + 2), 0, uint8_t(data.size()), 0});
        reply.insert(reply.end(), data.begin(), data.end());
    }
    return reply;
}

}  // namespace v500::smgr
