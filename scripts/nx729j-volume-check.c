// SPDX-License-Identifier: BSD-2-Clause-Patent
// An opt-in 64 KiB deterministic sentinel in the current account's existing
// NX729J directory. Never overwrite an existing file, require APFS Data and
// use full sync and a separate uncached descriptor for the comparisons.
// clang -O2 -Wall -Wextra -Werror nx729j-volume-check.c -o check
// ./check create    # once only     ./check verify   # also after a normal boot
#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

static const char marker[] = "data-check-v1.bin";
enum { kBytes = 65536 };
static uint8_t expected[kBytes], actual[kBytes];

static bool transfer(int fd, bool put) {
    for (size_t at = 0; at < kBytes;) {
        ssize_t n = put ? write(fd, expected + at, kBytes - at) : read(fd, actual + at, kBytes - at);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        at += (size_t)n;
    }
    return true;
}

static int root(uid_t owner) {
    const struct passwd *user = getpwuid(owner);
    if (!user || !user->pw_dir || user->pw_dir[0] != '/') return -1;
    const int flags = O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW;
    int fd = open(user->pw_dir, flags);
    const char *dirs[] = {"Library", "Application Support", "NX729J"};
    for (unsigned i = 0; fd >= 0 && i < 3; i++) {
        int next = openat(fd, dirs[i], flags);
        close(fd);
        fd = next;
    }
    struct stat st, data;
    struct statfs fs;
    if (fd < 0) return -1;
    if (fstat(fd, &st) || st.st_uid != owner || (st.st_mode & 0022) ||
        stat("/System/Volumes/Data", &data) || st.st_dev != data.st_dev ||
        fstatfs(fd, &fs) || strcmp(fs.f_fstypename, "apfs")) {
        close(fd);
        return -1;
    }
    return fd;
}

int main(int argc, char **argv) {
    const uid_t owner = getuid();
    if (!owner || owner != geteuid() || argc != 2 ||
        (strcmp(argv[1], "create") && strcmp(argv[1], "verify"))) return 2;
    const bool create = !strcmp(argv[1], "create");
    const int dir = root(owner);
    if (dir < 0) { puts("volume or directory unavailable"); return 3; }
    umask(0077);
    for (uint32_t i = 0; i < kBytes; ++i)
        expected[i] = (uint8_t)((i * 2654435761u) >> 24);
    const int flags = O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK;
    if (create) {
        int fd = openat(dir, marker, flags | O_CREAT | O_EXCL | O_WRONLY, 0600);
        if (fd < 0) { printf("create errno=%d\n", errno); return 4; }
        bool wrote = transfer(fd, true);
        int sync = wrote ? fcntl(fd, F_FULLFSYNC) : -1;
        int err = errno;
        if (close(fd) || !wrote || sync < 0) {
            printf("write or fullsync failed errno=%d\n", err);
            return 5;
        }
    }
    const int fd = openat(dir, marker, flags | O_RDONLY);
    close(dir);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_uid != owner ||
        (st.st_mode & 0777) != 0600 || st.st_nlink != 1 || st.st_size != kBytes) return 6;
    if (fcntl(fd, F_NOCACHE, 1) < 0) { printf("nocache errno=%d\n", errno); return 7; }
    if (!transfer(fd, false) || close(fd) || memcmp(actual, expected, kBytes)) return 8;
    printf("apfs data bytes=%d fullsync=%s nocache=1 match=1\n", kBytes, create ? "ok" : "unchanged");
    return 0;
}
