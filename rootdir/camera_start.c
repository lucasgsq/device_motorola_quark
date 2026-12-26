/* Preserve the legacy camera album before starting the vendor daemon.
 * No shell, capabilities, ownership changes, or overwrite of an existing album.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <grp.h>
#include <stdlib.h>
#include <fcntl.h>
#include "../hal3-integration/FrontVideoScope.h"
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#ifndef QUARK_MIGRATE_TEST
#include <android/log.h>
#define REPORT(...) __android_log_print(ANDROID_LOG_ERROR, "quark-camera-start", __VA_ARGS__)
#else
#define REPORT(...) fprintf(stderr, __VA_ARGS__)
#endif

static int valid_file(const struct stat *st, uid_t owner) {
    return S_ISREG(st->st_mode) && st->st_uid == owner &&
           st->st_nlink == 1 && !(st->st_mode & 0007) &&
           st->st_size >= 0 && st->st_size <= 64 * 1024 * 1024;
}

static int migrate(const char *old_path, const char *directory, uid_t owner) {
    const char *temporary = ".fdb.migrating";
    struct stat st, before, after;
    int dir = -1, source = -1, output = -1, existing = -1;
    int result = -1, created = 0, saved_errno;
    char buffer[16384];
    ssize_t count;
    off_t copied = 0;
    dir = open(directory, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dir < 0 || fstat(dir, &st) < 0) goto done;
    if (st.st_uid != owner || (st.st_mode & 0007)) { errno = EPERM; goto done; }
    existing = openat(dir, "fdb", O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    if (existing >= 0) {
        if (fstat(existing, &st) < 0) goto done;
        if (S_ISREG(st.st_mode) && st.st_uid == owner && st.st_nlink == 2) {
            struct stat staged;
            if (fstatat(dir, temporary, &staged, AT_SYMLINK_NOFOLLOW) < 0) goto done;
            if (!S_ISREG(staged.st_mode) || st.st_dev != staged.st_dev ||
                st.st_ino != staged.st_ino) { errno = EPERM; goto done; }
            if (unlinkat(dir, temporary, 0) < 0 || fsync(dir) < 0 ||
                fstat(existing, &st) < 0) goto done;
        }
        if (!valid_file(&st, owner)) { errno = EPERM; goto done; }
        result = 0; goto done; /* Never overwrite a newer destination. */
    }
    if (errno != ENOENT) goto done;
    source = open(old_path, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    if (source < 0) {
        if (errno == ENOENT) result = 0; /* Fresh install: vendor creates its database. */
        goto done;
    }
    if (fstat(source, &before) < 0) goto done;
    if (!valid_file(&before, owner)) { errno = EPERM; goto done; }
    /* Clean only our own regular staging file left by an interrupted copy. */
    if (fstatat(dir, temporary, &st, AT_SYMLINK_NOFOLLOW) == 0) {
        if (!valid_file(&st, owner)) { errno = EPERM; goto done; }
        if (unlinkat(dir, temporary, 0) < 0) goto done;
    } else if (errno != ENOENT) goto done;
    output = openat(dir, temporary, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (output < 0) goto done;
    created = 1;
    for (;;) {
        count = read(source, buffer, sizeof(buffer));
        if (count < 0) { if (errno == EINTR) continue; goto done; }
        if (!count) break;
        copied += count;
        if (copied > before.st_size) { errno = EBUSY; goto done; }
        ssize_t offset = 0;
        while (offset < count) {
            ssize_t written = write(output, buffer + offset, (size_t)(count - offset));
            if (written < 0 && errno == EINTR) continue;
            if (written <= 0) { if (!written) errno = EIO; goto done; }
            offset += written;
        }
    }
    if (fstat(source, &after) < 0) goto done;
    if (copied != before.st_size || after.st_size != before.st_size ||
        after.st_mtim.tv_sec != before.st_mtim.tv_sec ||
        after.st_mtim.tv_nsec != before.st_mtim.tv_nsec ||
        after.st_ctim.tv_sec != before.st_ctim.tv_sec ||
        after.st_ctim.tv_nsec != before.st_ctim.tv_nsec) { errno = EBUSY; goto done; }
    if (fchmod(output, 0660) < 0 || fsync(output) < 0) goto done;
    if (close(output) < 0) { output = -1; goto done; }
    output = -1;
    /* Atomic publication without replacement; compatible with Linux 3.10. */
    if (linkat(dir, temporary, dir, "fdb", 0) < 0) goto done;
    if (unlinkat(dir, temporary, 0) < 0) goto done;
    created = 0;
    if (fsync(dir) < 0) goto done;
    result = 0;
done:
    saved_errno = errno;
    if (output >= 0) close(output);
    if (source >= 0) close(source);
    if (existing >= 0) close(existing);
    if (created) unlinkat(dir, temporary, 0);
    if (dir >= 0) close(dir);
    errno = saved_errno;
    return result;
}


#ifdef QUARK_MIGRATE_TEST
int main(int argc, char **argv) {
    if (argc != 3) return 2;
    if (migrate(argv[1], argv[2], getuid()) < 0) {
        REPORT("migration failed: %s\n", strerror(errno)); return 1;
    }
    return 0;
}
#else
int main(void) {
    if (getuid() != 1006 || getgid() != 1006) {
        REPORT("Unexpected camera credentials");
        return 1;
    }
    if (migrate("/data/fdAlbum", "/data/cam", 1006) < 0) {
        REPORT("Album migration failed: %s", strerror(errno));
        return 1;
    }
    // The frontend shares these locks through the camera group.
    // The files can persist across boots; a lock only lives with an open fd.
    const char *const scopes[] = {QUARK_FRONT_AXI_SCOPE, QUARK_FRONT_VIDEO_SCOPE, QUARK_HD60_SCOPE};
    for (size_t i = 0; i < sizeof(scopes) / sizeof(scopes[0]); ++i) {
        const int fd = open(scopes[i], O_RDONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0640);
        if (fd < 0) {
            REPORT("Cannot open HAL3 front scope: %s", strerror(errno));
            continue;
        }
        if (fchmod(fd, 0640) < 0)
            REPORT("Cannot set HAL3 front scope permissions: %s", strerror(errno));
        close(fd);
    }
    // The two camera processes exchange a bounded exposure command here.
    int exposure = open("/data/cam/quark-hal3-fhd60.ae", O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0660);
    if (exposure >= 0) {
        fchmod(exposure, 0660);
        unsigned previous = 0;
        if (pread(exposure, &previous, sizeof(previous), 4) == sizeof(previous) &&
                previous > 0 && previous < 7019) {
            FILE *bw = fopen("/sys/devices/qcom,cpubw.35/devfreq/qcom,cpubw.35/min_freq", "r");
            unsigned current = 0;
            if (bw) {
                if (fscanf(bw, "%u", &current) != 1) current = 0;
                fclose(bw);
            }
            if (current == 7019) {
                bw = fopen("/sys/devices/qcom,cpubw.35/devfreq/qcom,cpubw.35/min_freq", "w");
                if (bw) {
                    fprintf(bw, "%u\n", previous);
                    fclose(bw);
                }
            }
        }
        if (flock(exposure, LOCK_EX | LOCK_NB) == 0) {
            const unsigned clear[2] = {0, 0};
            pwrite(exposure, clear, sizeof(clear), 0);
        }
        close(exposure);
    }
    const struct { const char *key; const char *value; } flags[] = {
        {"QUARK_HAL3_DAEMON_ADAPTER_TEST", "1"},
        {"QUARK_HAL3_QUEUE_STARTUP_WAIT_TEST", "0"},
        {"QUARK_HAL3_SINGLE_DIVERT_TEST", "1"},
        {"QUARK_HAL3_NATIVE_STILL_SELECTOR_TEST", "1"},
        {"QUARK_HAL3_REPEAT_SETTINGS_TEST", "1"},
        {"QUARK_HAL3_NATIVE_POOL_TEST", "0"},
        {"QUARK_HAL3_SEVEN_BUFFER_CYCLE_TEST", "0"},
        {"QUARK_HAL3_AF_LIFETIME_TEST", "1"},
        {"QUARK_HAL3_PASSIVE_AF_STATE_BRIDGE_TEST", "1"},
        {"QUARK_HAL3_SENSOR_MODE_TRACE", "1"},
    };
    for (size_t i = 0; i < sizeof(flags) / sizeof(flags[0]); ++i) {
        if (setenv(flags[i].key, flags[i].value, 1) < 0) {
            REPORT("Cannot set camera launch configuration: %s", strerror(errno));
            return 1;
        }
    }
    execl("/vendor/bin/quark_camera_daemon_launcher",
          "quark_camera_daemon_launcher", "--launch", (char *)NULL);
    REPORT("quark_start_rom_camera: %s", strerror(errno));
    return 1;
}
#endif
