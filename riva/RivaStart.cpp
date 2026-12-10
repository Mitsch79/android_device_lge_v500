// SPDX-License-Identifier: Apache-2.0
#define LOG_TAG "V500Riva"

#include <dirent.h>
#include <fcntl.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <memory>
#include <string>
#include <string_view>
#include <thread>

#include <android-base/file.h>
#include <android-base/logging.h>
#include <android-base/properties.h>
#include <android-base/unique_fd.h>

namespace {
using namespace std::chrono_literals;

constexpr char kRemoteprocRoot[] = "/sys/devices/platform/soc/3200800.riva-pil/remoteproc";
constexpr char kWlanPath[] = "/sys/class/net/wlan0";
constexpr char kReadyProperty[] = "vendor.v500.riva.ready";

std::string FindRemoteproc(const std::string& root) {
    const auto closeDir = [](DIR* dir) { closedir(dir); };
    const std::unique_ptr<DIR, decltype(closeDir)> directory(opendir(root.c_str()), closeDir);
    if (!directory) {
        PLOG(ERROR) << "Open Riva remoteproc directory";
        return {};
    }

    constexpr std::string_view prefix = "remoteproc";
    std::string remoteproc;
    while (const dirent* entry = readdir(directory.get())) {
        const std::string_view name = entry->d_name;
        if (!name.starts_with(prefix)) {
            continue;
        }
        const auto index = name.substr(prefix.size());
        if (index.empty() || index.find_first_not_of("0123456789") != std::string_view::npos) {
            continue;
        }
        if (!remoteproc.empty()) {
            LOG(ERROR) << "Multiple Riva remoteproc entries";
            return {};
        }
        remoteproc = root + "/" + std::string(name);
    }
    return remoteproc;
}

bool RequestStart(const std::string& statePath) {
    std::string state;
    if (!android::base::ReadFileToString(statePath, &state)) {
        PLOG(ERROR) << "Read Riva state";
        return false;
    }
    if (state == "running\n") {
        return true;
    }
    if (state != "offline\n") {
        LOG(ERROR) << "Riva is neither offline nor running";
        return false;
    }

    const android::base::unique_fd fd(open(statePath.c_str(), O_WRONLY | O_CLOEXEC | O_NOFOLLOW));
    constexpr std::string_view request = "start\n";
    if (fd < 0 || !android::base::WriteFully(fd, request.data(), request.size())) {
        PLOG(ERROR) << "Start Riva";
        return false;
    }
    return true;
}

bool HasRivaWlan(const std::string& remoteproc, const char* wlanPath) {
    const std::unique_ptr<char, decltype(&free)> path(realpath(wlanPath, nullptr), free);
    return path && std::string_view(path.get()).starts_with(remoteproc + "/");
}

bool WaitForRiva(const std::string& remoteproc, const char* wlanPath) {
    const std::string statePath = remoteproc + "/state";
    if (!RequestStart(statePath)) {
        return false;
    }

    const auto deadline = std::chrono::steady_clock::now() + 12s;
    do {
        std::string state;
        if (!android::base::ReadFileToString(statePath, &state) || state != "running\n") {
            LOG(ERROR) << "Riva failed to reach running state";
            return false;
        }
        if (HasRivaWlan(remoteproc, wlanPath)) {
            return true;
        }
        std::this_thread::sleep_for(250ms);
    } while (std::chrono::steady_clock::now() < deadline);
    LOG(ERROR) << "Riva is running but wlan0 did not appear under it";
    return false;
}

}  // namespace

int main(int, char* argv[]) {
    android::base::InitLogging(argv);
    timespec uptime{};
    if (clock_gettime(CLOCK_BOOTTIME, &uptime) != 0) {
        PLOG(ERROR) << "Read boot uptime";
        return 1;
    }

    // A controlled V500 run succeeded after 204 seconds of uptime. The
    // combined WLAN/Bluetooth run also observed Riva offline for 75 s after Android booted.
    std::this_thread::sleep_for(std::max(75s, 205s - std::chrono::seconds(uptime.tv_sec)));

    const std::string remoteproc = FindRemoteproc(kRemoteprocRoot);
    if (remoteproc.empty() || !WaitForRiva(remoteproc, kWlanPath)) {
        LOG(ERROR) << "Riva readiness could not be confirmed";
        return 1;
    }
    LOG(INFO) << "Riva running with wlan0";
    if (!android::base::SetProperty(kReadyProperty, "1")) {
        LOG(ERROR) << "Publish Riva readiness";
        return 1;
    }
    return 0;
}
