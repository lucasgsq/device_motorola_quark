#pragma once

#define QUARK_FRONT_AXI_SCOPE "/data/cam/quark-hal3-front-axi.lock"
#define QUARK_FRONT_VIDEO_SCOPE "/data/cam/quark-hal3-front-video.lock"
#define QUARK_HD60_SCOPE "/data/cam/quark-hal3-hd60.lock"

#ifdef __cplusplus
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

namespace quark_front_scope {

// Shared locks can overlap during a front-camera flush and reconfigure.
// Closing the descriptor also releases the signal if mediaserver exits.
class Signal {
public:
    Signal() = default;

    Signal(bool active, const char* path) {
        if (!active) return;
        fd_ = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
        if (fd_ >= 0 && flock(fd_, LOCK_SH | LOCK_NB) != 0) reset();
    }

    Signal(const Signal&) = delete;
    Signal& operator=(const Signal&) = delete;
    ~Signal() { reset(); }

    bool active() const { return fd_ >= 0; }

    void swap(Signal& other) {
        const int old = fd_;
        fd_ = other.fd_;
        other.fd_ = old;
    }

    void reset() {
        if (fd_ < 0) return;
        const int saved = errno;
        close(fd_);
        fd_ = -1;
        errno = saved;
    }

private:
    int fd_ = -1;
};

inline bool held(const char* path) {
    const int saved = errno;
    const int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    bool active = false;
    if (fd >= 0) {
        if (flock(fd, LOCK_EX | LOCK_NB) != 0) active = errno == EWOULDBLOCK;
        close(fd);
    }
    errno = saved;
    return active;
}

}  // namespace quark_front_scope
#endif
