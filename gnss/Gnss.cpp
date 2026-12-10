// SPDX-License-Identifier: Apache-2.0
#include "LocProtocol.h"
#include "SessionStart.h"

#include <aidl/android/hardware/gnss/BnGnss.h>
#include <android-base/logging.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>
#include <time.h>

namespace v500::gnss {
namespace {

using namespace aidl::android::hardware::gnss;
using ndk::ScopedAStatus;
using Status = IGnssCallback::GnssStatusValue;
using SvInfo = IGnssCallback::GnssSvInfo;
using SvFlags = IGnssCallback::GnssSvFlags;
using namespace std::chrono_literals;

constexpr uint64_t kEventMask = kPositionEvents | kSatelliteEvents | kEngineEvents | kSessionEvents;
constexpr uint64_t kGpsEpochMs = 315964800000;

struct SharedState;

struct Registration {
    std::shared_ptr<IGnssCallback> callback;
    std::weak_ptr<SharedState> state;
    std::atomic<bool> dead{false};
    ndk::ScopedAIBinder_DeathRecipient deathRecipient;
};

using CallbackPayload = std::variant<std::monostate, Status, GnssLocation, std::vector<SvInfo>>;

struct PendingCallback {
    std::shared_ptr<Registration> target;
    std::optional<uint64_t> generation;
    CallbackPayload payload;
};

struct SharedState {
    std::mutex lock;
    std::condition_variable changed;
    std::shared_ptr<Registration> registration;
    std::deque<PendingCallback> callbacks;
    uint64_t generation = 0;
    bool requested = false;
    bool reportSv = false;
    bool shuttingDown = false;

    bool hasCallback() const { return registration && !registration->dead; }

