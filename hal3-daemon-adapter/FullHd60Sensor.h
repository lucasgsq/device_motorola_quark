#pragma once

#include "../hal3-integration/FrontVideoScope.h"
#include "../hal3-integration/FullHd60Session.h"
#include "SensorRegistersAudit.h"

#include <android/log.h>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <mutex>
#include <thread>

namespace quark_fhd60 {

using Ioctl = int (*)(int, int, ...);
using Register = quark_sensor_audit::Reg;
using RegisterTable = quark_sensor_audit::RegTable;
constexpr unsigned kSensorIoctl = quark_sensor_audit::kSensorIoctl;
constexpr char kBandwidth[] = "/sys/devices/qcom,cpubw.35/devfreq/qcom,cpubw.35/min_freq";

// This daemon interfaces with the fixed ARM32 layout of the Quark sensor blob.
template <typename T>
T get(const void* base, unsigned offset) {
    T value{};
    std::memcpy(&value, static_cast<const uint8_t*>(base) + offset, sizeof(value));
    return value;
}

template <typename T>
void set(void* base, unsigned offset, T value) {
    std::memcpy(static_cast<uint8_t*>(base) + offset, &value, sizeof(value));
}

inline void* alternateSensor() {
    static void* library = []() -> void* {
        void* handle = dlopen("/vendor/lib/libquark_imx22060.so", RTLD_NOW | RTLD_LOCAL);
        if (!handle) return nullptr;
        auto openSensor = reinterpret_cast<void* (*)()>(dlsym(handle, "sensor_open_lib"));
        if (openSensor) return openSensor();  // The table must remain loaded.
        dlclose(handle);
        return nullptr;
    }();
    return library;
}

inline bool selectSensor(void* control, unsigned event, bool rearImx220) {
    // A sensor instance keeps the selected library through stream start,
    // exposure callbacks and teardown. Its next resolution event selects again.
    struct Selection { void* owner = nullptr; void* original = nullptr; };
    static Selection selection;
    static std::mutex lock;
    if (event != 32 || !control || !rearImx220) return true;
    void* sensor = get<void*>(control, 0);
    if (!sensor) return true;
    std::lock_guard<std::mutex> guard(lock);
    const bool wanted = quark_front_scope::held(QUARK_FHD60_MAILBOX);
    void* library = get<void*>(sensor, 4);
    void* alternate = wanted || selection.owner == sensor ? alternateSensor() : nullptr;
    if (selection.owner == sensor && library == alternate && !wanted) {
        set(sensor, 4, selection.original);
        selection = {};
    }
    if (!wanted) return true;
    if (!library || !alternate) return false;
    if (library != alternate) {
        selection = {sensor, library};
        set(sensor, 4, alternate);
    }
    return true;
}

struct SensorCommand {
    int32_t type;
    void* table;
    uint8_t storage[92];
};

static_assert(sizeof(SensorCommand) == 100 && offsetof(SensorCommand, table) == 4,
              "Quark ARM32 sensor ioctl ABI");

inline bool applyExposure(Ioctl ioctl, int fd, uint32_t command) {
    const auto exposure = lines(command);
    const Register registers[] = {
        {0x0104, 1, 0}, {0x0202, static_cast<uint16_t>(exposure >> 8), 0},
        {0x0203, static_cast<uint16_t>(exposure & 255), 0},
        {0x0205, static_cast<uint16_t>(sensorGain(command)), 0}, {0x0104, 0, 0},
    };
    RegisterTable table{registers, 5, 2, 1, 0};
    SensorCommand config{2, &table, {}};
    if (ioctl(fd, kSensorIoctl, &config) == 0) return true;
    table.entries = &registers[4];
    table.size = 1;
    ioctl(fd, kSensorIoctl, &config);
    return false;
}

inline unsigned bandwidth() {
    FILE* file = std::fopen(kBandwidth, "re");
    unsigned value = 0;
    if (file) {
        if (std::fscanf(file, "%u", &value) != 1) value = 0;
        std::fclose(file);
    }
    return value;
}

inline bool setBandwidth(unsigned value) {
    FILE* file = std::fopen(kBandwidth, "we");
    if (!file) return false;
    const bool written = std::fprintf(file, "%u\n", value) > 0;
    return std::fclose(file) == 0 && written;
}

class SensorWorker {
public:
    void stop(int fd) {
        {
            std::lock_guard<std::mutex> guard(mutex_);
            if (nativeFd_ != fd) return;
            nativeFd_ = -1;
        }
        if (worker_.joinable()) worker_.join();
    }

