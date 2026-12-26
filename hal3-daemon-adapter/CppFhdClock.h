#pragma once

#include "../hal3-integration/FrontVideoScope.h"
#include "../hal3-integration/FullHd60Session.h"
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <dlfcn.h>
#include <android/log.h>
#include <memory>
#include <mutex>
#include <new>
#include <pthread.h>

namespace quark_cpp_fhd {

using Ioctl = int (*)(int, int, ...);
using Report = void (*)(bool, int);

constexpr uint32_t kConfigureFrame = 0xc01056c0u;
constexpr uint32_t kGetInstance = 0xc01056c2u;
constexpr uint32_t kDequeueStream = 0xc01056c7u;
constexpr uint32_t kSetClock = 0xc01056d0u;
constexpr uint32_t kDetach = 0xc01056d3u;
constexpr uint32_t kFrameSize = 152;
constexpr uint32_t kLowRate = 133330000;
constexpr uint32_t kNominalRate = 266670000;

struct Control {
    uint32_t id;
    uint32_t length;
    int32_t transaction;
    void* data;
};

struct Clock {
    uint32_t rate;
    uint32_t padding;
    uint64_t averageBandwidth;
    uint64_t instantaneousBandwidth;
};

static_assert(sizeof(void*) == 4 && sizeof(Control) == 16 &&
              offsetof(Control, data) == 12 && sizeof(Clock) == 24 &&
              offsetof(Clock, averageBandwidth) == 8, "Quark ARM32 CPP ioctl ABI");

inline bool handles(uint32_t command) {
    return command == kConfigureFrame || command == kGetInstance ||
           command == kDequeueStream || command == kSetClock || command == kDetach;
}

inline bool recorderHeld(const char* path) {
    constexpr int kGetRecorderLease = 36;  // F_OFD_GETLK
    constexpr off_t kRecorderByte = 1;
    const int saved = errno;
    const int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    bool active = false;
    if (fd >= 0) {
        struct flock64 lease{};
        lease.l_type = F_WRLCK;
        lease.l_whence = SEEK_SET;
        lease.l_start = kRecorderByte;
        lease.l_len = 1;
        active = fcntl(fd, kGetRecorderLease, &lease) == 0 &&
                lease.l_type == F_RDLCK && lease.l_pid == -1;
        close(fd);
    }
    errno = saved;
    return active;
}

inline bool recording() {
    // The recorder and camera hold independent locks on the existing map.
    // A prepared encoder surface by itself never requests the clock.
    const char* path = std::getenv("QUARK_HAL3_REQUEST_MAP_PATH");
    return quark_front_scope::held(QUARK_HD60_SCOPE) ||
            (path && recorderHeld(path) && quark_front_scope::held(path));
}

inline void renewHighRateCpuVote() {
    // Called with the CPP state locked. Use the stock Quick profile resource
    // during a high-rate camera session, with a short daemon-side expiry.
    static auto nextCheck = std::chrono::steady_clock::time_point{};
    static int handle = 0;
    const auto now = std::chrono::steady_clock::now();
    if (now < nextCheck) return;
    nextCheck = now + std::chrono::milliseconds(500);
    if (!quark_front_scope::held(QUARK_HD60_SCOPE)) {
        handle = 0;
        return;
    }
    using Acquire = int (*)(int, int, int*, int);
    static void* const library = dlopen("/vendor/lib/libqc-opt.so", RTLD_NOW | RTLD_LOCAL);
    static auto acquire = library ? reinterpret_cast<Acquire>(dlsym(library, "perf_lock_acq")) : nullptr;
    if (!acquire) return;
    int minimumCpus = 0x703;  // CPUS_ONLINE_MIN_3 in the Quark Power HAL.
    const int nextHandle = acquire(handle, 1150, &minimumCpus, 1);
    if (handle == 0 && nextHandle > 0)
        __android_log_print(ANDROID_LOG_INFO, "QuarkCamera", "quark_hfr_cpu_vote active");
    handle = nextHandle > 0 ? nextHandle : 0;
}

struct Vote {
    uint32_t id = 0;
    Clock native{};
    bool cpp = false;
    bool promoted = false;
    bool defer = false;
    uint64_t serial = 0;
    std::chrono::steady_clock::time_point lastFrame{};
};

struct State {
    static constexpr unsigned kDescriptors = 256;
    std::mutex mutex;
    Vote descriptors[kDescriptors];
    uint64_t serial = 0;
};

inline State& state() {
    // Deliberately daemon-lifetime storage, also used by the restore thread.
    static auto* value = new State{};
    return *value;
}

inline void update(Ioctl real, int fd, Vote& vote, bool promote, Report report) {
    auto settings = vote.native;
    if (promote) settings.rate = quark_front_scope::held(QUARK_FHD60_MAILBOX) ? 320000000 : kNominalRate;
    Control envelope{vote.id, sizeof(settings), 0, &settings};
    const int result = real(fd, static_cast<int>(kSetClock), &envelope);
    if (!result) vote.promoted = promote;
    if (result && promote) vote.defer = true;
    report(promote, result);
}

struct Restore {
    int fd;
    int pinned;
    uint64_t serial;
    Ioctl real;
    Report report;
};

inline void* restoreOnIdle(void* raw) {
    std::unique_ptr<Restore> ticket(static_cast<Restore*>(raw));
    auto& shared = state();
    for (;;) {
        usleep(40000);
        std::lock_guard<std::mutex> guard(shared.mutex);
        auto& vote = shared.descriptors[ticket->fd];
        if (vote.serial != ticket->serial || !vote.promoted) break;
        const bool idle = std::chrono::steady_clock::now() - vote.lastFrame >=
                std::chrono::milliseconds(200);
        if (!idle && recording()) continue;
        update(ticket->real, ticket->pinned, vote, false, ticket->report);
        // An ioctl error must not keep a closed CPP session pinned indefinitely.
        if (vote.promoted) vote.defer = true;
        break;
    }
    close(ticket->pinned);
    return nullptr;
}

inline void armRestore(State& shared, Vote& vote, int fd, Ioctl real, Report report) {
    const int pinned = fcntl(fd, F_DUPFD_CLOEXEC, 0);
    if (pinned >= 0) {
        vote.serial = ++shared.serial;
        auto* ticket = new (std::nothrow) Restore{fd, pinned, vote.serial, real, report};
        pthread_t thread;
        if (ticket && pthread_create(&thread, nullptr, restoreOnIdle, ticket) == 0) {
            pthread_detach(thread);
            return;
        }
        delete ticket;
        close(pinned);
    }
    update(real, fd, vote, false, report);
    vote.defer = true;
}

inline int ioctl(Ioctl real, int fd, int request, void* argument, Report report) {
    const auto command = static_cast<uint32_t>(request);
    if (!argument || !handles(command) || fd < 0 || static_cast<unsigned>(fd) >= State::kDescriptors)
        return real(fd, request, argument);

    auto& shared = state();
    const int entryErrno = errno;
    std::lock_guard<std::mutex> guard(shared.mutex);
    auto& vote = shared.descriptors[fd];
    auto& control = *static_cast<Control*>(argument);
    if (command == kGetInstance) {
        errno = entryErrno;
        const int result = real(fd, request, argument);
        const int saved = errno;
        vote = {};
        vote.cpp = result == 0 && control.length == kFrameSize && control.data;
        errno = saved;
        return result;
    }
    if (!vote.cpp) {
        errno = entryErrno;
        return real(fd, request, argument);
    }
    if (command == kSetClock) {
        const bool valid = control.length == sizeof(Clock) && control.data;
        const auto settings = valid ? *static_cast<const Clock*>(control.data) : Clock{};
        const auto id = control.id;
        errno = entryErrno;
        const int result = real(fd, request, argument);
        const int saved = errno;
        if (!result && valid) {
            // A vendor retune during recording takes precedence over our vote.
            vote.defer = recording() && (vote.promoted || vote.defer);
            // A zero rate does not change the clock in the driver.
            if (settings.rate) {
                vote.id = id;
                vote.native = settings;
                vote.promoted = false;
            }
        }
        errno = saved;
        return result;
    }

    if (command == kConfigureFrame && control.length == kFrameSize && control.data)
        renewHighRateCpuVote();
    if (command == kDetach || command == kDequeueStream) {
        if (vote.promoted) update(real, fd, vote, false, report);
    } else if (control.length == kFrameSize && control.data &&
            (vote.native.rate == kLowRate || (vote.native.rate == kNominalRate &&
                    quark_front_scope::held(QUARK_FHD60_MAILBOX)))) {
        const bool active = recording();
        if (!active) vote.defer = false;
        if (active) vote.lastFrame = std::chrono::steady_clock::now();
        if (active != vote.promoted && (!active || !vote.defer)) {
            update(real, fd, vote, active, report);
            if (active && vote.promoted) armRestore(shared, vote, fd, real, report);
        }
    }
    errno = entryErrno;
    const int result = real(fd, request, argument);
    const int saved = errno;
    if (command == kDetach && result == 0) vote = {};
    errno = saved;
    return result;
}

}  // namespace quark_cpp_fhd
