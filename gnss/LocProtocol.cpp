// SPDX-License-Identifier: Apache-2.0
#include "LocProtocol.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <limits>
#include <type_traits>
#include <utility>

#include <endian.h>
#include <linux/qrtr.h>
#include <poll.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

namespace v500::gnss {
namespace {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

constexpr uint32_t kLocService = 0x10;
constexpr uint32_t kLocVersion = 2;
constexpr uint16_t kRegisterEvents = 0x21;
constexpr uint16_t kStart = 0x22;
constexpr uint16_t kStop = 0x23;
constexpr uint16_t kPositionReport = 0x24;
constexpr uint16_t kSatelliteReport = 0x25;
constexpr uint16_t kEngineState = 0x2b;
constexpr uint16_t kSessionState = 0x2c;
constexpr uint8_t kResponse = 2;
constexpr uint8_t kIndication = 4;
constexpr size_t kQmiHeaderSize = 7;
constexpr size_t kTlvHeaderSize = 3;
constexpr size_t kPeriodicStartSize = (kTlvHeaderSize + 1) + 4 * (kTlvHeaderSize + 4);
constexpr size_t kMaxPendingEvents = 32;
constexpr size_t kMaxSatellites = 80;
constexpr size_t kSatelliteSize = 28;

struct Bytes {
    const uint8_t* data = nullptr;
    size_t size = 0;
};

struct Message {
    uint8_t type;
    uint16_t transaction;
    uint16_t id;
    Bytes payload;
};

template <typename T>
T readLittleEndian(const uint8_t* data) {
    using Bits = std::conditional_t<sizeof(T) == 8, uint64_t, uint32_t>;
    Bits value = 0;
    for (size_t i = 0; i < sizeof(T); ++i) {
        value |= static_cast<Bits>(data[i]) << (8 * i);
    }
    if constexpr (std::is_floating_point_v<T>) {
        T output;
        std::memcpy(&output, &value, sizeof(output));
        return output;
    } else {
        return static_cast<T>(value);
    }
}

void writeLittleEndian(uint8_t* data, size_t size, uint64_t value) {
    for (size_t i = 0; i < size; ++i) {
        data[i] = static_cast<uint8_t>(value >> (8 * i));
    }
}

std::optional<Message> parseMessage(Bytes packet) {
    if (!packet.data || packet.size < kQmiHeaderSize ||
        readLittleEndian<uint16_t>(packet.data + 5) != packet.size - kQmiHeaderSize) {
        return std::nullopt;
    }
    return Message{packet.data[0], readLittleEndian<uint16_t>(packet.data + 1),
                   readLittleEndian<uint16_t>(packet.data + 3),
                   {packet.data + kQmiHeaderSize, packet.size - kQmiHeaderSize}};
}

// All fields consumed here have IDs below 0x40. Skip unknown extension fields.
using Fields = std::array<Bytes, 0x40>;

std::optional<Fields> parseFields(Bytes payload) {
    Fields fields{};
    while (payload.size) {
        if (payload.size < kTlvHeaderSize) {
            return std::nullopt;
        }
        uint8_t id = payload.data[0];
        uint16_t length = readLittleEndian<uint16_t>(payload.data + 1);
        if (length > payload.size - kTlvHeaderSize) {
            return std::nullopt;
        }
        if (id < fields.size()) {
            if (fields[id].data) {
                return std::nullopt;
            }
            fields[id] = {payload.data + kTlvHeaderSize, length};
        }
        payload.data += kTlvHeaderSize + length;
        payload.size -= kTlvHeaderSize + length;
    }
    return fields;
}

template <typename T>
std::optional<T> valueOf(Bytes field) {
    if (field.size != sizeof(T)) {
        return std::nullopt;
    }
    return readLittleEndian<T>(field.data);
}

template <typename T>
std::optional<T> satelliteField(const uint8_t* data, uint32_t valid, unsigned bit) {
    if (!(valid & (1u << bit))) {
        return std::nullopt;
    }
    return readLittleEndian<T>(data);
}

std::optional<Indication> decodeSatellites(const Fields& fields) {
    auto altitude = valueOf<uint8_t>(fields[1]);
    if (!altitude || *altitude > 1) {
        return std::nullopt;
    }
    SatelliteReport report{*altitude != 0, std::nullopt};
    const Bytes list = fields[0x10];
    if (!list.data) {
        return report;
    }
    if (!list.size || list.data[0] > kMaxSatellites ||
        list.size != 1 + list.data[0] * kSatelliteSize) {
        return std::nullopt;
    }
    const auto count = list.data[0];
    auto& satellites = report.satellites.emplace();
    satellites.reserve(count);
    const uint8_t* sv = list.data + 1;
    for (size_t i = 0; i < count; ++i, sv += kSatelliteSize) {
        const uint32_t valid = readLittleEndian<uint32_t>(sv);
        satellites.push_back({satelliteField<uint32_t>(sv + 4, valid, 0),
                              satelliteField<uint16_t>(sv + 8, valid, 1),
                              satelliteField<uint8_t>(sv + 10, valid, 2),
                              satelliteField<uint32_t>(sv + 11, valid, 3),
                              satelliteField<uint8_t>(sv + 15, valid, 4),
                              satelliteField<float>(sv + 16, valid, 5),
                              satelliteField<float>(sv + 20, valid, 6),
                              satelliteField<float>(sv + 24, valid, 7)});
    }
    return Indication{std::move(report)};
}

std::optional<Event> makeEvent(Bytes packet) {
    auto indication = decodeIndication(packet.data, packet.size);
    if (!indication) {
        return std::nullopt;
    }
    std::optional<int64_t> elapsedRealtimeNs;
    timespec now{};
    if (clock_gettime(CLOCK_BOOTTIME, &now) == 0) {
        elapsedRealtimeNs = static_cast<int64_t>(now.tv_sec) * 1'000'000'000LL + now.tv_nsec;
    }
    return Event{std::move(*indication), elapsedRealtimeNs};
}

struct Packet {
    std::array<uint8_t, 3072> data;
    size_t size = 0;
    sockaddr_qrtr sender{};

