// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace v500::smgr {

using Packet = std::vector<uint8_t>;

struct Message {
    enum class Kind : uint8_t { Request, Response, Indication };
    uint8_t destination;
    uint8_t source;
    uint8_t transaction;
    uint8_t client;
    Kind kind;
    uint8_t service;
    uint16_t id;
    std::span<const uint8_t> body;
};

struct Sample {
    uint8_t sensor;
    uint8_t dataType;
    std::array<int32_t, 3> valueQ16;
    uint32_t ticks;
    uint8_t flags;
    uint8_t quality;
};

struct Report {
    uint8_t id;
    uint16_t frequency;
    std::vector<Sample> samples;
};

struct SensorDetails {
    uint8_t sensor;
    uint8_t dataType;
    std::string name;
    std::string vendor;
    uint32_t version;
    uint16_t maxRate;
    uint16_t maxPowerUa;
    uint32_t maxRangeQ16;
    uint32_t resolutionQ16;
};

struct MotionReport {
    uint8_t instance;
    uint32_t ticks;
    uint32_t state;
};

Packet queryVersion(uint8_t transaction);
Packet queryInventory(uint8_t transaction);
Packet querySensor(uint8_t transaction, uint8_t sensor);
Packet startReport(uint8_t transaction, uint8_t report, uint16_t frequency,
                   uint8_t sensor, uint8_t dataType, bool factoryCalibrationOnly);
Packet startPairedReport(uint8_t transaction, uint8_t report, uint16_t frequency, uint8_t sensor);
Packet stopReport(uint8_t transaction, uint8_t report);
Packet queryAbsoluteMotionVersion(uint8_t transaction);
Packet startAbsoluteMotion(uint8_t transaction);
Packet stopAbsoluteMotion(uint8_t transaction, uint8_t instance);
std::optional<Message> decodeMessage(std::span<const uint8_t> packet);
bool isSuccessfulResponse(const Message& message);
std::optional<uint8_t> reportAcknowledgement(const Message& message, uint8_t report);
std::optional<std::vector<SensorDetails>> decodeSensorDetails(const Message& message);
std::optional<Report> decodeReport(const Message& message);
bool isAbsoluteMotionVersion(const Message& message);
std::optional<uint8_t> decodeAbsoluteMotionResponse(const Message& message);
std::optional<MotionReport> decodeAbsoluteMotionReport(const Message& message);
std::optional<Packet> respondToRegistry(const Message& message, std::span<uint8_t> registry);

}  // namespace v500::smgr
