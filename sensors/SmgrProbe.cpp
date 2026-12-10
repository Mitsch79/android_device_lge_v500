// SPDX-License-Identifier: Apache-2.0
#include "SensorEndpoint.h"
#include "SensorSample.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string_view>

namespace {
using namespace v500::smgr;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

class Probe {
public:
    explicit Probe(Packet registry) : registry_(std::move(registry)) {}

    bool runMotion(int seconds) {
        if (!endpoint_.connect() || !receiveFor(2s, [](const Message&) { return false; })) {
            return false;
        }
        std::optional<uint8_t> instance;
        if (!endpoint_.send(startAbsoluteMotion(1)) || !receiveFor(3s, [&](const Message& message) {
                if (message.transaction != 1 || message.id != 2) return false;
                instance = decodeAbsoluteMotionResponse(message);
                return instance.has_value();
            }) || !instance) return false;

        std::cout << "AMD ready instance=" << unsigned(*instance) << '\n';
        unsigned int count = 0;
        const bool read = receiveFor(std::chrono::seconds(seconds), [&](const Message& message) {
            const auto motion = decodeAbsoluteMotionReport(message);
            if (motion && motion->instance == *instance) {
                ++count;
                std::cout << "AMD state=" << motion->state << " ticks=" << motion->ticks;
                if (const auto clock = readClockSample()) {
                    std::cout << " boottime_ns=" << clock->timestamp(motion->ticks);
                }
                std::cout << '\n';
            }
            return false;
        });
        bool stopped = false;
        if (endpoint_.send(stopAbsoluteMotion(2, *instance))) {
            receiveFor(3s, [&](const Message& message) {
                if (message.transaction != 2 || message.id != 3) return false;
                stopped = decodeAbsoluteMotionResponse(message) == instance;
                return stopped;
            });
        }
        std::cout << "AMD indications=" << count << " stopped=" << stopped << '\n';
        return read && count && stopped;
    }

    bool run() {
        if (!endpoint_.connect()) return false;
        std::cout << "SENSOR endpoint ready\n";
        if (!receiveFor(2s, [](const Message&) { return false; })) return false;
        if (!query(queryVersion(1), 1, 1) || !query(queryInventory(2), 2, 5)) return false;
        constexpr uint8_t ids[] = {0, 10, 20, 40};
        constexpr std::string_view makers[] = {"InvenSense", "InvenSense", "AKM", "Avago"};
        bool identified = true;
        for (size_t i = 0; i < std::size(ids); ++i) {
            const uint8_t txn = 3 + i;
            if (!query(querySensor(txn, ids[i]), txn, 6, makers[i])) identified = false;
        }

        const auto clock = readClockSample();
        if (clock) std::cout << "clock_sync ticks=" << clock->ticks << " boottime_ns=" << clock->boottimeNs << '\n';
        bool sampled = true;
        for (const uint8_t id : ids) {
            const uint8_t dataType = id == 40;
            const uint8_t report = 64 + id;
            if (!query(startReport(20, report, 5, id, dataType, false), 20, 2, {}, report)) {
                sampled = false;
                continue;
            }
            unsigned samples = 0;
            if (!receiveFor(4s, [&](const Message& message) {
                    const auto decoded = decodeReport(message);
                    if (!decoded || decoded->id != report) return false;
                    for (const auto& sample : decoded->samples) {
                        if (sample.sensor != id || sample.dataType != dataType || (sample.flags & 8)) continue;
                        ++samples;
                        std::cout << "sample sensor=" << unsigned(id) << " datatype=" << unsigned(dataType)
                                  << " ticks=" << sample.ticks << " q16=" << sample.valueQ16[0] << ','
                                  << sample.valueQ16[1] << ',' << sample.valueQ16[2];
                        if (clock) {
                            timespec boot{};
                            clock_gettime(CLOCK_BOOTTIME, &boot);
                            const auto stamp = clock->timestamp(sample.ticks);
                            const int64_t age = int64_t(boot.tv_sec) * 1000000000 + boot.tv_nsec - stamp;
                            std::cout << " boottime_ns=" << stamp << " age_ns=" << age;
                            if (age < -20000000 || age > 1000000000) sampled = false;
                        }
                        std::cout << '\n';
                    }
                    return samples >= 4;
                })) return false;
            if (!query(stopReport(21, report), 21, 2, {}, report) || samples < 4) sampled = false;
        }
        const bool gyro = checkPair(10, 200);
        const bool mag = checkPair(20, 50);
        return identified && sampled && clock && gyro && mag;
    }

private:
    bool checkPair(uint8_t sensor, uint16_t frequency) {
        const uint8_t report = 100 + sensor;
        if (!query(startPairedReport(22, report, frequency, sensor), 22, 2, {}, report)) return false;
        unsigned pairs = 0;
        uint32_t firstTicks = 0;
        uint32_t lastTicks = 0;
        const bool result = receiveFor(3s, [&](const Message& message) {
            const auto event = decodeReport(message);
            if (!event || event->id != report || event->samples.size() != 2) return false;
            const auto& calibrated = event->samples[0];
            const auto& factory = event->samples[1];
            if (calibrated.sensor != sensor || factory.sensor != sensor ||
                calibrated.ticks != factory.ticks || ((calibrated.flags | factory.flags) & 8)) return false;
            if (pairs < 4) {
                const auto full = androidVector(calibrated);
                const auto raw = androidVector(factory);
                std::cout << "pair sensor=" << unsigned(sensor) << " ticks=" << calibrated.ticks
                          << " flags=" << unsigned(calibrated.flags) << ',' << unsigned(factory.flags)
                          << " full=" << full[0] << ',' << full[1] << ',' << full[2]
                          << " factory=" << raw[0] << ',' << raw[1] << ',' << raw[2]
                          << " bias=" << raw[0] - full[0] << ',' << raw[1] - full[1] << ',' << raw[2] - full[2] << '\n';
            }
            if (pairs++ == 0) firstTicks = calibrated.ticks;
            lastTicks = calibrated.ticks;
            return lastTicks - firstTicks >= 32768;
        });
        const bool stopped = query(stopReport(23, report), 23, 2, {}, report);
        const auto duration = (lastTicks - firstTicks) / 32768.0;
        const auto actualRate = duration > 0.0 ? (pairs - 1) / duration : 0.0;
        std::cout << "paired_rate sensor=" << unsigned(sensor) << " pairs=" << pairs
                  << " requested_hz=" << frequency << " actual_hz=" << actualRate << '\n';
        return result && stopped && duration >= 1.0 && actualRate >= frequency * 0.8;
    }

