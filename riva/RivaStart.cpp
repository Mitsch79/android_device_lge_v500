// SPDX-License-Identifier: Apache-2.0
#define LOG_TAG "V500Riva"

#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>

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
constexpr char kHciPath[] = "/sys/class/bluetooth/hci0";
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

bool HasRivaChild(const std::string& remoteproc, const char* node) {
    const std::unique_ptr<char, decltype(&free)> path(realpath(node, nullptr), free);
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
        if (HasRivaChild(remoteproc, wlanPath)) {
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
    // Firmware is built into the kernel. Do not wait for Android services
    // which themselves need the controller created by the WCNSS driver.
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
    // WLAN registration and Bluetooth probe are independent. Failure of
    // Bluetooth must not hold back WLAN or the GNSS file service.
    const auto deadline = std::chrono::steady_clock::now() + 12s;
    while (!HasRivaChild(remoteproc, kHciPath)) {
        if (std::chrono::steady_clock::now() >= deadline) {
            LOG(ERROR) << "Riva Bluetooth controller hci0 did not register";
            return 1;
        }
        std::this_thread::sleep_for(100ms);
    }
    LOG(INFO) << "Riva Bluetooth controller hci0 registered";
    return 0;
}