    // Caller holds lock. A stalled framework callback cannot accumulate reports.
    void enqueue(PendingCallback message) {
        if (std::holds_alternative<GnssLocation>(message.payload) ||
            std::holds_alternative<std::vector<SvInfo>>(message.payload)) {
            std::erase_if(callbacks, [&](const auto& pending) {
                return pending.payload.index() == message.payload.index();
            });
        }
        if (callbacks.size() == 32) callbacks.pop_front();
        callbacks.push_back(std::move(message));
        changed.notify_all();
    }
};

void callbackDied(void* cookie) {
    if (const auto registration = static_cast<std::weak_ptr<Registration>*>(cookie)->lock()) {
        registration->dead = true;
        if (const auto state = registration->state.lock()) state->changed.notify_all();
    }
}

void callbackUnlinked(void* cookie) {
    delete static_cast<std::weak_ptr<Registration>*>(cookie);
}

std::optional<GnssLocation> makeLocation(const Position& position,
                                         std::optional<int64_t> elapsedRealtimeNs) {
    if (!position.isSatelliteFix() || !position.utcTimestampMs ||
        *position.utcTimestampMs < kGpsEpochMs ||
        *position.utcTimestampMs > static_cast<uint64_t>(std::numeric_limits<int64_t>::max()) ||
        !position.horizontalAccuracyMeters || !std::isfinite(*position.horizontalAccuracyMeters) ||
        *position.horizontalAccuracyMeters <= 0) {
        return std::nullopt;
    }

    GnssLocation location{};
    location.gnssLocationFlags = static_cast<int32_t>(GnssLocation::HAS_LAT_LONG) |
                                 static_cast<int32_t>(GnssLocation::HAS_HORIZONTAL_ACCURACY);
    location.latitudeDegrees = *position.latitudeDegrees;
    location.longitudeDegrees = *position.longitudeDegrees;
    location.horizontalAccuracyMeters = *position.horizontalAccuracyMeters;
    location.timestampMillis = static_cast<int64_t>(*position.utcTimestampMs);
    if (elapsedRealtimeNs && *elapsedRealtimeNs > 0) {
        // Use the timestamp captured when the indication arrived at the host.
        location.elapsedRealtime.flags = ElapsedRealtime::HAS_TIMESTAMP_NS;
        location.elapsedRealtime.timestampNs = *elapsedRealtimeNs;
    }
    return location;
}

std::optional<SvInfo> makeSvInfo(const Satellite& satellite, bool hasRecentFix) {
    if (satellite.constellation != 1u || !satellite.svid || *satellite.svid < 1 ||
        *satellite.svid > 32 || !satellite.elevationDegrees || !satellite.azimuthDegrees ||
        !satellite.signalToNoiseDbHz || !std::isfinite(*satellite.signalToNoiseDbHz) ||
        *satellite.signalToNoiseDbHz < 0 || *satellite.signalToNoiseDbHz > 63 ||
        !(*satellite.elevationDegrees >= 0 && *satellite.elevationDegrees <= 90) ||
        !(*satellite.azimuthDegrees >= 0 && *satellite.azimuthDegrees <= 360)) {
        return std::nullopt;
    }
    SvInfo info{};
    info.constellation = GnssConstellationType::GPS;
    info.svid = *satellite.svid;
    info.cN0Dbhz = *satellite.signalToNoiseDbHz;
    // LOC exposes one SNR value and no separate baseband measurement.
    info.elevationDegrees = *satellite.elevationDegrees;
    info.azimuthDegrees = *satellite.azimuthDegrees;
    const uint8_t mask = satellite.informationMask.value_or(0);
    if (mask & 1) info.svFlag |= static_cast<int32_t>(SvFlags::HAS_EPHEMERIS_DATA);
    if (mask & 2) info.svFlag |= static_cast<int32_t>(SvFlags::HAS_ALMANAC_DATA);
    if (hasRecentFix && satellite.isGpsUsedInFix()) {
        info.svFlag |= static_cast<int32_t>(SvFlags::USED_IN_FIX);
    }
    return info;
}

std::optional<CallbackPayload> translate(const Event& event, uint8_t session, bool hasRecentFix) {
    if (const auto* position = std::get_if<Position>(&event.indication)) {
        if (position->sessionId == session) {
            if (auto location = makeLocation(*position, event.elapsedRealtimeNs)) return *location;
        }
    } else if (const auto* report = std::get_if<SatelliteReport>(&event.indication)) {
        if (!report->satellites) return std::nullopt;
        std::vector<SvInfo> satellites;
        for (const auto& satellite : *report->satellites) {
            if (auto info = makeSvInfo(satellite, hasRecentFix)) satellites.push_back(*info);
        }
        return satellites;
    } else if (const auto* engine = std::get_if<EngineState>(&event.indication)) {
        if (engine->state == 1) return Status::ENGINE_ON;
        if (engine->state == kEngineOff) return Status::ENGINE_OFF;
    } else if (const auto* fix = std::get_if<SessionState>(&event.indication)) {
        if (fix->sessionId == session && fix->state == kSessionFinished) return Status::SESSION_END;
    }
    return std::nullopt;
}

ScopedAStatus publish(const PendingCallback& pending) {
    const auto& callback = pending.target->callback;
    return std::visit([&](const auto& payload) {
        using Type = std::decay_t<decltype(payload)>;
        if constexpr (std::is_same_v<Type, GnssLocation>) {
            return callback->gnssLocationCb(payload);
        } else if constexpr (std::is_same_v<Type, std::vector<SvInfo>>) {
            return callback->gnssSvStatusCb(payload);
        } else if constexpr (std::is_same_v<Type, Status>) {
            return callback->gnssStatusCb(payload);
        } else {
            return callback->gnssSetCapabilitiesCb(0);
        }
    }, pending.payload);
}

void dispatchCallbacks(const std::shared_ptr<SharedState>& state) {
    for (;;) {
        PendingCallback pending;
        {
            std::unique_lock lock(state->lock);
            state->changed.wait(lock, [&] { return state->shuttingDown || !state->callbacks.empty(); });
            if (state->shuttingDown) return;
            pending = std::move(state->callbacks.front());
            state->callbacks.pop_front();
            if (pending.target != state->registration || pending.target->dead ||
                (pending.generation && *pending.generation != state->generation) ||
                (std::holds_alternative<std::vector<SvInfo>>(pending.payload) && !state->reportSv)) {
                continue;
            }
        }
        auto status = publish(pending);
        if (status.getStatus() == STATUS_DEAD_OBJECT) {
            pending.target->dead = true;
            state->changed.notify_all();
        }
    }
}

bool checkQmi(const char* operation, QmiResult status) {
    if (status.ok()) return true;
    LOG(ERROR) << operation << " transport=" << status.transportError << " result=" << status.result
               << " error=" << status.qmiError;
    return false;
}

struct LocSessionStats {
    uint32_t positions = 0;
    uint32_t positionInProgress = 0;
    uint32_t positionIdMismatch = 0;
    uint32_t locations = 0;
    uint32_t satelliteReports = 0;
    uint32_t satelliteLists = 0;
    uint32_t engineReports = 0;
    uint32_t lastEngineState = 0;
    uint32_t sessionReports = 0;
    uint32_t lastSessionState = 0;
    uint32_t sessionIdMissing = 0;
    uint32_t sessionIdMismatch = 0;
    uint32_t lastMismatchedId = 0;
    uint32_t sessionBeginsQueued = 0;

