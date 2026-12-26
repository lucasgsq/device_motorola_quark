#pragma once

#define QUARK_FHD60_MAILBOX "/data/cam/quark-hal3-fhd60.ae"

#ifdef __cplusplus
#include <cerrno>
#include <cstdint>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

namespace quark_fhd60 {

constexpr unsigned kMode = 0x8002;
constexpr unsigned kFrameLines = 1632;
constexpr unsigned kLineClocks = 5560;
constexpr unsigned kPixelClock = 544000000;
constexpr unsigned kFramePeriodNs = 16680000;
constexpr unsigned kNativeWarmupFrames = 48;

inline uint32_t pack(unsigned sequence, int64_t ns, int gain) {
    if (ns < 1000000 || ns > 15000000 || gain < 4 || gain > 32) return 0;
    const unsigned lines = (ns * kPixelClock / 1000 + uint64_t(kLineClocks) * 500000) /
            (uint64_t(kLineClocks) * 1000000);
    return ((sequence & 0xffffu) << 16) | (lines << 5) | (gain - 4);
}

inline unsigned lines(uint32_t value) { return (value >> 5) & 0x7ff; }
inline unsigned gain(uint32_t value) { return (value & 31) + 4; }
inline bool valid(uint32_t value) {
    return lines(value) >= 4 && lines(value) <= kFrameLines - 8 && gain(value) <= 32;
}
inline unsigned sensorGain(uint32_t value) {
    const auto quarters = gain(value);
    return 256 - (1024 + quarters / 2) / quarters;
}

class ExposureSession {
public:
    ExposureSession() = default;
    ~ExposureSession() { reset(); }
    ExposureSession(const ExposureSession&) = delete;
    ExposureSession& operator=(const ExposureSession&) = delete;

    bool start() {
        reset();
        fd_ = open(QUARK_FHD60_MAILBOX, O_RDWR | O_CLOEXEC | O_NOFOLLOW);
        uint32_t empty = 0;
        if (fd_ >= 0 && flock(fd_, LOCK_EX | LOCK_NB) == 0 &&
                pwrite(fd_, &empty, sizeof(empty), 0) == sizeof(empty)) return true;
        reset();
        return false;
    }

    bool send(unsigned frame, int64_t exposure, int sensor_gain) const {
        const uint32_t value = pack(frame, exposure, sensor_gain);
        return fd_ >= 0 && valid(value) && pwrite(fd_, &value, sizeof(value), 0) == sizeof(value);
    }

    void swap(ExposureSession& other) {
        const int old = fd_;
        fd_ = other.fd_;
        other.fd_ = old;
    }

    bool active() const { return fd_ >= 0; }

    void reset() {
        if (fd_ < 0) return;
        close(fd_);
        fd_ = -1;
    }

private:
    int fd_ = -1;
};

} // namespace quark_fhd60
#endif
