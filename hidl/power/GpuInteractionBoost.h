/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>

namespace aidl::android::hardware::power::impl {

class GpuInteractionBoost {
  public:
    GpuInteractionBoost();
    ~GpuInteractionBoost();

    void hint(int32_t durationMs);
    void setInteractive(bool enabled);

  private:
    using Clock = std::chrono::steady_clock;

    void restoreWhenIdle();
    bool restoreFloor();

    std::mutex mutex_;
    std::condition_variable changed_;
    Clock::time_point deadline_{};
    bool interactive_ = true;
    bool ownsFloor_ = false;
    bool stop_ = false;
    std::thread worker_;
};

}  // namespace aidl::android::hardware::power::impl
