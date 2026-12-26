#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace quark_fullhd60_ae {

constexpr uint32_t kFrameMask = 0x00ffffffu;
constexpr uint32_t kUpdateInterval = 60;
constexpr int64_t kFrameDurationNs = 16666667;

struct Exposure {
    bool active = false;
    uint32_t changed_at = 0;
    int64_t time_ns = 8000000;
    int32_t gain = 16;
};

inline unsigned sample_luma(const uint8_t* plane, std::size_t stride,
        unsigned width, unsigned height) {
    constexpr unsigned columns = 16;
    constexpr unsigned rows = 9;
    unsigned sum = 0;
    for (unsigned row = 0; row < rows; ++row) {
        const unsigned y = (2 * row + 1) * height / (2 * rows);
        const auto* line = plane + y * stride;
        for (unsigned col = 0; col < columns; ++col) {
            const unsigned x = (2 * col + 1) * width / (2 * columns);
            sum += line[x];
        }
    }
    return (sum + rows * columns / 2) / (rows * columns);
}

inline uint32_t pack_sample(uint32_t frame, unsigned luma) {
    // Leave zero available for 'no sample', including frames with black luma.
    return ((frame & kFrameMask) << 8) | std::max(1u, luma);
}

inline Exposure next_exposure(Exposure current, uint32_t frame, uint32_t sample, bool locked) {
    if (!current.active) {
        current.active = true;
        current.changed_at = frame;
        return current;
    }

    const uint32_t elapsed = frame - current.changed_at;
    const uint32_t age = (frame - (sample >> 8)) & kFrameMask;
    if (locked || sample == 0 || elapsed < kUpdateInterval || age == 0 ||
            age >= elapsed || age >= kUpdateInterval) return current;

    // Video-range luma has its black level at 16. Stay within the tested
    // legacy gain range and leave headroom inside the 60 fps sensor period.
    constexpr int target = 84;
    constexpr int deadband = 9;
    const int level = std::max(1, static_cast<int>(sample & 255u) - 16);
    if (level >= target - deadband && level <= target + deadband) return current;

    constexpr int64_t step_ns = 250000;
    constexpr int64_t min_ns = 1000000;
    constexpr int64_t max_ns = 15000000;
    const int ratio = std::max(205, std::min(320, (target * 256 + level / 2) / level));
    const int64_t desired = (current.time_ns * current.gain * ratio + 128) / 256;
    const int64_t step_at_gain = step_ns * current.gain;
    const int64_t time_ns = std::max(min_ns, std::min(max_ns,
            (desired + step_at_gain / 2) / step_at_gain * step_ns));
    const int32_t gain = static_cast<int32_t>(std::max(int64_t{4}, std::min(int64_t{32},
            (desired + time_ns / 2) / time_ns)));
    if (current.time_ns != time_ns || current.gain != gain) {
        current.time_ns = time_ns;
        current.gain = gain;
        current.changed_at = frame;
    }
    return current;
}

}  // namespace quark_fullhd60_ae
