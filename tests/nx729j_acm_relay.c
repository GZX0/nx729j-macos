// SPDX-License-Identifier: BSD-2-Clause-Patent
// The real select loop with short, partial and interrupted I/O.
#include <assert.h>
#include <errno.h>
#include <stddef.h>
#include <string.h>

#define ssize_t int
struct timeval { int seconds, usec; };
typedef unsigned fd_set;
#define FD_SETSIZE 32
#define FD_ZERO(s) (*(s)=0)
#define FD_SET(n,s) (*(s)|=1u<<(n))
#define FD_ISSET(n,s) (*(s)&(1u<<(n)))
#define F_GETFL 1
#define F_SETFL 2
#define O_NONBLOCK 4
static int fcntl(int fd, int cmd, ...) {
    assert(fd == 0 || fd == 1);
    assert(cmd == F_GETFL || cmd == F_SETFL);
    return 0;
}

static unsigned calls, fault, reads[2], writes[2];
static unsigned char data[2][20003];
static ssize_t read(int fd, void *out, size_t cap) {
    if (fault == 2) { errno = ECONNRESET; return -1; }
    if (fault == 3) { errno = EIO; return -1; }
    if (calls == 2) { errno = EAGAIN; return -1; }
    unsigned n = sizeof data[fd] - reads[fd];
    if (n > cap) n = (unsigned)cap;
    memcpy(out, data[fd] + reads[fd], n);
    reads[fd] += n;
    return (int)n;
}
static ssize_t write(int fd, void *src, size_t bytes) {
    if (calls == 4) { errno = EINTR; return -1; }
    unsigned n = bytes > 173 ? 173 : (unsigned)bytes;
    assert(n && writes[fd] + n <= sizeof data[0]);
    assert(!memcmp(src, data[1-fd] + writes[fd], n));
    writes[fd] += n;
    return (int)n;
}
static int select(int n, fd_set *r, fd_set *w, void *ignore, struct timeval *tv) {
    assert(!ignore && tv->seconds == 12 && n == 2 && ++calls < 1000);
    if (fault == 1) return 0;
    if (calls == 1) { errno = EINTR; return -1; }
    for (unsigned i = 0; i < 2; ++i) {
        assert(!!FD_ISSET(i, r) != !!FD_ISSET(1-i, w));
        if (reads[i] == sizeof data[0] && writes[i] != sizeof data[0]) *r &= ~(1u << i);
    }
    return 1;
}
#include "Relay.inc"

int main(void) {
    for (unsigned i = 0; i < sizeof data[0]; ++i) {
        data[0][i] = (unsigned char)i;
        data[1][i] = (unsigned char)(i ^ 123);
    }
    assert(relay(0, 1, 12) == 0 && writes[0] == sizeof data[0] && writes[1] == sizeof data[0]);
    for (fault = 1; fault <= 3; ++fault) assert(relay(0, 1, 12) == (fault == 2 ? 0 : -1));
    assert(relay(FD_SETSIZE, 1, 12) == -1);
}
