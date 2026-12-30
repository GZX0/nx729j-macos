// Run the full helper loop against a synthetic console, clock and kernel.
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define uid_t unsigned
#define pid_t int
#define stat mock_stat
#define S_ISCHR(mode) ((mode) == 1)
#define S_ISREG(mode) ((mode) == 0600)
#define WNOHANG 1
#undef CLOCK_MONOTONIC_RAW
#define CLOCK_MONOTONIC_RAW 4
#define clock_gettime_nsec_np mock_clock
struct stat { unsigned st_uid, st_mode; };
enum { Other = 1, Late = 2, Missing = 4, BadSize = 8, Denied = 16, FailSpawn = 32 };
enum { Hold1 = 64, Hold2 = 128, Old = 256, Revoke = 512, Busy = 1024, BadScript = 2048 };
enum { TapGap = 4096, HoldGap = 8192, BothMissing = 16384 };
struct sample { uint32_t seq; int flags; };
static const struct sample *samples;
static unsigned count, index_read, uid = 501, effective = 501, actions, waits;
static unsigned dialogs, reads, confirms;
static int flags;
static uint64_t now;
#define getuid() uid_for_test()
#define geteuid() effective
static unsigned uid_for_test(void) { return uid; }

static int sysctlbyname(const char *name, void *data, size_t *len, void *newp, size_t n) {
    if (!strcmp(name, "kern.nxholds")) {
        assert(*len == 4 && !newp && !n);
        ++reads;
        if (flags & Old) { errno = ENOENT; return -1; }
        if (flags & HoldGap) { errno = EAGAIN; return -1; }
        uint32_t value = (flags & (Hold1 | Hold2)) / Hold1;
        if (confirms++ && (flags & Revoke)) value = 0;
        memcpy(data, &value, 4);
        return 0;
    }
    confirms = 0;
    assert(!strcmp(name, "kern.nxtaps") && *len == 4 && !newp && !n);
    if (index_read == count) { errno = ENOENT; return -1; }
    struct sample s = samples[index_read++];
    flags = s.flags;
    if (flags & Missing) { errno = ENOTSUP; return -1; }
    if (flags & Denied) { errno = EACCES; return -1; }
    if (flags & TapGap) { errno = EINTR; return -1; }
    if (flags & BothMissing) { errno = ENOMEM; return -1; }
    if (flags & Late) now += 700000000ull;
    if (flags & BadSize) *len = 1;
    memcpy(data, &s.seq, *len);
    return 0;
}

#define getenv mock_getenv
static const char *getenv(const char *key) {
    assert(!strcmp(key, "HOME"));
    return "/home/501";
}
#define MENUFILE "/home/501/Library/Application Support/NX729J/DisplayKey/menu.js"
static int lstat(const char *path, struct stat *st) {
    assert(!strcmp(path, MENUFILE));
    st->st_mode = 0600;
    st->st_uid = flags & BadScript ? 502 : 501;
    return 0;
}

static int stat(const char *path, struct stat *st) {
    assert(!strcmp(path, "/dev/console"));
    st->st_uid = (flags & Other) ? 502 : 501;
    st->st_mode = 1;
    return 0;
}

static uint64_t clock_gettime_nsec_np(int clock) {
    assert(clock == CLOCK_MONOTONIC_RAW);
    return now;
}

#define nanosleep mock_nanosleep
static int nanosleep(const struct timespec *duration, struct timespec *unused) {
    (void)unused;
    long ns = duration->tv_nsec;
    assert(!duration->tv_sec && (ns == 150000000 || ns == 100000000 || ns == 50000000));
    now += ns;
    return 0;
}

static int posix_spawn(int *pid, char *path, void *a, void *b, char **args, char **env) {
    if (!strcmp(path, "/usr/bin/osascript")) {
        assert(!strcmp(args[0], path) && !strcmp(args[1], "-l") && !strcmp(args[2], "JavaScript"));
        assert(!strcmp(args[3], MENUFILE) && !strcmp(args[4], (flags & Hold1) ? "1" : "2"));
        assert(!args[5] && !env[0] && !a && !b && !(flags & (Other | Revoke)));
        ++dialogs;
        *pid = 21;
        return (flags & FailSpawn) ? EIO : 0;
    }
    assert(!strcmp(path, "/usr/bin/pmset") && !strcmp(args[0], path));
    assert(!strcmp(args[1], "displaysleepnow") && !args[2] && !env[0] && !a && !b);
    assert(uid == 501 && effective == uid && !(flags & Other));
    ++actions;
    *pid = 12;
    return (flags & FailSpawn) ? EIO : 0;
}

static int waitpid(int pid, int *status, int options) {
    if (pid == 21) {
        assert(!status && options == WNOHANG);
        return flags & Busy ? 0 : pid;
    }
    assert(pid == 12 && !status && !options);
    ++waits;
    return pid;
}

