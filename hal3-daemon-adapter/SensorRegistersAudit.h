#pragma once

#include <android/log.h>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/system_properties.h>
#include <unistd.h>

namespace quark_sensor_audit {

// ARM32 camera ABI from the Quark kernel's include/media/msm_cam_sensor.h.
// This observer runs only after a successful sensor configuration ioctl.
constexpr uint32_t kSensorIoctl = 0xc06456c1;
constexpr int kWriteArray = 2;
constexpr int kWriteSequential = 4;
constexpr int kGetSensorInfo = 8;
constexpr uint32_t kWordAddress = 2;
constexpr uint32_t kByteData = 1;
constexpr uint32_t kWordData = 2;

struct Reg {
    uint16_t address;
    uint16_t data;
    uint32_t delay;
};

struct SeqReg {
    uint16_t address;
    uint8_t data[256];
    uint16_t size;
};

struct RegTable {
    const Reg* entries;
    uint16_t size;
    uint32_t addressType;
    uint32_t dataType;
    uint16_t delay;
};

struct SeqTable {
    const SeqReg* entries;
    uint16_t size;
    uint32_t addressType;
    uint16_t delay;
};

struct SensorPrefix {
    int32_t type;
    union {
        char name[32];
        const void* setting;
    };
};

static_assert(sizeof(void*) == 4 && sizeof(Reg) == 8 && sizeof(SeqReg) == 260,
              "Unexpected Quark sensor register ABI");
static_assert(offsetof(SensorPrefix, setting) == 4 && sizeof(RegTable) == 20 &&
                      sizeof(SeqTable) == 16,
              "Unexpected Quark sensor configuration ABI");

inline bool enabled() {
    static const bool active = [] {
        char value[PROP_VALUE_MAX] = {};
        return __system_property_get("debug.quark.hal3.audit", value) == 1 && value[0] == '1';
    }();
    return active;
}

inline bool rearSensorFd(int fd) {
    char link[48], target[96], path[136], name[24] = {};
    std::snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
    const ssize_t length = readlink(link, target, sizeof(target) - 1);
    if (length <= 0 || static_cast<size_t>(length) >= sizeof(target) - 1) return false;
    target[length] = '\0';
    constexpr char prefix[] = "/dev/v4l-subdev";
    if (std::strncmp(target, prefix, sizeof(prefix) - 1) != 0) return false;
    const char* number = target + sizeof(prefix) - 1;
    if (!*number || number[std::strspn(number, "0123456789")]) return false;
    std::snprintf(path, sizeof(path), "/sys/class/video4linux/v4l-subdev%s/name", number);
    const int node = open(path, O_RDONLY | O_CLOEXEC);
    if (node < 0) return false;
    const ssize_t size = read(node, name, sizeof(name) - 1);
    close(node);
    return size >= 6 && std::memcmp(name, "imx220", 6) == 0 &&
            (name[6] == '\0' || name[6] == '\n');
}

struct SensorWrites {
    int exposure[2] = {-1, -1};
    int frameLength[2] = {-1, -1};
    int lineLength[2] = {-1, -1};
    int digital[8] = {-1, -1, -1, -1, -1, -1, -1, -1};
    int analog = -1;

    void record(uint32_t reg, uint8_t byte) {
        if (reg >= 0x0202 && reg <= 0x0203) exposure[reg - 0x0202] = byte;
        else if (reg == 0x0205) analog = byte;
        else if (reg >= 0x020e && reg <= 0x0215) digital[reg - 0x020e] = byte;
        else if (reg >= 0x0340 && reg <= 0x0341) frameLength[reg - 0x0340] = byte;
        else if (reg >= 0x0342 && reg <= 0x0343) lineLength[reg - 0x0342] = byte;
    }

    static int word(const int* bytes) {
        return bytes[0] >= 0 && bytes[1] >= 0 ? (bytes[0] << 8) | bytes[1] : -1;
    }
};

inline void observe(int fd, int request, const void* argument, int result) {
    if (static_cast<uint32_t>(request) != kSensorIoctl || result != 0 ||
            argument == nullptr || !enabled()) return;

    SensorPrefix config{};
    std::memcpy(&config, argument, sizeof(config));
    static std::atomic<int> rearFd{-1};
    static std::atomic<int> otherFd{-1};
    static std::atomic<unsigned> samples{0};
    if (config.type == kGetSensorInfo) {
        if (std::strncmp(config.name, "imx220", sizeof("imx220")) == 0) {
            rearFd.store(fd, std::memory_order_relaxed);
        } else if (rearFd.load(std::memory_order_relaxed) == fd) {
            rearFd.store(-1, std::memory_order_relaxed);
        }
        return;
    }
    if ((config.type != kWriteArray && config.type != kWriteSequential) ||
            !config.setting || samples.load(std::memory_order_relaxed) >= 192) return;
    if (fd != rearFd.load(std::memory_order_relaxed)) {
        if (fd == otherFd.load(std::memory_order_relaxed)) return;
        if (!rearSensorFd(fd)) {
            otherFd.store(fd, std::memory_order_relaxed);
            return;
        }
        rearFd.store(fd, std::memory_order_relaxed);
    }

    SensorWrites writes;
    if (config.type == kWriteArray) {
        RegTable table{};
        std::memcpy(&table, config.setting, sizeof(table));
        if (!table.entries || table.size > 1024 || table.addressType != kWordAddress ||
                (table.dataType != kByteData && table.dataType != kWordData)) return;
        for (unsigned i = 0; i < table.size; ++i) {
            Reg entry;
            std::memcpy(&entry, table.entries + i, sizeof(entry));
            if (table.dataType == kWordData) {
                writes.record(entry.address, entry.data >> 8);
                writes.record(entry.address + 1, entry.data & 0xff);
            } else {
                writes.record(entry.address, entry.data & 0xff);
            }
        }
    } else {
        SeqTable table{};
        std::memcpy(&table, config.setting, sizeof(table));
        if (!table.entries || table.size > 128 || table.addressType != kWordAddress) return;
        for (unsigned i = 0; i < table.size; ++i) {
            SeqReg entry;
            std::memcpy(&entry, table.entries + i, sizeof(entry));
            if (entry.size > sizeof(entry.data)) continue;
            for (unsigned j = 0; j < entry.size; ++j) {
                writes.record(entry.address + j, entry.data[j]);
            }
        }
    }
    const int lines = SensorWrites::word(writes.exposure);
    const int frameLines = SensorWrites::word(writes.frameLength);
    const int lineClocks = SensorWrites::word(writes.lineLength);
    if (lines < 0 && frameLines < 0 && writes.analog < 0 &&
            SensorWrites::word(writes.digital) < 0) return;
    const unsigned index = samples.fetch_add(1, std::memory_order_relaxed);
    if (index >= 192 || (index >= 16 && index % 16 != 0)) return;
    __android_log_print(ANDROID_LOG_INFO, "QuarkSensorAudit",
            "imx220_register_write sample=%u fd=%d type=%d exposure_lines=%d "
            "frame_lines=%d line_clocks=%d analog_code=%d digital_codes=%d/%d/%d/%d",
            index, fd, config.type, lines, frameLines, lineClocks, writes.analog,
            SensorWrites::word(writes.digital), SensorWrites::word(writes.digital + 2),
            SensorWrites::word(writes.digital + 4), SensorWrites::word(writes.digital + 6));
}

}  // namespace quark_sensor_audit
