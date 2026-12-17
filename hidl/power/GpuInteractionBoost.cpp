/* SPDX-License-Identifier: Apache-2.0 */
#include "GpuInteractionBoost.h"

#include <algorithm>
#include <android-base/file.h>
#include <android-base/strings.h>
#include <android-base/unique_fd.h>
#include <binder/IServiceManager.h>
#include <fcntl.h>
#include <gui/ISurfaceComposer.h>
#include <string>
#include <ui/DisplayState.h>
#include <utils/String16.h>

namespace aidl::android::hardware::power::impl {
namespace {

using namespace std::chrono_literals;
namespace platform = ::android;

constexpr char kGpuFloor[] =
        "/sys/devices/fdb00000.qcom,kgsl-3d0/devfreq/fdb00000.qcom,kgsl-3d0/min_freq";
constexpr char kIdleFloor[] = "240000000";
constexpr char kBoostFloor[] = "389000000";
constexpr auto kInteractionWindow = 350ms;
constexpr auto kRestoreRetry = 100ms;

bool is1440p() {
    auto manager = platform::defaultServiceManager();
    if (!manager) return false;
    auto composer = platform::interface_cast<platform::ISurfaceComposer>(
            manager->checkService(platform::String16("SurfaceFlinger")));
    if (!composer) return false;
    auto display = composer->getInternalDisplayToken();
    platform::ui::DisplayState state;
    if (!display || composer->getDisplayState(display, &state) != platform::NO_ERROR) {
        return false;
    }
    const auto width = state.viewport.getWidth();
    const auto height = state.viewport.getHeight();
    return (width == 1440 && height == 2560) || (width == 2560 && height == 1440);
}

bool readFloor(std::string* floor) {
    if (!platform::base::ReadFileToString(kGpuFloor, floor)) return false;
    *floor = platform::base::Trim(*floor);
    return true;
}

bool writeFloor(const char* floor) {
    platform::base::unique_fd fd(open(kGpuFloor, O_WRONLY | O_CLOEXEC));
    return fd.ok() && platform::base::WriteStringToFd(floor, fd);
}

}  // namespace

GpuInteractionBoost::GpuInteractionBoost()
      : worker_(&GpuInteractionBoost::restoreWhenIdle, this) {}

GpuInteractionBoost::~GpuInteractionBoost() {
    {
        std::lock_guard lock(mutex_);
        stop_ = true;
    }
    changed_.notify_one();
    worker_.join();
}

void GpuInteractionBoost::hint(int32_t durationMs) {
    const auto now = Clock::now();
    // Keep the expiry worker independent of compositor Binder latency.
    const bool boost = durationMs >= 0 && is1440p();
    const auto duration = durationMs > 0
            ? std::min(std::chrono::milliseconds(durationMs), kInteractionWindow)
            : kInteractionWindow;
    const auto until = now + duration;

    std::lock_guard lock(mutex_);
    if (!boost || !interactive_) {
        deadline_ = {};
        changed_.notify_one();
        return;
    }
    if (Clock::now() >= until) return;

    std::string floor;
    if (!readFloor(&floor)) return;
    if (ownsFloor_ && floor != kBoostFloor) {
        ownsFloor_ = false;
        return;
    }
    if (!ownsFloor_) {
        if (floor != kIdleFloor || !writeFloor(kBoostFloor)) return;
        ownsFloor_ = true;
    }
    deadline_ = std::max(deadline_, until);
    changed_.notify_one();
}

void GpuInteractionBoost::setInteractive(bool enabled) {
    std::lock_guard lock(mutex_);
    interactive_ = enabled;
    if (!enabled) {
        deadline_ = {};
        changed_.notify_one();
    }
}

bool GpuInteractionBoost::restoreFloor() {
    if (!ownsFloor_) return true;
    std::string floor;
    if (!readFloor(&floor) || (floor == kBoostFloor && !writeFloor(kIdleFloor))) {
        return false;
    }
    ownsFloor_ = false;
    return true;
}

void GpuInteractionBoost::restoreWhenIdle() {
    std::unique_lock lock(mutex_);
    while (!stop_) {
        if (!ownsFloor_) {
            changed_.wait(lock);
        } else if (Clock::now() < deadline_) {
            // Copy the deadline before releasing the mutex inside wait_until.
            const auto deadline = deadline_;
            changed_.wait_until(lock, deadline);
        } else if (!restoreFloor()) {
            changed_.wait_for(lock, kRestoreRetry);
        }
    }
    restoreFloor();
}

}  // namespace aidl::android::hardware::power::impl