#define main agent
#include "DisplayKey.inc"
#undef main

static int run(const struct sample *s, unsigned len, char *arg) {
    char *args[] = {"agent", arg, NULL};
    samples = s;
    count = len;
    index_read = actions = waits = reads = dialogs = 0;
    now = 0;
    return agent(arg ? 2 : 1, args);
}

#define RUN(...) run((struct sample[]){__VA_ARGS__}, \
                     sizeof((struct sample[]){__VA_ARGS__}) / sizeof(struct sample), NULL)
#define S(n) {n, 0}
#define MENU(...) run((struct sample[]){__VA_ARGS__}, \
                     sizeof((struct sample[]){__VA_ARGS__}) / sizeof(struct sample), "--menu")

int main(void) {
    const struct sample probe[] = {S(8), S(9), S(9)};
    assert(!run(NULL, 0, NULL) && !actions && !now);
    assert(!RUN({0, Missing}) && !actions && !now);
    assert(!run(NULL, 0, "--check") && !actions && !now);
    assert(!run(probe, 3, "--check") && index_read == 1 && !actions && !now);
    assert(run(probe, 3, "--sleep") && !index_read);
    assert(RUN({1, BadSize}) && !actions);
    assert(RUN({1, Denied}) && !actions);
    uid = effective = 0;
    assert(run(probe, 3, NULL) && !index_read);
    uid = 501;
    assert(run(probe, 3, NULL) && !index_read);
    effective = uid;

    assert(!RUN(S(7), S(7), S(0), S(7), S(6), S(6)) && !actions && now == 900000000);
    assert(!RUN(S(0), S(1), S(1), S(1), S(2), S(2)) && actions == 2 && waits == 2);
    assert(now == 600000000);
    assert(!RUN(S(UINT32_MAX), S(0), S(1), S(1)) && actions == 1);
    assert(!RUN(S(0), S(1), S(0), S(1), S(1)) && !actions);
    assert(!RUN(S(0), S(1), S(2), S(2), S(2)) && actions == 1);
    assert(!RUN(S(0), {1, Late}, S(1)) && !actions);
    assert(!RUN(S(0), S(1), {1, Late}, S(1)) && !actions);
    assert(!RUN(S(0), {1, Other}, S(2), S(2)) && !actions);
    assert(!RUN(S(0), S(1), {1, Other}, S(2), S(2)) && !actions);
    assert(!RUN(S(0), S(1), {1, Denied}, S(1), S(1)) && !actions);
    assert(!RUN(S(0), S(1), {1, FailSpawn}, S(1), S(1)) && actions == 1 && !waits);
    assert(!RUN(S(0), {0, Hold1}) && !dialogs && !reads);
    assert(!MENU({0, Old}, S(1), S(1)) && reads == 1 && !dialogs && actions == 1);
    assert(!RUN(S(0), {0, TapGap}, S(1), S(1), S(2), S(2)) && actions == 1);
    assert(!RUN(S(0), S(1), {0, TapGap}, S(1), S(1)) && !actions);
    assert(!MENU(S(0), {0, HoldGap}, {0, Hold1}, {0, Hold1}, S(0), {0, Hold2})
           && dialogs == 1 && !actions);
    assert(!MENU(S(0), {1, HoldGap}, S(1), S(0), {0, Hold2}) && actions == 1 && dialogs == 1);
    assert(!MENU(S(0), {0, BothMissing}, {0, Hold1}, {0, Hold1}, {0, Hold2})
           && dialogs == 1 && !actions);
    assert(interrupted_read(EBUSY) && !interrupted_read(ENOENT) && !interrupted_read(ENOTSUP)
           && !interrupted_read(EINVAL) && !interrupted_read(EACCES));
    assert(!MENU({0, Hold1}, {0, Hold1}, S(0), {0, Hold1}) && !dialogs);
    assert(!MENU(S(0), {0, Hold1}, {0, Hold1}, S(0), {0, Hold2}) && dialogs == 2 && !actions);
    assert(!MENU(S(0), {0, Hold1 | Revoke}, {0, Hold1}) && !dialogs);
    assert(!MENU(S(0), {0, Hold1 | Other}, {0, Hold1}) && !dialogs);
    assert(!MENU(S(0), {0, Hold1 | Late}, {0, Hold1}) && !dialogs);
    assert(!MENU(S(0), {0, Hold1 | BadScript}, {0, Hold1}) && !dialogs);
    assert(!MENU(S(0), {0, Hold1 | FailSpawn}, {0, Hold1}) && dialogs == 1);
    assert(!MENU(S(0), {0, Hold1}, {0, Hold2 | Busy}, {1, Busy}, S(1), {0, Hold2})
           && dialogs == 1 && actions == 1 && waits == 1); // taps remain active during dialog
    return 0;
}