    void record(const Event& event, uint8_t session, const std::optional<CallbackPayload>& payload) {
        if (const auto* position = std::get_if<Position>(&event.indication)) {
            ++positions;
            positionInProgress += position->sessionStatus == kPositionInProgress;
            if (position->sessionId != session) {
                ++positionIdMismatch;
                lastMismatchedId = position->sessionId;
            }
            locations += payload.has_value();
        } else if (const auto* report = std::get_if<SatelliteReport>(&event.indication)) {
            ++satelliteReports;
            satelliteLists += report->satellites.has_value();
        } else if (const auto* engine = std::get_if<EngineState>(&event.indication)) {
            ++engineReports;
            lastEngineState = engine->state;
        } else if (const auto* fix = std::get_if<SessionState>(&event.indication)) {
            ++sessionReports;
            lastSessionState = fix->state;
            if (!fix->sessionId) {
                ++sessionIdMissing;
            } else if (*fix->sessionId != session) {
                ++sessionIdMismatch;
                lastMismatchedId = *fix->sessionId;
            }
        }
    }

    void log(uint8_t session, bool stopAccepted) const {
        LOG(INFO) << "LOC session summary id=" << unsigned(session) << " stop_accepted=" << stopAccepted
                  << " pos=" << positions << " in_progress=" << positionInProgress
                  << " pos_id_mismatch=" << positionIdMismatch << " locations=" << locations
                  << " sv=" << satelliteReports << " sv_lists=" << satelliteLists
                  << " engine=" << engineReports << " last_engine_state=" << lastEngineState
                  << " session=" << sessionReports << " last_session_state=" << lastSessionState
                  << " session_id_missing=" << sessionIdMissing
                  << " session_id_mismatch=" << sessionIdMismatch << " last_mismatched_id=" << lastMismatchedId
                  << " session_begins_queued=" << sessionBeginsQueued;
    }
};

void navigate(const std::shared_ptr<SharedState>& state, const std::shared_ptr<Registration>& target,
              uint64_t generation, uint8_t session) {
    const auto current = [&] {
        const std::lock_guard lock(state->lock);
        return state->requested && state->generation == generation && !target->dead &&
               !state->shuttingDown;
    };

    LocClient client;
    if (const int error = client.connect()) {
        LOG(ERROR) << "Cannot discover LOC v2: " << error;
        return;
    }
    if (!current() || !checkQmi("LOC REG_EVENTS", client.registerEvents(kEventMask))) return;
    LOG(INFO) << "LOC REG_EVENTS accepted mask=" << kEventMask << " session=" << unsigned(session);
    if (!current()) return;

    std::optional<int64_t> requestedAt;
    timespec now{};
    if (clock_gettime(CLOCK_BOOTTIME, &now) == 0) {
        requestedAt = static_cast<int64_t>(now.tv_sec) * 1'000'000'000LL + now.tv_nsec;
    }
    const auto start = client.startPeriodic(session);
    if (!checkQmi("LOC START", start)) {
        // A lost response can leave an otherwise accepted session active.
        if (start.transportError) checkQmi("LOC cleanup STOP", client.stop(session));
        return;
    }
    LOG(INFO) << "LOC START accepted session=" << unsigned(session);

    SessionStart sessionStart(session, requestedAt);
    LocSessionStats stats;
    std::optional<int64_t> lastFixNs;
    while (current()) {
        Event event{};
        const int error = client.nextEvent(event, 250ms);
        if (error == ETIMEDOUT) continue;
        if (error) {
            LOG(ERROR) << "LOC indication receive failed: " << error;
            break;
        }
        const bool hasRecentFix = lastFixNs && event.elapsedRealtimeNs &&
                                  *event.elapsedRealtimeNs >= *lastFixNs &&
                                  std::chrono::nanoseconds(*event.elapsedRealtimeNs - *lastFixNs) <= 2s;
        auto payload = translate(event, session, hasRecentFix);
        const bool hasValidFix = payload && std::holds_alternative<GnssLocation>(*payload);
        const bool sessionBegan = sessionStart.observe(event, hasValidFix);
        stats.record(event, session, payload);
        if (const auto* position = std::get_if<Position>(&event.indication);
            position && position->sessionId == session) {
            lastFixNs = payload ? event.elapsedRealtimeNs : std::nullopt;
        }
        if (payload) {
            if (const auto* status = std::get_if<Status>(&*payload);
                status && (*status == Status::ENGINE_OFF || *status == Status::SESSION_END)) {
                lastFixNs.reset();
            }
        }
        if (sessionBegan || payload) {
            const std::lock_guard lock(state->lock);
            if (sessionBegan) {
                ++stats.sessionBeginsQueued;
                state->enqueue({target, generation, Status::SESSION_BEGIN});
            }
            if (payload) state->enqueue({target, generation, std::move(*payload)});
        }
    }

    const bool stopAccepted = checkQmi("LOC STOP", client.stop(session));
    stats.log(session, stopAccepted);
    if (stopAccepted) {
        const std::lock_guard lock(state->lock);
        if (state->registration == target && !state->requested && !target->dead && !state->shuttingDown) {
            state->enqueue({target, state->generation, Status::SESSION_END});
        }
    }
}

void runSessions(const std::shared_ptr<SharedState>& state) {
    uint8_t session = 0;
    for (;;) {
        std::unique_lock lock(state->lock);
        state->changed.wait(lock, [&] {
            return state->shuttingDown || (state->requested && state->hasCallback());
        });
        if (state->shuttingDown) return;
        const auto registration = state->registration;
        const auto generation = state->generation;
        lock.unlock();
        if (++session == 0) ++session;
        navigate(state, registration, generation, session);
        lock.lock();
        if (generation == state->generation) state->requested = false;
    }
}

ScopedAStatus unsupported() { return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION); }

class Gnss final : public BnGnss {
  public:
    Gnss() : state_(std::make_shared<SharedState>()), worker_(runSessions, state_),
             dispatcher_(dispatchCallbacks, state_) {}