    void start(Ioctl ioctl, int fd) {
        if (!quark_front_scope::held(QUARK_FHD60_MAILBOX)) return;
        if (worker_.joinable()) {
            int previous;
            {
                std::lock_guard<std::mutex> guard(mutex_);
                previous = nativeFd_;
            }
            stop(previous);
        }
        const int pinned = fcntl(fd, F_DUPFD_CLOEXEC, 0);
        const int mailbox = open(QUARK_FHD60_MAILBOX, O_RDWR | O_CLOEXEC | O_NOFOLLOW);
        if (pinned < 0 || mailbox < 0) {
            if (pinned >= 0) close(pinned);
            if (mailbox >= 0) close(mailbox);
            return;
        }
        {
            std::lock_guard<std::mutex> guard(mutex_);
            nativeFd_ = fd;
        }
        worker_ = std::thread([=] { run(ioctl, fd, pinned, mailbox); });
    }

private:
    void run(Ioctl ioctl, int fd, int pinned, int mailbox) {
        const unsigned previous = bandwidth();
        constexpr unsigned floor = 7019;
        const bool ownsBandwidth = previous > 0 && previous < floor &&
                pwrite(mailbox, &previous, sizeof(previous), 4) == sizeof(previous) && setBandwidth(floor);
        uint32_t last = 0;
        unsigned sent = 0, failed = 0;
        for (;;) {
            if (flock(mailbox, LOCK_SH | LOCK_NB) == 0) break; // Session owner has gone away.
            if (errno != EWOULDBLOCK) break;
            {
                std::lock_guard<std::mutex> guard(mutex_);
                if (nativeFd_ != fd) break;
                uint32_t value = 0;
                if (pread(mailbox, &value, sizeof(value), 0) == sizeof(value) && value != last && valid(value)) {
                    last = value;
                    if (applyExposure(ioctl, pinned, value)) ++sent;
                    else ++failed;
                }
            }
            usleep(16000);
        }
        if (ownsBandwidth && bandwidth() == floor) setBandwidth(previous);
        const unsigned empty = 0;
        pwrite(mailbox, &empty, sizeof(empty), 4);
        close(mailbox);
        close(pinned);
        __android_log_print(ANDROID_LOG_INFO, "QuarkFhd60", "sensor_adjustments=%u errors=%u",
                sent, failed);
    }

    std::mutex mutex_;
    int nativeFd_ = -1;
    std::thread worker_;
};

inline int sensorIoctl(Ioctl ioctl, int fd, int request, void* argument) {
    if (static_cast<unsigned>(request) != kSensorIoctl || !argument)
        return ioctl(fd, request, argument);
    static auto* worker = new SensorWorker;
    static std::mutex transition;
    static int modeFd = -1;
    const auto type = get<int32_t>(argument, 0);
    if (type != 2 && type != 6) return ioctl(fd, request, argument);
    auto* table = type == 2 ? get<const RegisterTable*>(argument, 4) : nullptr;
    if (table && (table->addressType != 2 || table->dataType != 1 || !table->entries)) table = nullptr;
    bool streamOn = false, streamOff = type == 6, fhdMode = false;
    if (table) {
        bool pll = false, geometry = false;
        for (unsigned i = 0; i < table->size; ++i) {
            const auto& reg = table->entries[i];
            streamOn |= reg.address == 0x0100 && reg.data == 1;
            streamOff |= reg.address == 0x0100 && reg.data == 0;
            pll |= reg.address == 0x0307 && reg.data == 68;
            geometry |= reg.address == 0x034c && reg.data == 10;
        }
        fhdMode = pll && geometry && quark_front_scope::held(QUARK_FHD60_MAILBOX) &&
                quark_sensor_audit::rearSensorFd(fd);
    }
    if (!streamOn && !streamOff && !fhdMode) return ioctl(fd, request, argument);
    std::lock_guard<std::mutex> guard(transition);
    if (streamOff && modeFd == fd) worker->stop(fd);
    if (type == 6 && modeFd == fd) modeFd = -1;
    const int result = ioctl(fd, request, argument);
    const int saved = errno;
    if (!result && fhdMode) modeFd = fd;
    if (!result && streamOn && modeFd == fd) worker->start(ioctl, fd);
    errno = saved;
    return result;
}

} // namespace quark_fhd60