    template <typename Callback>
    bool receiveFor(std::chrono::seconds seconds, Callback callback) {
        const auto end = Clock::now() + seconds;
        std::array<uint8_t, 1024> packet{};
        while (Clock::now() < end) {
            const int count = endpoint_.receive(packet, 100);
            if (count < 0) return false;
            if (!count) continue;
            const auto message = decodeMessage(std::span(packet).first(count));
            if (!message) continue;
            if (auto reply = respondToRegistry(*message, registry_)) {
                if (!endpoint_.send(*reply)) return false;
                std::cout << "registry group=" << (message->body[3] | unsigned(message->body[4]) << 8)
                          << " id=" << message->id
                          << " response_bytes=" << reply->size() << '\n';
            } else if (callback(*message)) {
                break;
            } else if (message->kind == Message::Kind::Request) {
                std::cout << "unhandled request destination=" << unsigned(message->destination)
                          << " source=" << unsigned(message->source)
                          << " service=" << unsigned(message->service)
                          << " id=" << message->id << '\n';
            }
        }
        return true;
    }

    bool query(const Packet& request, uint8_t transaction, uint16_t id,
               std::string_view manufacturer = {}, std::optional<uint8_t> report = {}) {
        if (!endpoint_.send(request)) return false;
        bool matched = false;
        bool passed = false;
        if (!receiveFor(3s, [&](const Message& message) {
                if (message.kind != Message::Kind::Response || message.transaction != transaction ||
                    message.id != id || message.service != 0) return false;
                matched = true;
                const auto bytes = std::string_view(reinterpret_cast<const char*>(message.body.data()),
                                                    message.body.size());
                passed = isSuccessfulResponse(message) && bytes.find(manufacturer) != bytes.npos;
                std::cout << "response id=" << id << " txn=" << unsigned(transaction)
                          << " bytes=" << bytes.size();
                if (report) {
                    const auto ack = reportAcknowledgement(message, *report);
                    std::cout << " report=" << unsigned(*report) << " ack="
                              << (ack ? int(*ack) : -1);
                    passed = passed && ack && *ack <= 1;
                }
                std::cout << " valid=" << passed << '\n';
                if (auto details = decodeSensorDetails(message)) {
                    for (const auto& sensor : *details) {
                        std::cout << "chip sensor=" << unsigned(sensor.sensor) << " datatype="
                                  << unsigned(sensor.dataType) << " name=" << sensor.name << " vendor="
                                  << sensor.vendor << " version=" << sensor.version << " max_hz="
                                  << sensor.maxRate << " max_ua=" << sensor.maxPowerUa << " range_q16="
                                  << sensor.maxRangeQ16 << " resolution_q16=" << sensor.resolutionQ16 << '\n';
                    }
                }
                return true;
            })) return false;
        return matched && passed;
    }

    Packet registry_;
    SensorEndpoint endpoint_;
};
}  // namespace

int main(int argc, char** argv) {
    int seconds = 0;
    if (argc == 4 && std::string_view(argv[2]) == "amd") {
        const std::string_view duration(argv[3]);
        const auto end = duration.data() + duration.size();
        const auto [ptr, ec] = std::from_chars(duration.data(), end, seconds);
        if (ec != std::errc{} || ptr != end || seconds < 1 || seconds > 1800) return 2;
    } else if (argc != 2) {
        return 2;
    }
    std::cout << std::unitbuf;
    std::ifstream input(argv[1], std::ios::binary);
    Packet registry{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    if (registry.size() != 4880) {
        std::cerr << "The device's V500 registry is missing or invalid\n";
        return 1;
    }
    Probe probe(std::move(registry));
    if (seconds) return probe.runMotion(seconds) ? 0 : 1;
    if (!probe.run()) return 1;
    std::cout << "PASS SMGR fixture and four physical sensor streams\n";
}