    ~Gnss() override {
        {
            const std::lock_guard lock(state_->lock);
            state_->shuttingDown = true;
        }
        state_->changed.notify_all();
        worker_.join();
        dispatcher_.join();
    }

    ScopedAStatus setCallback(const std::shared_ptr<IGnssCallback>& callback) override {
        if (!callback) return ScopedAStatus::fromServiceSpecificError(ERROR_INVALID_ARGUMENT);
        auto registration = std::make_shared<Registration>();
        registration->callback = callback;
        registration->state = state_;
        const auto binder = callback->asBinder();
        if (AIBinder_isRemote(binder.get())) {
            registration->deathRecipient.set(AIBinder_DeathRecipient_new(callbackDied));
            if (!registration->deathRecipient.get()) {
                return ScopedAStatus::fromServiceSpecificError(ERROR_GENERIC);
            }
            AIBinder_DeathRecipient_setOnUnlinked(registration->deathRecipient.get(), callbackUnlinked);
            auto* cookie = new std::weak_ptr<Registration>(registration);
            const auto status = AIBinder_linkToDeath(binder.get(), registration->deathRecipient.get(), cookie);
            if (status != STATUS_OK) return ScopedAStatus::fromStatus(status);
        }

        std::shared_ptr<Registration> previous;
        {
            const std::lock_guard lock(state_->lock);
            previous = std::exchange(state_->registration, registration);
            state_->requested = false;
            state_->reportSv = false;
            ++state_->generation;
            state_->callbacks.clear();
            state_->enqueue({registration, std::nullopt, std::monostate{}});
        }
        return ScopedAStatus::ok();
    }

    ScopedAStatus close() override {
        std::shared_ptr<Registration> previous;
        {
            const std::lock_guard lock(state_->lock);
            previous = std::move(state_->registration);
            state_->requested = false;
            state_->reportSv = false;
            ++state_->generation;
            state_->callbacks.clear();
        }
        state_->changed.notify_all();
        return ScopedAStatus::ok();
    }

    ScopedAStatus start() override {
        const std::lock_guard lock(state_->lock);
        if (!state_->hasCallback()) return ScopedAStatus::fromServiceSpecificError(ERROR_GENERIC);
        if (!state_->requested) {
            state_->requested = true;
            ++state_->generation;
            state_->changed.notify_all();
        }
        return ScopedAStatus::ok();
    }

