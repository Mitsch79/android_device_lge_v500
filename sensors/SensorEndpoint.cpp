// SPDX-License-Identifier: Apache-2.0
#include "SensorEndpoint.h"

#include <cerrno>
#include <fcntl.h>
#include <fstream>
#include <glob.h>
#include <linux/rpmsg.h>
#include <poll.h>
#include <string>
#include <sys/ioctl.h>
#include <unistd.h>

namespace v500::smgr {
namespace {

constexpr char kClass[] = "/sys/class/rpmsg";
constexpr std::string_view kDspsEdge = "/12000000.remoteproc/";
constexpr char kDspsRemoteproc[] =
        "/sys/devices/platform/soc/12000000.remoteproc/remoteproc/remoteproc[0-9]*";

std::string linkPath(const char* path) {
    std::array<char, 512> link{};
    const auto length = readlink(path, link.data(), link.size());
    if (length < 0 || static_cast<size_t>(length) == link.size()) return {};
    return std::string(link.data(), length);
}

std::vector<std::string> listNodes(const char* pattern) {
    glob_t matches{};
    std::vector<std::string> nodes;
    if (glob(pattern, 0, nullptr, &matches) == 0) {
        for (size_t i = 0; i < matches.gl_pathc; i++) nodes.emplace_back(matches.gl_pathv[i]);
    }
    globfree(&matches);
    return nodes;
}

}  // namespace

SensorEndpoint::~SensorEndpoint() {
    if (fd >= 0) {
        ioctl(fd, RPMSG_DESTROY_EPT_IOCTL);
        close(fd);
    }
}

bool SensorEndpoint::startDsps() {
    const auto nodes = listNodes(kDspsRemoteproc);
    if (nodes.size() != 1) return false;
    const auto& node = nodes.front();
    std::string name;
    if (!(std::ifstream(node + "/name") >> name) || name != "apq8064-dsps") return false;

    const auto statePath = node + "/state";
    std::string state;
    if (!(std::ifstream(statePath) >> state)) return false;
    if (state == "running") return true;
    if (state != "offline") return false;

    const int control = open(statePath.c_str(), O_WRONLY | O_CLOEXEC);
    if (control < 0) return false;
    constexpr std::string_view command = "start";
    const auto written = write(control, command.data(), command.size());
    close(control);
    return written == static_cast<ssize_t>(command.size());
}

bool SensorEndpoint::hasWakeIrq() const {
    const auto nodes = listNodes(std::string(kDspsRemoteproc).append("/*:smd-edge/power/wakeup").c_str());
    if (nodes.size() != 1) return false;
    std::string state;
    return (std::ifstream(nodes.front()) >> state) && state == "enabled";
}

bool SensorEndpoint::connect() {
    if (fd >= 0) return true;
    std::string path;
    for (const auto& ctrl : listNodes("/sys/class/rpmsg/rpmsg_ctrl[0-9]*")) {
        if (linkPath(ctrl.c_str()).find(kDspsEdge) == std::string::npos) continue;
        if (!path.empty()) return false;
        path = ctrl;
    }
    if (path.empty()) return false;

    const std::string controller = path.substr(sizeof(kClass));
    const std::string node = "/dev/" + controller;
    const int control = open(node.c_str(), O_RDWR | O_CLOEXEC);
    if (control < 0) return false;
    rpmsg_endpoint_info info{"SENSOR", RPMSG_ADDR_ANY, RPMSG_ADDR_ANY};
    const int result = ioctl(control, RPMSG_CREATE_EPT_IOCTL, &info);
    close(control);
    if (result < 0) return false;

    const std::string parent = "/" + controller + "/";
    for (unsigned int attempt = 0; attempt < 20; ++attempt) {
        for (const auto& endpoint : listNodes("/sys/class/rpmsg/rpmsg[0-9]*")) {
            if (linkPath(endpoint.c_str()).find(parent) == std::string::npos) continue;
            std::string name;
            std::ifstream(endpoint + "/name") >> name;
            if (name != "SENSOR") continue;
            const auto endpointNode = "/dev/" + endpoint.substr(sizeof(kClass));
            fd = open(endpointNode.c_str(), O_RDWR | O_CLOEXEC | O_NONBLOCK);
            if (fd >= 0) return true;
        }
        usleep(100000);
    }
    return false;
}

bool SensorEndpoint::send(std::span<const uint8_t> packet) {
    ssize_t count;
    do {
        count = write(fd, packet.data(), packet.size());
    } while (count < 0 && errno == EINTR);
    return count == static_cast<ssize_t>(packet.size());
}

int SensorEndpoint::waitForMessage(int timeoutMs) {
    pollfd listener{fd, POLLIN, 0};
    const int result = poll(&listener, 1, timeoutMs);
    if (result < 0 && errno == EINTR) return 0;
    if (result <= 0) return result;
    return listener.revents & POLLIN ? 1 : -1;
}

int SensorEndpoint::receive(std::span<uint8_t> packet, int timeoutMs) {
    const int result = waitForMessage(timeoutMs);
    if (result <= 0) return result;
    const ssize_t count = read(fd, packet.data(), packet.size());
    return count < 0 && (errno == EINTR || errno == EAGAIN) ? 0 : static_cast<int>(count);
}

}  // namespace v500::smgr
