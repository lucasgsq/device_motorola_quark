#pragma once

#include <errno.h>
#include <fcntl.h>
#include <linux/media.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

namespace quark_torch {

// Quark kernel include/media/msm_cam_sensor.h and include/media/msmb_camera.h.
constexpr unsigned kFlashGroup = 11;
constexpr uint32_t kLedOff = 0;
constexpr uint32_t kLedLow = 1;
constexpr uint32_t kLedInit = 3;
constexpr uint32_t kLedRelease = 4;

struct FlashConfig {
    uint32_t operation;
    uint32_t torch_current;
    uint32_t flash_current[3];
    uint32_t flash_duration[3];
};
static_assert(sizeof(FlashConfig) == 32, "Unexpected Quark flash ABI");
constexpr unsigned long kConfigureFlash = _IOWR('V', 199, FlashConfig);

inline int findFlash() {
    char path[32];
    int error = -ENODEV;
    for (unsigned i = 0; i < 16; ++i) {
        snprintf(path, sizeof(path), "/dev/media%u", i);
        const int media = open(path, O_RDWR | O_CLOEXEC);
        if (media < 0) continue;
        media_entity_desc entity{};
        entity.id = MEDIA_ENT_ID_FLAG_NEXT;
        for (unsigned n = 0; n < 256 && ioctl(media, MEDIA_IOC_ENUM_ENTITIES, &entity) == 0; ++n) {
            if (entity.group_id == kFlashGroup &&
                    strncmp(entity.name, "v4l-subdev", sizeof("v4l-subdev") - 1) == 0) {
                for (unsigned subdev = 0; subdev < 64; ++subdev) {
                    snprintf(path, sizeof(path), "/dev/v4l-subdev%u", subdev);
                    struct stat node{};
                    if (stat(path, &node) != 0 || !S_ISCHR(node.st_mode) ||
                            major(node.st_rdev) != entity.dev.major ||
                            minor(node.st_rdev) != entity.dev.minor) {
                        continue;
                    }
                    const int fd = open(path, O_RDWR | O_CLOEXEC | O_NONBLOCK);
                    if (fd >= 0) {
                        close(media);
                        return fd;
                    }
                    error = -errno;
                    break;
                }
            }
            entity.id |= MEDIA_ENT_ID_FLAG_NEXT;
        }
        close(media);
    }
    return error;
}

inline int configure(int fd, uint32_t operation) {
    FlashConfig config{};
    config.operation = operation;
    return ioctl(fd, kConfigureFlash, &config) == 0 ? 0 : -errno;
}

// Owned by the HAL and serialized with camera opens and closes.
class RearTorch {
public:
    RearTorch() = default;
    RearTorch(const RearTorch&) = delete;
    RearTorch& operator=(const RearTorch&) = delete;
    ~RearTorch() { disable(); }

    bool active() const { return fd_ >= 0; }

    int enable() {
        if (active()) return 0;
        const int fd = findFlash();
        if (fd < 0) return fd;
        const int init = configure(fd, kLedInit);
        if (init != 0) {
            close(fd);
            return init;
        }
        fd_ = fd;
        const int result = configure(fd_, kLedLow);
        if (result != 0) disable();
        return result;
    }

    int disable() {
        if (!active()) return 0;
        const int off = configure(fd_, kLedOff);
        const int release = configure(fd_, kLedRelease);
        close(fd_);
        fd_ = -1;
        return off != 0 ? off : release;
    }

private:
    int fd_ = -1;
};

}  // namespace quark_torch
