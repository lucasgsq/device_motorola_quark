#pragma once

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>

namespace quark_photo_cds {

// Byte 1 belongs to the recorder lease. flock() on the same inode is independent.
constexpr off_t kPhotoByte = 2;
constexpr int kGetLease = 36;  // F_OFD_GETLK
constexpr int kSetLease = 37;  // F_OFD_SETLK

inline bool lease(int fd, int command) {
    struct flock64 lock{};
    lock.l_type = command == kGetLease ? F_WRLCK : F_RDLCK;
    lock.l_whence = SEEK_SET;
    lock.l_start = kPhotoByte;
    lock.l_len = 1;
    if (fcntl(fd, command, &lock) != 0) return false;
    return command == kSetLease || (lock.l_type == F_RDLCK && lock.l_pid == -1);
}

inline int openMap() {
    const char* path = getenv("QUARK_HAL3_REQUEST_MAP_PATH");
    return path && *path ? open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW) : -1;
}

class Signal {
public:
    Signal() = default;
    Signal(const Signal&) = delete;
    Signal& operator=(const Signal&) = delete;
    ~Signal() { reset(); }

    bool active() const { return fd_ >= 0; }

    void acquire() {
        if (active()) return;
        const int saved_errno = errno;
        fd_ = openMap();
        if (active() && !lease(fd_, kSetLease)) reset();
        errno = saved_errno;
    }

    void reset() {
        if (!active()) return;
        const int saved_errno = errno;
        close(fd_);
        fd_ = -1;
        errno = saved_errno;
    }

private:
    int fd_ = -1;
};

inline bool held() {
    const int saved_errno = errno;
    const int fd = openMap();
    const bool active = fd >= 0 && lease(fd, kGetLease);
    if (fd >= 0) close(fd);
    errno = saved_errno;
    return active;
}

}  // namespace quark_photo_cds