    ScopedAStatus stop() override {
        const std::lock_guard lock(state_->lock);
        if (state_->requested) {
            state_->requested = false;
            ++state_->generation;
            state_->changed.notify_all();
        }
        return ScopedAStatus::ok();
    }

    ScopedAStatus setPositionMode(const PositionModeOptions& options) override {
        if (options.minIntervalMs < 0) return ScopedAStatus::fromServiceSpecificError(ERROR_INVALID_ARGUMENT);
        if (options.mode != GnssPositionMode::STANDALONE ||
            options.recurrence != GnssPositionRecurrence::RECURRENCE_PERIODIC) return unsupported();
        return ScopedAStatus::ok();
    }

    ScopedAStatus startSvStatus() override {
        const std::lock_guard lock(state_->lock);
        if (!state_->hasCallback()) return ScopedAStatus::fromServiceSpecificError(ERROR_GENERIC);
        state_->reportSv = true;
        return ScopedAStatus::ok();
    }

    ScopedAStatus stopSvStatus() override {
        const std::lock_guard lock(state_->lock);
        state_->reportSv = false;
        std::erase_if(state_->callbacks, [](const auto& pending) {
            return std::holds_alternative<std::vector<SvInfo>>(pending.payload);
        });
        return ScopedAStatus::ok();
    }

    ScopedAStatus startNmea() override { return unsupported(); }
    ScopedAStatus stopNmea() override { return unsupported(); }
    ScopedAStatus injectTime(int64_t, int64_t, int32_t) override { return unsupported(); }
    ScopedAStatus injectLocation(const GnssLocation&) override { return unsupported(); }
    ScopedAStatus injectBestLocation(const GnssLocation&) override { return unsupported(); }
    ScopedAStatus deleteAidingData(GnssAidingData) override { return unsupported(); }

    // Android 14's GNSS JNI wraps any successful extension reply as usable.
    ScopedAStatus getExtensionPsds(std::shared_ptr<IGnssPsds>*) override { return unsupported(); }
    ScopedAStatus getExtensionGnssBatching(std::shared_ptr<IGnssBatching>*) override { return unsupported(); }
    ScopedAStatus getExtensionGnssGeofence(std::shared_ptr<IGnssGeofence>*) override { return unsupported(); }
    ScopedAStatus getExtensionGnssNavigationMessage(std::shared_ptr<IGnssNavigationMessageInterface>*) override {
        return unsupported();
    }
    ScopedAStatus getExtensionMeasurementCorrections(
            std::shared_ptr<measurement_corrections::IMeasurementCorrectionsInterface>*) override {
        return unsupported();
    }
    ScopedAStatus getExtensionGnssConfiguration(std::shared_ptr<IGnssConfiguration>*) override { return unsupported(); }
    ScopedAStatus getExtensionGnssMeasurement(std::shared_ptr<IGnssMeasurementInterface>*) override { return unsupported(); }
    ScopedAStatus getExtensionGnssPowerIndication(std::shared_ptr<IGnssPowerIndication>*) override { return unsupported(); }
    ScopedAStatus getExtensionAGnss(std::shared_ptr<IAGnss>*) override { return unsupported(); }
    ScopedAStatus getExtensionAGnssRil(std::shared_ptr<IAGnssRil>*) override { return unsupported(); }
    ScopedAStatus getExtensionGnssDebug(std::shared_ptr<IGnssDebug>*) override { return unsupported(); }
    ScopedAStatus getExtensionGnssVisibilityControl(
            std::shared_ptr<visibility_control::IGnssVisibilityControl>*) override { return unsupported(); }
    ScopedAStatus getExtensionGnssAntennaInfo(std::shared_ptr<IGnssAntennaInfo>*) override { return unsupported(); }

  private:
    const std::shared_ptr<SharedState> state_;
    std::thread worker_;
    std::thread dispatcher_;
};

}  // namespace
}  // namespace v500::gnss

int main() {
    using v500::gnss::Gnss;
    ABinderProcess_setThreadPoolMaxThreadCount(2);
    const auto service = ndk::SharedRefBase::make<Gnss>();
    const std::string instance = std::string(Gnss::descriptor) + "/default";
    if (AServiceManager_addService(service->asBinder().get(), instance.c_str()) != STATUS_OK) {
        LOG(ERROR) << "Cannot register the V500 GNSS HAL";
        return 1;
    }
    ABinderProcess_joinThreadPool();
    return 1;
}