    Bytes view() const { return {data.data(), size}; }
};

int receivePacket(int fd, Clock::time_point deadline, Packet& packet) {
    pollfd event{fd, POLLIN, 0};
    while (true) {
        auto remaining = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now());
        if (remaining.count() <= 0) {
            return ETIMEDOUT;
        }
        int ready = poll(&event, 1, static_cast<int>(remaining.count()));
        if (ready < 0 && errno == EINTR) {
            continue;
        }
        if (ready <= 0) {
            return ready == 0 ? ETIMEDOUT : errno;
        }
        if (!(event.revents & POLLIN)) {
            return (event.revents & POLLNVAL) ? EBADF : EIO;
        }
        socklen_t length = sizeof(packet.sender);
        ssize_t size = recvfrom(fd, packet.data.data(), packet.data.size(), MSG_DONTWAIT,
                                reinterpret_cast<sockaddr*>(&packet.sender), &length);
        if (size < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) {
            continue;
        }
        if (size < 0) {
            return errno;
        }
        if (length == sizeof(packet.sender) && packet.sender.sq_family == AF_QIPCRTR) {
            packet.size = static_cast<size_t>(size);
            return 0;
        }
    }
}

std::optional<sockaddr_qrtr> serverEvent(const Packet& packet, uint32_t command) {
    if (packet.sender.sq_port != QRTR_PORT_CTRL || packet.size != sizeof(qrtr_ctrl_pkt)) {
        return std::nullopt;
    }
    qrtr_ctrl_pkt event;
    std::memcpy(&event, packet.data.data(), sizeof(event));
    uint32_t port = le32toh(event.server.port);
    if (le32toh(event.cmd) != command || le32toh(event.server.service) != kLocService ||
        (le32toh(event.server.instance) & 0xff) != kLocVersion || !port || port == QRTR_PORT_CTRL) {
        return std::nullopt;
    }
    return sockaddr_qrtr{AF_QIPCRTR, le32toh(event.server.node), port};
}

int sendDatagram(int fd, Bytes message, const sockaddr_qrtr& destination) {
    ssize_t sent = sendto(fd, message.data, message.size, MSG_DONTWAIT,
                          reinterpret_cast<const sockaddr*>(&destination), sizeof(destination));
    if (sent < 0) {
        return errno;
    }
    return static_cast<size_t>(sent) != message.size ? EIO : 0;
}

bool serverRemoved(const Packet& packet, uint32_t node, uint32_t port) {
    auto server = serverEvent(packet, QRTR_TYPE_DEL_SERVER);
    return server && server->sq_node == node && server->sq_port == port;
}

}  // namespace

