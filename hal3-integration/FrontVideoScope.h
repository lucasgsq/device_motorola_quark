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

// The regular HD60 marker uses flock. This independent OFD byte marks HD120.
constexpr off_t kHd120Byte = 0;

inline bool byteLease(int fd, off_t byte, int command) {
    constexpr int kGetLease = 36;  // F_OFD_GETLK on supported Android kernels.
    struct flock64 lock{};
    lock.l_type = command == kGetLease ? F_WRLCK : F_RDLCK;
    lock.l_whence = SEEK_SET;
    lock.l_start = byte;
    lock.l_len = 1;
    if (fcntl(fd, command, &lock) != 0) return false;
    return command != kGetLease || (lock.l_type == F_RDLCK && lock.l_pid == -1);
}

// Shared locks can overlap during a front-camera flush and reconfigure.
// Closing the descriptor also releases the signal if mediaserver exits.
class Signal {
public:
    Signal() = default;

    Signal(bool active, const char* path, off_t byte = -1) {
        if (!active) return;
        fd_ = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
        constexpr int kSetLease = 37;  // F_OFD_SETLK.
        if (fd_ >= 0 && !(byte < 0 ? flock(fd_, LOCK_SH | LOCK_NB) == 0 :
                byteLease(fd_, byte, kSetLease))) reset();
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

inline bool held(const char* path, off_t byte = -1) {
    const int saved = errno;
    const int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    bool active = false;
    if (fd >= 0) {
        constexpr int kGetLease = 36;
        active = byte < 0 ? (flock(fd, LOCK_EX | LOCK_NB) != 0 && errno == EWOULDBLOCK) :
                byteLease(fd, byte, kGetLease);
        close(fd);
    }
    errno = saved;
    return active;
}

}  // namespace quark_front_scope
#endif
