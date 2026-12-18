#pragma once

#include "../hal3-integration/FrontVideoScope.h"
#include <android/log.h>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <mutex>

namespace quark_front_vfe {

using Ioctl = int (*)(int, int, ...);

struct AxiConfig {
    uint8_t count;
    uint8_t padding[3];
    uint32_t handles[7];
    uint32_t command;
};

static_assert(sizeof(AxiConfig) == 36, "Quark ARM32 AXI configuration ABI");

constexpr uint32_t kRequestStream = 0xc08456c4u;
constexpr uint32_t kConfigureStream = 0xc02456c5u;
constexpr uint32_t kReleaseStream = 0xc00456c6u;
constexpr uint32_t kStart = 1;
constexpr uint32_t kStopImmediately = 2;
constexpr unsigned kStreams = 7;
constexpr int kFileDescriptors = 256;

struct Stream {
    uint32_t handle = 0;
    uint32_t session = 0;
    uint32_t source = 0;
    bool active = false;
    bool stoppedWithPeer = false;
};

inline Stream* findStream(Stream* streams, uint32_t handle) {
    const unsigned index = handle & 0xffu;
    if (!handle || index >= kStreams || streams[index].handle != handle) return nullptr;
    return &streams[index];
}

inline int configureAxi(Ioctl real, int fd, int request, void* arg, Stream* streams) {
    const auto& config = *static_cast<const AxiConfig*>(arg);
    auto* first = config.count == 1 ? findStream(streams, config.handles[0]) : nullptr;
    if (first && config.command == kStopImmediately) {
        // The successful combined ioctl already performed this hardware stop.
        // Keep the vendor release/cleanup sequence for both handles intact.
        if (first->stoppedWithPeer) {
            first->stoppedWithPeer = false;
            return 0;
        }
        if (first->active && first->source < 2 &&
                (quark_front_scope::held(QUARK_FRONT_AXI_SCOPE) ||
                 quark_front_scope::held(QUARK_FRONT_VIDEO_SCOPE))) {
            Stream* peer = nullptr;
            unsigned activeCount = 0;
            for (unsigned i = 0; i < kStreams; ++i) {
                if (!streams[i].active) continue;
                ++activeCount;
                if (&streams[i] != first) peer = &streams[i];
            }
            if (activeCount == 2 && peer && peer->source < 2 && peer->session == first->session) {
                auto pair = config;
                pair.count = 2;
                pair.handles[1] = peer->handle;
                const int result = real(fd, request, &pair);
                const int saved = errno;
                if (result == 0) {
                    first->active = false;
                    peer->active = false;
                    peer->stoppedWithPeer = true;
                }
                __android_log_print(ANDROID_LOG_INFO, "QuarkHal3DaemonAdapter",
                                    "quark_hal3_front_pair_stop rc=%d", result);
                errno = saved;
                return result;
            }
        }
    }

    const int result = real(fd, request, arg);
    if (result == 0 && config.count <= kStreams) {
        for (unsigned i = 0; i < config.count; ++i) {
            auto* stream = findStream(streams, config.handles[i]);
            if (!stream) continue;
            stream->active = config.command == kStart;
            stream->stoppedWithPeer = false;
        }
    }
    return result;
}

inline int trackAxi(Ioctl real, int fd, int request, void* arg) {
    static std::mutex mutex;
    static Stream ledger[kFileDescriptors][kStreams];
    std::lock_guard<std::mutex> guard(mutex);
    Stream* streams = ledger[fd];
    const auto command = static_cast<uint32_t>(request);
    if (command == kConfigureStream) return configureAxi(real, fd, request, arg, streams);

    const int result = real(fd, request, arg);
    if (result != 0) return result;
    const auto* words = static_cast<const uint32_t*>(arg);
    if (command == kRequestStream) {
        const uint32_t handle = words[32];
        const unsigned index = handle & 0xffu;
        if (handle && index < kStreams) {
            streams[index] = Stream{};
            streams[index].handle = handle;
            streams[index].session = words[0];
            streams[index].source = words[4];
        }
    } else if (auto* stream = findStream(streams, words[0])) {
        *stream = Stream{};
    }
    return result;
}

struct SensorRegister {
    uint16_t address;
    uint16_t value;
    uint32_t delay;
};
struct SensorTable {
    SensorRegister* rows;
    uint16_t count;
    uint32_t addressType;
    uint32_t dataType;
    uint16_t delay;
};

static_assert(sizeof(SensorRegister) == 8 && sizeof(SensorTable) == 20,
              "Quark ARM32 sensor table ABI");

inline int limitFrontFrame(Ioctl real, int fd, int request, void* arg, unsigned int size) {
    const auto* cfg = static_cast<const uint32_t*>(arg);
    if (cfg[0] != 2)
        return real(fd, request, arg);

    const auto* table = reinterpret_cast<const SensorTable*>(static_cast<uintptr_t>(cfg[1]));
    if (!table || !table->rows || table->count != 3 ||
            table->addressType != 2 || table->dataType != 2)
        return real(fd, request, arg);

    int frame = -1;
    int coarse = -1;
    for (int i = 0; i < 3; ++i) {
        if (table->rows[i].address == 0x0340) frame = i;
        if (table->rows[i].address == 0x0202) coarse = i;
    }
    if (frame < 0 || coarse < 0 || table->rows[frame].value != 0xfffe ||
            table->rows[coarse].value == 0 || table->rows[coarse].value >= 0xfffe ||
            !quark_front_scope::held(QUARK_FRONT_VIDEO_SCOPE))
        return real(fd, request, arg);

    // AR0261 1080p mode specifies 1114 frame lines. Undo the outlier only.
    constexpr unsigned kFrameLines = 1114;
    constexpr unsigned kMaxCoarse = kFrameLines - 4;
    SensorRegister rows[3] = {table->rows[0], table->rows[1], table->rows[2]};
    auto adjusted = *table;
    adjusted.rows = rows;
    rows[frame].value = kFrameLines;
    if (rows[coarse].value > kMaxCoarse) rows[coarse].value = kMaxCoarse;

    uint32_t copy[64];
    std::memcpy(copy, arg, size);
    copy[1] = reinterpret_cast<uintptr_t>(&adjusted);
    const int result = real(fd, request, copy);
    const int saved = errno;
    static std::atomic<unsigned> logged{0};
    if (logged.fetch_add(1, std::memory_order_relaxed) < 8 || result != 0) {
        __android_log_print(ANDROID_LOG_INFO, "QuarkHal3DaemonAdapter",
                            "quark_hal3_front_video_frame_lines=%u rc=%d", kFrameLines, result);
    }
    errno = saved;
    return result;
}

inline int ioctl(Ioctl real, int fd, int request, void* arg) {
    const auto command = static_cast<uint32_t>(request);
    if (arg && fd >= 0 && fd < kFileDescriptors &&
            (command == kRequestStream || command == kConfigureStream || command == kReleaseStream))
        return trackAxi(real, fd, request, arg);

    const unsigned size = (command >> 16) & 0x3fffu;
    if (arg && (command & 0xffffu) == 0x56c1u && size >= 64 && size <= 256)
        return limitFrontFrame(real, fd, request, arg, size);

    return real(fd, request, arg);
}

}  // namespace quark_front_vfe