bool Position::isSatelliteFix() const {
    return sessionStatus == 0 && technologyMask && (*technologyMask & 1u) && latitudeDegrees &&
           longitudeDegrees && std::abs(*latitudeDegrees) <= 90 && std::abs(*longitudeDegrees) <= 180;
}

bool Satellite::isGpsUsedInFix() const {
    // Match the process-status mapping in the V500 14.1 LOC reference.
    return constellation == 1u && svid && *svid >= 1 && *svid <= 32 && processStatus == 3u;
}

std::optional<Indication> decodeIndication(const uint8_t* data, size_t size) {
    auto message = parseMessage({data, size});
    if (!message || message->type != kIndication) {
        return std::nullopt;
    }
    auto fields = parseFields(message->payload);
    if (!fields) {
        return std::nullopt;
    }
    if (message->id == kSatelliteReport) {
        return decodeSatellites(*fields);
    }
    auto status = valueOf<uint32_t>((*fields)[1]);
    if (!status) {
        return std::nullopt;
    }
    switch (message->id) {
        case kPositionReport: {
            auto session = valueOf<uint8_t>((*fields)[2]);
            if (!session) {
                return std::nullopt;
            }
            return Position{*status, *session, valueOf<double>((*fields)[0x10]),
                            valueOf<double>((*fields)[0x11]), valueOf<float>((*fields)[0x12]),
                            valueOf<uint32_t>((*fields)[0x23]), valueOf<uint64_t>((*fields)[0x25])};
        }
        case kEngineState:
            return EngineState{*status};
        case kSessionState:
            return SessionState{*status, valueOf<uint8_t>((*fields)[0x10])};
        default:
            return std::nullopt;
    }
}

LocClient::~LocClient() {
    disconnect();
}

int LocClient::connect() {
    if (fd_ >= 0) {
        return 0;
    }
    fd_ = socket(AF_QIPCRTR, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd_ < 0) {
        return errno;
    }
    sockaddr_qrtr local{};
    socklen_t length = sizeof(local);
    if (getsockname(fd_, reinterpret_cast<sockaddr*>(&local), &length) < 0) {
        const int error = errno;
        disconnect();
        return error;
    }
    local.sq_port = QRTR_PORT_CTRL;
    qrtr_ctrl_pkt lookup{};
    lookup.cmd = htole32(QRTR_TYPE_NEW_LOOKUP);
    lookup.server.service = htole32(kLocService);
    int error = sendDatagram(fd_, {reinterpret_cast<const uint8_t*>(&lookup), sizeof(lookup)}, local);
    const auto deadline = Clock::now() + 20s;
    Packet packet;
    while (!error && !(error = receivePacket(fd_, deadline, packet))) {
        const auto server = serverEvent(packet, QRTR_TYPE_NEW_SERVER);
        if (server && packet.sender.sq_node == local.sq_node) {
            node_ = server->sq_node;
            port_ = server->sq_port;
            return 0;
        }
    }
    disconnect();
    return error;
}

void LocClient::disconnect() {
    if (fd_ >= 0) {
        close(fd_);
        fd_ = -1;
    }
    transaction_ = 0;
    pendingEvents_.clear();
}

QmiResult LocClient::registerEvents(uint64_t mask) {
    return sendRequest(kRegisterEvents, {{1, sizeof(mask), mask}});
}

