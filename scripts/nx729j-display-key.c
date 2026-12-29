// SPDX-License-Identifier: BSD-2-Clause-Patent
// One Aqua LaunchAgent per user. Only a fresh, short display-off request
// from the NX729J kernel may invoke pmset. No HID access or saved state.
#include <errno.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define NODE "kern.nxtaps"
#define MS 1000000ull

static int read_tap(uint32_t *seq) {
    size_t size = sizeof *seq;
    if (sysctlbyname(NODE, seq, &size, NULL, 0) < 0) return errno;
    return size == sizeof *seq ? 0 : EINVAL;
}

static int console_owner(uid_t uid) {
    struct stat st;
    return stat("/dev/console", &st) == 0 && S_ISCHR(st.st_mode) && st.st_uid == uid;
}

static int delay_ms(long ms) {
    struct timespec left = {0, ms * 1000000L};
    while (nanosleep(&left, &left) < 0)
        if (errno != EINTR) return -1;
    return 0;
}

static void display_sleep(void) {
    char *args[] = {"/usr/bin/pmset", "displaysleepnow", NULL};
    char *env[] = {NULL};
    pid_t pid;
    if (posix_spawn(&pid, args[0], NULL, NULL, args, env) == 0)
        while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
}

int main(int argc, char **argv) {
    const uid_t uid = getuid();
    if (!uid || uid != geteuid()) return 1;
    const int check = argc == 2 && !strcmp(argv[1], "--check");
    if (!check && argc != 1) return 2;

    uint32_t last = 0;
    uint64_t previous = 0;
    int armed = 0;
    for (;;) {
        uint32_t seq;
        const int error = read_tap(&seq);
        if (error == ENOENT || error == ENOTSUP) {
            if (check) puts(NODE "=unsupported");
            return 0;
        }
        if (error) return 1;
        if (check) {
            puts(NODE "=supported");
            return 0;
        }

        // Treat startup, a changed user and long gaps (including system
        // sleep) as baselines. Zero means inactive, not a counter reset.
        const int owner = console_owner(uid);
        const uint64_t now = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
        const uint32_t delta = seq - last;
        const int fresh = seq && (!last || (delta && delta < 0x80000000u));
        const int act = fresh && armed && owner && now - previous <= 375 * MS;
        if (fresh) last = seq;  // Consume even on cancellation or failed spawn.
        previous = now;
        armed = owner;
        if (act) {
            // Let the key's own activity settle. A wake, another press,
            // a user switch or a stale request cancels this action.
            if (delay_ms(100)) return 1;
            uint32_t confirm;
            if (read_tap(&confirm) || !console_owner(uid)) armed = 0;
            if (armed && confirm == seq &&
                clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) - now <= 225 * MS)
                display_sleep();
        }
        if (delay_ms(act ? 50 : 150)) return 1;
    }
}
