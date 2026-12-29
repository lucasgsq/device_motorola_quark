#pragma once

#include "FrontVideoScope.h"

#include <cstdint>
#include <cstring>
#include <dlfcn.h>
#include <link.h>

namespace quark_hd60 {

constexpr unsigned kOperationMode = 0x8001;
constexpr unsigned kLabOperationMode120 = 0x8003;
constexpr uintptr_t kMarkerOffset = 0x79e98;
constexpr uintptr_t kStateOffset = 0x7e244;

using ConfigureStreams = int (*)(const camera3_device_t*, camera3_stream_configuration_t*);

inline unsigned* queueState(ConfigureStreams configure_streams) {
    if (!configure_streams) return nullptr;

    struct Layout {
        uintptr_t entry;
        unsigned* state = nullptr;
    } layout{reinterpret_cast<uintptr_t>(configure_streams) & ~uintptr_t{1}};
    dl_iterate_phdr([](dl_phdr_info* image, size_t, void* argument) {
        auto& layout = *static_cast<Layout*>(argument);
        const uintptr_t base = image->dlpi_addr;
        if (layout.entry < base) return 0;
        const uintptr_t entry_offset = layout.entry - base;
        bool owns_entry = false;
        bool has_marker = false;
        bool has_state = false;
        bool state_in_relro = false;
        for (unsigned i = 0; i < image->dlpi_phnum; ++i) {
            const auto& segment = image->dlpi_phdr[i];
            const auto contains = [&segment](uintptr_t offset, size_t bytes) {
                return offset >= segment.p_vaddr && bytes <= segment.p_memsz &&
                        offset - segment.p_vaddr <= segment.p_memsz - bytes;
            };
            if (segment.p_type == PT_GNU_RELRO) {
                state_in_relro |= contains(kStateOffset, sizeof(unsigned));
                continue;
            }
            if (segment.p_type != PT_LOAD) continue;
            if ((segment.p_flags & (PF_R | PF_X)) == (PF_R | PF_X)) {
                owns_entry |= contains(entry_offset, 1);
                has_marker |= contains(kMarkerOffset, sizeof("QHD60V1"));
            }
            if (segment.p_flags & PF_W)
                has_state |= contains(kStateOffset, sizeof(unsigned));
        }
        if (!owns_entry) return 0;
        if (has_marker && has_state && !state_in_relro &&
                std::memcmp(reinterpret_cast<const void*>(base + kMarkerOffset),
                            "QHD60V1", sizeof("QHD60V1")) == 0)
            layout.state = reinterpret_cast<unsigned*>(base + kStateOffset);
        return 1;
    }, &layout);
    return layout.state;
}

class Scope {
public:
    Scope() = default;
    Scope(bool enabled, ConfigureStreams configure_streams, unsigned queue = 1, bool hd120 = false)
            : signal_(enabled, QUARK_HD60_SCOPE),
              hd120_signal_(enabled && hd120, QUARK_HD60_SCOPE, quark_front_scope::kHd120Byte) {
        if (!signal_.active() || (hd120 && !hd120_signal_.active())) {
            reset();
            return;
        }
        state_ = queueState(configure_streams);
        if (state_)
            __atomic_store_n(state_, queue, __ATOMIC_RELEASE);
        else
            reset();
    }

    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
    ~Scope() { reset(); }

    bool active() const { return state_ != nullptr; }

    bool acquireSensorTiming() {
        sensor_timing_fd_ = open("/dev/quark_imx220_hd60", O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
        return sensor_timing_fd_ >= 0;
    }

    void releaseSensorTiming() {
        if (sensor_timing_fd_ >= 0) {
            close(sensor_timing_fd_);
            sensor_timing_fd_ = -1;
        }
    }

    void swap(Scope& other) {
        signal_.swap(other.signal_);
        hd120_signal_.swap(other.hd120_signal_);
        const int sensor_timing_fd = sensor_timing_fd_;
        sensor_timing_fd_ = other.sensor_timing_fd_;
        other.sensor_timing_fd_ = sensor_timing_fd;
        auto* old = state_;
        state_ = other.state_;
        other.state_ = old;
    }

    void reset() {
        if (state_) __atomic_store_n(state_, 0u, __ATOMIC_RELEASE);
        state_ = nullptr;
        releaseSensorTiming();
        hd120_signal_.reset();
        signal_.reset();
    }

private:
    quark_front_scope::Signal signal_;
    quark_front_scope::Signal hd120_signal_;
    int sensor_timing_fd_ = -1;
    unsigned* state_ = nullptr;
};

}  // namespace quark_hd60