QmiResult LocClient::start(uint8_t sessionId) {
    return sendRequest(kStart, {{1, sizeof(sessionId), sessionId}});
}

QmiResult LocClient::startPeriodic(uint8_t sessionId, uint32_t minIntervalMs) {
    return sendRequest(kStart, {{1, sizeof(sessionId), sessionId},
                                {0x10, 4, 1},  // Periodic fixes.
                                {0x11, 4, 3},  // High horizontal accuracy.
                                {0x12, 4, 1},  // Intermediate reports on.
                                {0x13, sizeof(minIntervalMs), minIntervalMs}});
}

QmiResult LocClient::stop(uint8_t sessionId) {
    return sendRequest(kStop, {{1, sizeof(sessionId), sessionId}});
}

QmiResult LocClient::sendRequest(uint16_t id, std::initializer_list<RequestField> fields) {
    if (fd_ < 0) {
        return {ENOTCONN};
    }
    std::array<uint8_t, kQmiHeaderSize + kPeriodicStartSize> request{};
    size_t size = kQmiHeaderSize;
    for (const auto& field : fields) {
        if (field.width > sizeof(field.value) || kTlvHeaderSize + field.width > request.size() - size) {
            return {EINVAL};
        }
        request[size] = field.id;
        writeLittleEndian(request.data() + size + 1, 2, field.width);
        writeLittleEndian(request.data() + size + kTlvHeaderSize, field.width, field.value);
        size += kTlvHeaderSize + field.width;
    }
    if (++transaction_ == 0) {
        ++transaction_;
    }
    writeLittleEndian(request.data() + 1, 2, transaction_);
    writeLittleEndian(request.data() + 3, 2, id);
    writeLittleEndian(request.data() + 5, 2, size - kQmiHeaderSize);

    const sockaddr_qrtr peer{AF_QIPCRTR, node_, port_};
    const int sent = sendDatagram(fd_, {request.data(), size}, peer);
    if (sent) {
        return {sent};
    }
    const auto deadline = Clock::now() + 5s;
    Packet packet;
    while (true) {
        if (int error = receivePacket(fd_, deadline, packet)) {
            return {error};
        }
        if (serverRemoved(packet, node_, port_)) {
            disconnect();
            return {ENODEV};
        }
        if (packet.sender.sq_node != node_ || packet.sender.sq_port != port_) {
            continue;
        }
        const auto message = parseMessage(packet.view());
        if (!message) {
            continue;
        }
        if (message->type == kResponse && message->transaction == transaction_ && message->id == id) {
            auto fields = parseFields(message->payload);
            if (!fields || (*fields)[2].size != 4) {
                return {EPROTO};
            }
            const uint8_t* result = (*fields)[2].data;
            return {0, readLittleEndian<uint16_t>(result), readLittleEndian<uint16_t>(result + 2)};
        }
        if (message->type == kIndication) {
            if (auto event = makeEvent(packet.view())) {
                if (pendingEvents_.size() == kMaxPendingEvents) {
                    pendingEvents_.pop_front();
                }
                pendingEvents_.push_back(std::move(*event));
            }
        }
    }
}

int LocClient::nextEvent(Event& event, std::chrono::milliseconds timeout) {
    if (!pendingEvents_.empty()) {
        event = std::move(pendingEvents_.front());
        pendingEvents_.pop_front();
        return 0;
    }
    if (fd_ < 0) {
        return ENOTCONN;
    }
    if (timeout.count() < 0 || timeout.count() > std::numeric_limits<int>::max()) {
        return EINVAL;
    }
    const auto deadline = Clock::now() + timeout;
    Packet packet;
    while (true) {
        if (int error = receivePacket(fd_, deadline, packet)) {
            return error;
        }
        if (serverRemoved(packet, node_, port_)) {
            disconnect();
            return ENODEV;
        }
        if (packet.sender.sq_node == node_ && packet.sender.sq_port == port_) {
            if (auto received = makeEvent(packet.view())) {
                event = std::move(*received);
                return 0;
            }
        }
    }
}

}  // namespace v500::gnss
