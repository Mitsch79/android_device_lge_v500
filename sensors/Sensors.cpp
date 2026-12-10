// SPDX-License-Identifier: Apache-2.0
#include "SensorEndpoint.h"
#include "SensorSample.h"

#include <aidl/android/hardware/sensors/BnSensors.h>
#include <android-base/logging.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <fmq/AidlMessageQueue.h>
#include <hardware_legacy/power.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <mutex>
#include <thread>

namespace {

using namespace aidl::android::hardware::sensors;
using namespace v500::smgr;
using aidl::android::hardware::common::fmq::MQDescriptor;
using aidl::android::hardware::common::fmq::SynchronizedReadWrite;
using android::AidlMessageQueue;
using android::hardware::EventFlag;
using ndk::ScopedAStatus;
using SteadyClock = std::chrono::steady_clock;
using namespace std::chrono_literals;

constexpr char kRegistry[] = "/data/vendor/v500-sensors/sns.reg";
constexpr char kMotionWakeLock[] = "SensorsHAL_WAKEUP_V500";
constexpr int64_t kNsPerSecond = 1000000000;
constexpr uint8_t kInvalidSample = 8;
constexpr uint8_t kAutoCalibration = 32;

struct Description {
    uint8_t sensor;
    uint8_t dataType;
    SensorType type;
    const char* typeName;
    bool paired;
};

constexpr Description kSensors[] = {
    {0, 0, SensorType::ACCELEROMETER, "android.sensor.accelerometer", false},
    {10, 0, SensorType::GYROSCOPE, "android.sensor.gyroscope", false},
    {20, 0, SensorType::MAGNETIC_FIELD, "android.sensor.magnetic_field", false},
    {40, 1, SensorType::LIGHT, "android.sensor.light", false},
    {10, 0, SensorType::GYROSCOPE_UNCALIBRATED, "android.sensor.gyroscope_uncalibrated", true},
    {20, 0, SensorType::MAGNETIC_FIELD_UNCALIBRATED, "android.sensor.magnetic_field_uncalibrated", true},
};
constexpr int32_t kMotionHandle = std::size(kSensors) + 1;

struct Sensor {
    SensorInfo info;
    uint16_t maxRate = 0;
    uint16_t rate = 0;
    bool enabled = false;
    int64_t lastTimestampNs = 0;
    std::optional<float> lastLux;
    uint64_t received = 0;
    uint64_t published = 0;
};

template <typename T>
using Queue = AidlMessageQueue<T, SynchronizedReadWrite>;

class Sensors final : public BnSensors {
public:
    bool connect();
    ~Sensors() override;
    binder_status_t dump(int fd, const char**, uint32_t) override;
    ScopedAStatus activate(int32_t handle, bool enabled) override;
    ScopedAStatus batch(int32_t handle, int64_t period, int64_t latency) override;
    ScopedAStatus flush(int32_t handle) override;
    ScopedAStatus getSensorsList(std::vector<SensorInfo>* list) override;
    ScopedAStatus initialize(const MQDescriptor<Event, SynchronizedReadWrite>& events,
                             const MQDescriptor<int32_t, SynchronizedReadWrite>& wakeLock,
                             const std::shared_ptr<ISensorsCallback>& callback) override;
    ScopedAStatus setOperationMode(OperationMode mode) override;
    ScopedAStatus configDirectReport(int32_t, int32_t, RateLevel, int32_t*) override;
    ScopedAStatus registerDirectChannel(const SharedMemInfo&, int32_t*) override;
    ScopedAStatus unregisterDirectChannel(int32_t) override;
    ScopedAStatus injectSensorData(const Event&) override;

private:
    bool validHandle(int32_t handle) const;
    bool registerReport(int32_t handle, uint16_t rate);
    bool unregisterReport(int32_t handle);
    bool activateMotion(bool enabled);
    bool disarmMotion();
    void publishPendingMotion();
    void readWakeLockAcknowledgements();
    void releaseMotionWakeLock();
    bool publish(const Event& event);
    void pump(int timeoutMs);
    void process(const Message& message);
    void consume(const Report& report);

    template <typename Callback>
    bool transact(const Packet& packet, Callback response);

