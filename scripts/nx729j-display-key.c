// SPDX-License-Identifier: BSD-2-Clause-Patent
// One Aqua LaunchAgent per user. Only a fresh, short display-off request
// from the NX729J kernel may invoke pmset. A separate opt-in long press
// can show a cancellable menu. No HID access or saved key state.
#include <errno.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define NODE "kern.nxtaps"
#define HOLD "kern.nxholds"
#define MS 1000000ull

static int read_press(const char *node, uint32_t *seq) {
    size_t size = sizeof *seq;
    if (sysctlbyname(node, seq, &size, NULL, 0) < 0) return errno;
    return size == sizeof *seq ? 0 : EINVAL;
}

static int interrupted_read(int error) {
    return error == EINTR || error == EAGAIN || error == EBUSY || error == ENOMEM;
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

// Never block subsequent display taps on a modal dialog or permissions
// prompt. The script independently checks the live console and sequence.
static pid_t show_menu(uid_t uid, uint32_t hold) {
    const char *home = getenv("HOME");
    char path[1024], serial[16];
    if (!home || home[0] != '/') return 0;
    const int n = snprintf(path, sizeof path, "%s/Library/Application Support/NX729J/DisplayKey/menu.js", home);
    struct stat st;
    if (n < 1 || (size_t)n >= sizeof path || lstat(path, &st) != 0 ||
        !S_ISREG(st.st_mode) || st.st_uid != uid || (st.st_mode & 0022)) return 0;
    snprintf(serial, sizeof serial, "%u", (unsigned)hold);
    char *args[] = {"/usr/bin/osascript", "-l", "JavaScript", path, serial, NULL};
    char *env[] = {NULL};
    pid_t child;
    return posix_spawn(&child, args[0], NULL, NULL, args, env) ? 0 : child;
}

static int consume(uint32_t *last, uint32_t seq) {
    const uint32_t delta = seq - *last;
    if (!seq || (*last && (!delta || delta >= 0x80000000u))) return 0;
    *last = seq; // Consume even on cancellation or failed spawn.
    return 1;
}

int main(int argc, char **argv) {
    const uid_t uid = getuid();
    if (!uid || uid != geteuid()) return 1;
    const int check = argc == 2 && !strcmp(argv[1], "--check");
    int menu = argc == 2 && !strcmp(argv[1], "--menu");
    if (!check && !menu && argc != 1) return 2;

    uint32_t last = 0, last_hold = 0;
    pid_t child = 0;
    uint64_t previous = 0;
    int armed = 0, hold_gap = 0;
    for (;;) {
        uint32_t seq;
        const int error = read_press(NODE, &seq);
        if (error == ENOENT || error == ENOTSUP) {
            if (check) puts(NODE "=unsupported");
            return 0;
        }
        // A transient read error is a discontinuity, not a press. This is
        // a RunAtLoad-only job: exiting would disable taps until next login.
        // Baseline both counters on the first successful sample afterwards.
        if (error && !check && interrupted_read(error)) {
            armed = 0;
            if (delay_ms(150)) return 1;
            continue;
        }
        if (error) return 1;
        if (check) {
            puts(NODE "=supported");
            return 0;
        }

        // Treat startup, a changed user and long gaps (including system
        // sleep) as baselines. Zero means inactive, not a counter reset.
        if (child > 0) {
            const pid_t rc = waitpid(child, NULL, WNOHANG);
            if (rc == child || (rc < 0 && errno == ECHILD)) child = 0;
        }
        uint32_t hold = 0;
        const int hold_error = menu ? read_press(HOLD, &hold) : 0;
        if (hold_error && !interrupted_read(hold_error)) menu = 0; // Older kernel, keep taps.
        const int owner = console_owner(uid);
        const uint64_t now = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
        const int fresh = consume(&last, seq);
        // A missed hold must not mask a good tap, permanently disable the
        // menu, or replay a release that happened during the gap.
        const int released = menu && !hold_error && consume(&last_hold, hold) && !hold_gap;
        hold_gap = hold_error != 0;
        const int pending = released && !seq && !child;
        const int act = (fresh || pending) && armed && owner && now - previous <= 375 * MS;
        previous = now;
        armed = owner;
        if (act) {
            // Let the key's own activity settle. A wake, another press,
            // a user switch or a stale request cancels this action.
            if (delay_ms(100)) return 1;
            uint32_t confirm;
            if (read_press(pending ? HOLD : NODE, &confirm) || !console_owner(uid)) armed = 0;
            if (armed && confirm == (pending ? hold : seq) &&
                clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) - now <= 225 * MS) {
                if (pending) child = show_menu(uid, hold);
                else display_sleep();
            }
        }
        if (delay_ms(act ? 50 : 150)) return 1;
    }
}