    SensorEndpoint endpoint_;
    Packet registry_;
    std::array<Sensor, std::size(kSensors)> sensors_{};
    std::unique_ptr<Queue<Event>> events_;
    std::unique_ptr<Queue<int32_t>> wakeLock_;
    std::shared_ptr<ISensorsCallback> callback_;
    EventFlag* eventFlag_ = nullptr;
    std::optional<ClockSample> clock_;
    SteadyClock::time_point lastSync_;
    std::thread reader_;
    std::atomic_bool stopping_ = false;
    std::mutex mutex_;
    uint8_t transaction_ = 0;
    uint64_t malformedReports_ = 0;
    uint64_t registryWrites_ = 0;
    std::optional<SensorInfo> motionInfo_;
    std::optional<uint8_t> motionInstance_;
    std::optional<uint32_t> pendingMotion_;
    std::optional<SteadyClock::time_point> wakeDeadline_;
    unsigned int pendingWakeEvents_ = 0;
};

bool Sensors::connect() {
    std::ifstream input(kRegistry, std::ios::binary);
    registry_.assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
    if (registry_.size() != 4880) {
        LOG(ERROR) << "Unable to load the V500 sensor registry";
        return false;
    }
    const auto deadline = SteadyClock::now() + 10s;
    bool dspsStarted = false;
    while (true) {
        if (!dspsStarted) dspsStarted = endpoint_.startDsps();
        if (dspsStarted && endpoint_.connect()) break;
        if (SteadyClock::now() >= deadline) {
            LOG(ERROR) << (dspsStarted ? "Unable to open the DSPS SENSOR endpoint"
                                      : "Unable to start the DSPS after loading the registry");
            return false;
        }
        std::this_thread::sleep_for(100ms);
    }
    const auto registered = SteadyClock::now() + 2s;
    while (SteadyClock::now() < registered) pump(100);

    const uint8_t versionTxn = ++transaction_;
    const uint8_t inventoryTxn = ++transaction_;
    if (!transact(queryVersion(versionTxn), isSuccessfulResponse) ||
        !transact(queryInventory(inventoryTxn), isSuccessfulResponse)) {
        LOG(ERROR) << "Unable to query the DSPS SMGR version and inventory";
        return false;
    }

    std::vector<SensorDetails> capabilities;
    for (const auto& desc : kSensors) {
        if (desc.paired) continue;
        const uint8_t txn = ++transaction_;
        if (!transact(querySensor(txn, desc.sensor), [&](const Message& reply) {
                auto details = decodeSensorDetails(reply);
                if (!details) return false;
                capabilities.insert(capabilities.end(), details->begin(), details->end());
                return true;
            })) {
            LOG(ERROR) << "Unable to read DSPS metadata for sensor " << unsigned(desc.sensor);
            return false;
        }
    }
    for (size_t index = 0; index < std::size(kSensors); ++index) {
        const auto& desc = kSensors[index];
        const auto found = std::find_if(capabilities.begin(), capabilities.end(), [&](const auto& item) {
            return item.sensor == desc.sensor && item.dataType == desc.dataType;
        });
        if (found == capabilities.end() || found->name.empty() || found->vendor.empty() ||
            !found->maxRate || !found->maxRangeQ16 || !found->resolutionQ16) {
            LOG(ERROR) << "Invalid DSPS metadata for sensor " << unsigned(desc.sensor)
                       << " data type " << unsigned(desc.dataType);
            return false;
        }

        const auto handle = static_cast<int32_t>(index + 1);
        const bool light = desc.type == SensorType::LIGHT;
        const float scale = desc.sensor == 20 ? 100.0f / 65536.0f : 1.0f / 65536.0f;
        auto& sensor = sensors_[index];
        sensor.maxRate = found->maxRate;
        sensor.rate = std::min<uint16_t>(20, sensor.maxRate);
        sensor.info = SensorInfo{
            .sensorHandle = handle,
            .name = found->name + (desc.paired ? " Uncalibrated" : ""),
            .vendor = found->vendor,
            .version = static_cast<int32_t>(found->version),
            .type = desc.type,
            .typeAsString = desc.typeName,
            .maxRange = scale * found->maxRangeQ16,
            .resolution = scale * found->resolutionQ16,
            .power = found->maxPowerUa / 1000.0f,
            .minDelayUs = light ? 0 : 1000000 / sensor.maxRate,
            .fifoReservedEventCount = 0,
            .fifoMaxEventCount = 0,
            .requiredPermission = "",
            .maxDelayUs = 1000000,
            .flags = light ? SensorInfo::SENSOR_FLAG_BITS_ON_CHANGE_MODE
                           : SensorInfo::SENSOR_FLAG_BITS_CONTINUOUS_MODE,
        };
    }
    clock_ = readClockSample();
    if (!clock_) {
        LOG(ERROR) << "Unable to read the DSPS MPM clock sample";
        return false;
    }
    if (endpoint_.hasWakeIrq() && transact(queryAbsoluteMotionVersion(++transaction_), isAbsoluteMotionVersion)) {
        motionInfo_ = SensorInfo{
            .sensorHandle = kMotionHandle,
            .name = "V500 Significant Motion",
            .vendor = "Qualcomm",
            .version = 1,
            .type = SensorType::SIGNIFICANT_MOTION,
            .typeAsString = "android.sensor.significant_motion",
            .maxRange = 1.0f,
            .resolution = 1.0f,
            .power = sensors_[0].info.power,
            .minDelayUs = -1,
            .fifoReservedEventCount = 0,
            .fifoMaxEventCount = 0,
            .requiredPermission = "",
            .maxDelayUs = 0,
            .flags = SensorInfo::SENSOR_FLAG_BITS_ONE_SHOT_MODE | SensorInfo::SENSOR_FLAG_BITS_WAKE_UP,
        };
    }
    lastSync_ = SteadyClock::now();
    reader_ = std::thread([this] {
        while (!stopping_) {
            const int ready = endpoint_.waitForMessage(100);
            if (ready < 0) LOG(FATAL) << "DSPS lost SENSOR transport";
            if (!ready && !motionInfo_) continue;
            const std::lock_guard lock(mutex_);
            if (ready) pump(0);
            publishPendingMotion();
            readWakeLockAcknowledgements();
        }
    });
    return true;
}

Sensors::~Sensors() {
    stopping_ = true;
    if (reader_.joinable()) reader_.join();
    releaseMotionWakeLock();
    if (eventFlag_) EventFlag::deleteEventFlag(&eventFlag_);
}

template <typename Callback>
bool Sensors::transact(const Packet& request, Callback response) {
    const auto header = decodeMessage(request);
    if (!header || header->kind != Message::Kind::Request) return false;
    if (!endpoint_.send(request)) {
        PLOG(ERROR) << "Could not send DSPS request " << header->id << " service " << unsigned(header->service);
        return false;
    }
    const auto deadline = SteadyClock::now() + 3s;
    std::array<uint8_t, 1024> bytes{};
    while (SteadyClock::now() < deadline) {
        const int count = endpoint_.receive(bytes, 100);
        if (count < 0) {
            LOG(ERROR) << "Could not receive DSPS response " << header->id << ": " << count;
            return false;
        }
        if (!count) continue;
        const auto message = decodeMessage(std::span(bytes).first(count));
        if (!message) continue;
        if (message->kind == Message::Kind::Response && message->transaction == header->transaction &&
            message->service == header->service && message->id == header->id &&
            message->source == header->destination && message->destination == header->source) {
            return response(*message);
        }
        process(*message);
    }
    LOG(ERROR) << "DSPS did not answer request " << header->id << " service " << unsigned(header->service);
    return false;
}

bool Sensors::validHandle(int32_t handle) const {
    return handle >= 1 && handle <= static_cast<int32_t>(sensors_.size());
}

bool Sensors::registerReport(int32_t handle, uint16_t rate) {
    const auto& desc = kSensors[handle - 1];
    const auto report = static_cast<uint8_t>(handle);
    const uint8_t txn = ++transaction_;
    const auto packet = desc.paired
            ? startPairedReport(txn, report, rate, desc.sensor)
            : startReport(txn, report, rate, desc.sensor, desc.dataType, false);
    return transact(packet, [&](const Message& message) {
        const auto ack = reportAcknowledgement(message, report);
        return ack && *ack <= 1;
    });
}

bool Sensors::unregisterReport(int32_t handle) {
    const auto report = static_cast<uint8_t>(handle);
    const uint8_t txn = ++transaction_;
    return transact(stopReport(txn, report), [&](const Message& message) {
        const auto ack = reportAcknowledgement(message, report);
        return ack && (*ack == 0 || *ack == 3);
    });
}

bool Sensors::activateMotion(bool enabled) {
    if (!enabled) {
        if (!disarmMotion()) return false;
        pendingMotion_.reset();
        if (!pendingWakeEvents_) releaseMotionWakeLock();
        return true;
    }
    if (motionInstance_ || pendingMotion_) return true;
    std::optional<uint8_t> instance;
    if (!transact(startAbsoluteMotion(++transaction_), [&](const Message& message) {
            instance = decodeAbsoluteMotionResponse(message);
            return instance.has_value();
        })) return false;
    motionInstance_ = instance;
    return true;
}

bool Sensors::disarmMotion() {
    if (!motionInstance_) return true;
    if (!transact(stopAbsoluteMotion(++transaction_, *motionInstance_), [&](const Message& message) {
            return decodeAbsoluteMotionResponse(message) == motionInstance_;
        })) return false;
    motionInstance_.reset();
    return true;
}

void Sensors::publishPendingMotion() {
    if (!pendingMotion_) return;
    const auto ticks = *pendingMotion_;
    constexpr auto wakeTimeout = std::chrono::seconds(WAKE_LOCK_TIMEOUT_SECONDS);
    if (!wakeDeadline_) {
        if (acquire_wake_lock(PARTIAL_WAKE_LOCK, kMotionWakeLock) != 0) {
            LOG(ERROR) << "Could not hold the wake lock for Significant Motion";
            return;
        }
        // Keep the first delivery retries awake even before the event reaches the FMQ.
        wakeDeadline_ = SteadyClock::now() + wakeTimeout;
    }
    if (!disarmMotion()) {
        LOG(ERROR) << "Could not disarm AMD before delivering the one-shot event";
        return;
    }
    if (auto synchronized = readClockSample()) clock_ = synchronized;
    Event event{.timestamp = clock_->timestamp(ticks), .sensorHandle = kMotionHandle,
                .sensorType = SensorType::SIGNIFICANT_MOTION, .payload = {}};
    using Payload = Event::EventPayload;
    event.payload.set<Payload::scalar>(1.0f);
    ++pendingWakeEvents_;
    if (publish(event) || events_->writeBlocking(&event, 1, EVENT_QUEUE_FLAG_BITS_EVENTS_READ,
                                                 EVENT_QUEUE_FLAG_BITS_READ_AND_PROCESS,
                                                 250000000, eventFlag_)) {
        pendingMotion_.reset();
        wakeDeadline_ = SteadyClock::now() + wakeTimeout;
    } else {
        --pendingWakeEvents_;
        LOG(ERROR) << "Could not write the Significant Motion event to the event queue";
    }
}

void Sensors::readWakeLockAcknowledgements() {
    if (!wakeLock_) return;
    auto count = wakeLock_->availableToRead();
    int32_t acknowledged = 0;
    while (count-- && wakeLock_->read(&acknowledged)) {
        if (acknowledged > 0) {
            pendingWakeEvents_ -= std::min(pendingWakeEvents_, static_cast<unsigned>(acknowledged));
        }
    }
    if (wakeDeadline_ && ((!pendingWakeEvents_ && !pendingMotion_) || SteadyClock::now() >= *wakeDeadline_)) {
        releaseMotionWakeLock();
    }
}

void Sensors::releaseMotionWakeLock() {
    if (!wakeDeadline_) return;
    release_wake_lock(kMotionWakeLock);
    wakeDeadline_.reset();
    pendingWakeEvents_ = 0;
}

bool Sensors::publish(const Event& event) {
    if (!events_ || !events_->write(&event)) return false;
    eventFlag_->wake(EVENT_QUEUE_FLAG_BITS_READ_AND_PROCESS);
    return true;
}

void Sensors::pump(int timeoutMs) {
    std::array<uint8_t, 1024> bytes{};
    const int count = endpoint_.receive(bytes, timeoutMs);
    if (count < 0) LOG(FATAL) << "SENSOR read failed";
    if (!count) return;
    const auto message = decodeMessage(std::span(bytes).first(count));
    if (message) process(*message);
}

void Sensors::process(const Message& message) {
    if (auto registryResponse = respondToRegistry(message, registry_)) {
        if (message.id == 5) ++registryWrites_;
        if (!endpoint_.send(*registryResponse)) LOG(ERROR) << "Could not answer registry request";
    } else if (auto report = decodeReport(message)) {
        consume(*report);
    } else if (const auto motion = decodeAbsoluteMotionReport(message)) {
        constexpr uint32_t kAmdMoving = 2;
        if (motionInstance_ == motion->instance && motion->state == kAmdMoving && !pendingMotion_) {
            pendingMotion_ = motion->ticks;
        }
    } else if (message.kind == Message::Kind::Indication && message.service == 0 && message.id == 3) {
        ++malformedReports_;
    }
}

void Sensors::consume(const Report& report) {
    if (!validHandle(report.id) || report.samples.empty()) return;
    auto& sensor = sensors_[report.id - 1];
    const auto& desc = kSensors[report.id - 1];
    ++sensor.received;
    if (!sensor.enabled) return;
    const auto& sample = report.samples[0];
    if (sample.sensor != desc.sensor || sample.dataType != desc.dataType ||
        (sample.flags & kInvalidSample)) return;
    const auto now = SteadyClock::now();
    if (now - lastSync_ >= 1s) {
        if (auto synchronized = readClockSample()) clock_ = synchronized;
        lastSync_ = now;
    }
    const auto timestamp = clock_->timestamp(sample.ticks);
    if (timestamp <= sensor.lastTimestampNs) return;

    Event event{.timestamp = timestamp, .sensorHandle = report.id, .sensorType = desc.type, .payload = {}};
    using Payload = Event::EventPayload;
    std::optional<float> brightness;
    if (desc.type == SensorType::LIGHT) {
        brightness = lux(sample);
        if (brightness < 0 || sensor.lastLux == brightness) return;
        event.payload.set<Payload::scalar>(*brightness);
    } else if (desc.paired) {
        if (report.samples.size() != 2) return;
        const auto& factory = report.samples[1];
        if (factory.sensor != desc.sensor || factory.dataType != desc.dataType ||
            factory.ticks != sample.ticks || (factory.flags & kInvalidSample)) return;
        const auto full = androidVector(sample);
        const auto raw = androidVector(factory);
        event.payload.set<Payload::uncal>(Payload::Uncal{
            raw[0], raw[1], raw[2], raw[0] - full[0], raw[1] - full[1], raw[2] - full[2],
        });
    } else {
        const auto values = androidVector(sample);
        const auto accuracy = (sample.flags & kAutoCalibration)
                ? SensorStatus::ACCURACY_HIGH : SensorStatus::ACCURACY_MEDIUM;
        event.payload.set<Payload::vec3>(Payload::Vec3{values[0], values[1], values[2], accuracy});
    }
    if (!publish(event)) return;
    ++sensor.published;
    sensor.lastTimestampNs = timestamp;
    sensor.lastLux = brightness;
}

binder_status_t Sensors::dump(int fd, const char**, uint32_t) {
    const std::lock_guard lock(mutex_);
    dprintf(fd, "malformed_reports=%" PRIu64 " registry_writes=%" PRIu64 "\n",
            malformedReports_, registryWrites_);
    dprintf(fd, "motion_supported=%d motion_armed=%d motion_events_pending=%u\n",
            motionInfo_.has_value(), motionInstance_.has_value(), pendingWakeEvents_);
    for (const auto& sensor : sensors_) {
        dprintf(fd, "handle=%d type=%d enabled=%d rate=%u received=%" PRIu64
                   " published=%" PRIu64 " last_timestamp_ns=%" PRId64 "\n",
                sensor.info.sensorHandle, static_cast<int>(sensor.info.type), sensor.enabled,
                static_cast<unsigned>(sensor.rate), sensor.received, sensor.published,
                sensor.lastTimestampNs);
    }
    return STATUS_OK;
}

ScopedAStatus Sensors::activate(int32_t handle, bool enabled) {
    const bool motion = handle == kMotionHandle && motionInfo_.has_value();
    if (!validHandle(handle) && !motion) return ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    const std::lock_guard lock(mutex_);
    if (!events_) return ScopedAStatus::fromExceptionCode(EX_ILLEGAL_STATE);
    if (motion) {
        return activateMotion(enabled) ? ScopedAStatus::ok()
                                       : ScopedAStatus::fromExceptionCode(EX_ILLEGAL_STATE);
    }
    auto& sensor = sensors_[handle - 1];
    if (enabled == sensor.enabled) return ScopedAStatus::ok();
    if (!(enabled ? registerReport(handle, sensor.rate) : unregisterReport(handle))) {
        return ScopedAStatus::fromExceptionCode(EX_ILLEGAL_STATE);
    }
    sensor.enabled = enabled;
    sensor.lastLux.reset();
    sensor.lastTimestampNs = 0;
    return ScopedAStatus::ok();
}

ScopedAStatus Sensors::batch(int32_t handle, int64_t period, int64_t latency) {
    if (handle == kMotionHandle && motionInfo_) return ScopedAStatus::ok();
    if (!validHandle(handle) || period < 0 || latency < 0) {
        return ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }
    const std::lock_guard lock(mutex_);
    auto& sensor = sensors_[handle - 1];
    const auto boundedPeriod = std::clamp<int64_t>(period, kNsPerSecond / sensor.maxRate, kNsPerSecond);
    const auto rate = static_cast<uint16_t>(std::min<int64_t>((kNsPerSecond - 1) / boundedPeriod + 1,
                                                             sensor.maxRate));
    if (rate == sensor.rate) return ScopedAStatus::ok();
    if (sensor.enabled && !registerReport(handle, rate)) return ScopedAStatus::fromExceptionCode(EX_ILLEGAL_STATE);
    sensor.rate = rate;
    return ScopedAStatus::ok();
}

ScopedAStatus Sensors::flush(int32_t handle) {
    if (!validHandle(handle)) return ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    const std::lock_guard lock(mutex_);
    if (!sensors_[handle - 1].enabled) return ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    for (int drain = 0; drain < 32 && endpoint_.waitForMessage(0) > 0; ++drain) pump(0);
    Event event{.timestamp = 0, .sensorHandle = handle, .sensorType = SensorType::META_DATA, .payload = {}};
    using Payload = Event::EventPayload;
    event.payload.set<Payload::meta>(Payload::MetaData{Payload::MetaData::MetaDataEventType::META_DATA_FLUSH_COMPLETE});
    if (!publish(event)) return ScopedAStatus::fromExceptionCode(EX_ILLEGAL_STATE);
    return ScopedAStatus::ok();
}

ScopedAStatus Sensors::getSensorsList(std::vector<SensorInfo>* list) {
    for (const auto& sensor : sensors_) list->push_back(sensor.info);
    if (motionInfo_) list->push_back(*motionInfo_);
    return ScopedAStatus::ok();
}

ScopedAStatus Sensors::initialize(const MQDescriptor<Event, SynchronizedReadWrite>& events,
                                  const MQDescriptor<int32_t, SynchronizedReadWrite>& wakeLock,
                                  const std::shared_ptr<ISensorsCallback>& callback) {
    const std::lock_guard lock(mutex_);
    auto nextEvents = std::make_unique<Queue<Event>>(events, true);
    auto nextWakeLock = std::make_unique<Queue<int32_t>>(wakeLock, true);
    if (!nextEvents->isValid() || !nextWakeLock->isValid() || !callback) {
        return ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }
    if (!activateMotion(false)) return ScopedAStatus::fromExceptionCode(EX_ILLEGAL_STATE);
    for (auto& sensor : sensors_) {
        if (sensor.enabled && !unregisterReport(sensor.info.sensorHandle)) {
            return ScopedAStatus::fromExceptionCode(EX_ILLEGAL_STATE);
        }
        sensor.enabled = false;
        sensor.lastTimestampNs = 0;
        sensor.lastLux.reset();
    }
    EventFlag* nextFlag = nullptr;
    if (EventFlag::createEventFlag(nextEvents->getEventFlagWord(), &nextFlag) != android::OK) {
        return ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }
    if (eventFlag_) EventFlag::deleteEventFlag(&eventFlag_);
    releaseMotionWakeLock();
    eventFlag_ = nextFlag;
    events_ = std::move(nextEvents);
    wakeLock_ = std::move(nextWakeLock);
    callback_ = callback;
    return ScopedAStatus::ok();
}

ScopedAStatus Sensors::setOperationMode(OperationMode mode) {
    return mode == OperationMode::NORMAL ? ScopedAStatus::ok()
                                         : ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}

ScopedAStatus Sensors::configDirectReport(int32_t, int32_t, RateLevel, int32_t*) {
    return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}

ScopedAStatus Sensors::registerDirectChannel(const SharedMemInfo&, int32_t*) {
    return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}

ScopedAStatus Sensors::unregisterDirectChannel(int32_t) {
    return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}

ScopedAStatus Sensors::injectSensorData(const Event&) {
    return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}

}  // namespace

int main() {
    ABinderProcess_setThreadPoolMaxThreadCount(2);
    const auto service = ndk::SharedRefBase::make<Sensors>();
    if (!service->connect()) {
        LOG(ERROR) << "The V500 Sensors HAL could not initialize DSPS";
        return 1;
    }
    const std::string instance = std::string(Sensors::descriptor) + "/default";
    if (AServiceManager_addService(service->asBinder().get(), instance.c_str()) != STATUS_OK) return 1;
    ABinderProcess_joinThreadPool();
    return 1;
}
