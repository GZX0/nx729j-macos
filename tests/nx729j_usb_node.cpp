// SPDX-License-Identifier: BSD-2-Clause-Patent
// Compile the actual XNU callbacks against a deterministic mock. A
// callback can interleave another operation only at a lock drop.
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <string.h>
#include <sys/types.h>
#ifdef _WIN32
using u_long = unsigned long;
using caddr_t = char *;
#endif

struct IOLock { bool held; };
static IOLock lock{};
static void IOLockLock(IOLock *l) { assert(l == &lock && !l->held); l->held = true; }
static void IOLockUnlock(IOLock *l) { assert(l == &lock && l->held); l->held = false; }
static IOLock *IOLockGetMachLock(IOLock *l) { return l; }
static uint32_t caller = 501;
static uint32_t kauth_getuid() { return caller; }

struct proc {};
struct selinfo { bool waiting; };
struct uio { uint8_t *next; int64_t remaining; uint64_t iov; bool user = true; };
static bool uio_isuserspace(uio *u) { return u->user; }
static int64_t uio_resid(uio *u) { return u->remaining; }
static uint64_t uio_curriovlen(uio *u) { return u->iov; }
static uintptr_t uio_curriovbase(uio *u) { return uintptr_t(u->next); }
static void uio_update(uio *u, unsigned n) {
    assert(lock.held && n && n <= u->iov && n <= u->remaining);
    u->remaining -= n;
    u->iov -= n;
    u->next += n;
}
static void (*duringCopy)();
static int moveBytes(const void *src, void *dest, unsigned n) {
    assert(!lock.held && n);
    if (duringCopy) {
        auto run = duringCopy;
        duringCopy = nullptr;
        run();
    }
    if (!src || !dest) return EFAULT;
    memcpy(dest, src, n);
    return 0;
}
static int copyin(uintptr_t addr, void *p, unsigned n) { return moveBytes((void *)addr, p, n); }
static int copyout(const void *p, uintptr_t addr, unsigned n) { return moveBytes(p, (void *)addr, n); }

constexpr int FREAD = 1, FWRITE = 2, O_NONBLOCK = 4, IO_NDELAY = 8;
constexpr int PZERO = 22, PCATCH = 256, DEVFS_CHAR = 0;
constexpr u_long FIONBIO = 11, FIOASYNC = 12, FIONREAD = 13;
static unsigned records, signals, wakes;
static void selrecord(proc *, selinfo *s, void *queue) {
    assert(lock.held && queue);
    ++records;
    s->waiting = true;
}
static void selwakeup(selinfo *s) {
    assert(lock.held);
    if (s->waiting) ++signals;
    s->waiting = false;
}
static void *waitAddress;
static void wakeup(void *addr) {
    assert(lock.held && (!waitAddress || waitAddress == addr));
    ++wakes;
}
static int (*duringWait)();
static int msleep(void *addr, IOLock *l, int options, const char *, void *) {
    assert(lock.held && duringWait && options == (PZERO | PCATCH));
    waitAddress = addr;
    const unsigned before = wakes;
    auto run = duringWait;
    duringWait = nullptr;
    IOLockUnlock(l);
    const int err = run();
    IOLockLock(l);
    assert(err || wakes != before);
    waitAddress = nullptr;
    return err;
}

struct tty;
struct buf;
struct cdevsw {
    int (*open)(dev_t, int, int, proc *);
    int (*close)(dev_t, int, int, proc *);
    int (*read)(dev_t, uio *, int);
    int (*write)(dev_t, uio *, int);
    int (*ioctl)(dev_t, u_long, caddr_t, int, proc *);
    int (*stop)(tty *, int);
    int (*reset)(int);
    tty **ttys;
    int (*select)(dev_t, int, void *, proc *);
    int (*mmap)();
    void (*strat)(buf *);
    int (*getc)(), (*putc)();
    int type;
};
static dev_t dev;
static const cdevsw *driver;
static bool failAdd, failNode;
static unsigned removals;
#ifndef makedev
static dev_t makedev(int idx, int minor) { return dev_t((idx << 24) | minor); }
#endif
static int cdevsw_add(int n, const cdevsw *ops) {
    assert(!lock.held && n == -1 && !driver);
    if (failAdd) return -1;
    driver = ops;
    return 17;
}
static int cdevsw_remove(int n, const cdevsw *ops) {
    assert(!lock.held && n == 17 && driver == ops);
    ++removals;
    driver = nullptr;
    return n;
}
static void *devfs_make_node(dev_t d, int kind, uint32_t uid, uint32_t gid, int mode, const char *name) {
    assert(!lock.held && d == makedev(17, 0) && kind == DEVFS_CHAR);
    assert(uid == 501 && !gid && mode == 0600 && !strcmp(name, "nx729j-acm"));
    assert(driver->open(d, 3, 0, nullptr) == ENXIO); // publication not yet complete
    dev = d;
    return failNode ? nullptr : &dev;
}

#define NX_USB_NODE_HOST_TEST 1
#include "NxUsbNode.cpp"

#ifndef NX_USB_WORKER_HOST_TEST
static nx_usb::Acm acm{};
static unsigned kicks;
static uint32_t front = 501;
static bool isForeground(void *ctx, uint32_t user) {
    assert(lock.held && ctx == &acm);
    return user == front;
}
static void kick(void *ctx) {
    assert(lock.held && ctx == &acm);
    ++kicks;
}
static int openFd(int mode = FREAD | FWRITE) { return driver->open(dev, mode, 0, nullptr); }
static void closeFd() { assert(!driver->close(dev, 0, 0, nullptr)); }
static int control(u_long cmd, int &v) {
    return driver->ioctl(dev, cmd, reinterpret_cast<char *>(&v), 0, nullptr);
}
static int ready(int which) { return driver->select(dev, which, &dev, nullptr); }
template<class F> static void usb(F action) {
    IOLockLock(&lock);
    action();
    nx_usb::nodeChangedLocked();
    IOLockUnlock(&lock);
}
static void dtr(bool high) { usb([&] { acm.lineState(0, high ? 1 : 0); }); }
static void cycle() { dtr(false); dtr(true); }
static void login(uint32_t uid) { usb([&] { front = uid; }); }
static void post(uint8_t *p, unsigned n) { usb([&] { acm.rxData(0, p, n); }); }
static void take(uint8_t *p, unsigned n) { usb([&] { assert(acm.txFill(0, p, n) == n); }); }
static int interrupt() { return EINTR; }
static uint8_t msg[] = {0xff, 0, 'S', 'S', 'H', 13, 10}, buffer[32768];

static void registration() {
    nx_usb::NodeBackend b{&acm, &lock, 501, &acm, isForeground, kick, [](void *) { return true; }};
    auto bad = b;
    bad.user = 0;
    assert(nx_usb::publishNode(bad) == EINVAL);
    bad.user = UINT32_MAX;
    assert(nx_usb::publishNode(bad) == EINVAL);
    bad = b;
    bad.foregroundLocked = nullptr;
    assert(nx_usb::publishNode(bad) == EINVAL);
    bad = b;
    bad.callerLocked = nullptr;
    assert(nx_usb::publishNode(bad) == EINVAL);
    failAdd = true;
    assert(nx_usb::publishNode(b) == ENXIO && !driver);
    failAdd = false;
    failNode = true;
    assert(nx_usb::publishNode(b) == ENXIO && !driver && removals == 1);
    failNode = false;
    assert(!nx_usb::publishNode(b) && nx_usb::publishNode(b) == EBUSY);
    assert(driver->open(dev + 1, 3, 0, nullptr) == ENXIO);
    assert(openFd(FREAD) == EACCES && openFd(FWRITE) == EACCES);
    caller = 0;
    assert(openFd() == EACCES);
    caller = 502;
    assert(openFd() == EACCES);
    caller = 501;
    assert(openFd(3 | O_NONBLOCK) == EWOULDBLOCK);
    duringWait = interrupt;
    assert(openFd() == EINTR);
    duringWait = [] { login(502); login(501); return 0; };
    assert(openFd() == EACCES);
    duringWait = [] {
        assert(openFd(3 | O_NONBLOCK) == EBUSY);
        duringWait = [] { dtr(true); return 0; };
        usb([] { acm.lineState(0, 2); }); // RTS alone is not a session
        return 0;
    };
    assert(!openFd() && kicks == 1 && openFd() == EBUSY);
}

static void streams() {
    int value = 1;
    assert(!control(FIONBIO, value) && control(FIOASYNC, value) == ENOTTY);
    value = 0;
    assert(!control(FIOASYNC, value) && control(100, value) == ENOTTY);
    assert(!control(FIONREAD, value) && !value);
    assert(ready(FWRITE) && !ready(FREAD) && records == 1);
    usb([] {}); // no bytes, no readiness change
    assert(!signals);
    uio rx{buffer, 7, 7}, tx{msg, 7, 3};
    assert(driver->read(dev, &rx, IO_NDELAY) == EWOULDBLOCK);
    duringWait = interrupt;
    assert(driver->read(dev, &rx, 0) == EINTR && rx.remaining == 7);
    caller = 502;
    assert(driver->read(dev, &rx, 0) == EACCES && driver->write(dev, &tx, 0) == EACCES);
    assert(control(FIONREAD, value) == EACCES);
    caller = 501;
    duringWait = [] { post(msg, 7); return 0; };
    assert(!driver->read(dev, &rx, 0) && !rx.remaining && !memcmp(buffer, msg, 7));
    assert(signals == 1 && !driver->read(dev, &rx, 0)); // zero length
    assert(!driver->write(dev, &tx, IO_NDELAY) && tx.remaining == 4); // first iovec only
    tx.iov = 4;
    assert(!driver->write(dev, &tx, IO_NDELAY) && !tx.remaining);
    take(buffer, 7);
    assert(!memcmp(buffer, msg, 7));
    uio all{buffer, 32768, 32768};
    while (all.remaining) assert(!driver->write(dev, &all, IO_NDELAY));
    tx = {msg, 7, 7};
    assert(!ready(FWRITE) && driver->write(dev, &tx, IO_NDELAY) == EWOULDBLOCK);
    duringWait = interrupt;
    assert(driver->write(dev, &tx, 0) == EINTR && tx.remaining == 7);
    duringWait = [] { take(buffer, 2); return 0; };
    assert(!driver->write(dev, &tx, 0) && tx.remaining == 5 && signals == 2);
    take(buffer, 32768);
    assert(!memcmp(buffer + 32766, msg, 2) && ready(FWRITE));
    uio fault{nullptr, 7, 7};
    assert(driver->write(dev, &fault, 0) == EFAULT && fault.remaining == 7 && ready(FWRITE));
    post(msg, 7);
    assert(!control(FIONREAD, value) && value == 7);
    assert(driver->read(dev, &fault, 0) == EFAULT && fault.remaining == 7);
    assert(!driver->read(dev, &fault, 0) && fault.remaining == 7);
    closeFd();
    assert(openFd(3 | O_NONBLOCK) == EWOULDBLOCK); // DTR is still high
}

static void epochs() {
    cycle();
    assert(!openFd());
    uio tx{msg, 7, 7}, rx{buffer, 7, 7};
    const unsigned before = signals;
    assert(!ready(FREAD));
    duringCopy = [] {
        uio other{msg, 7, 7};
        assert(!ready(FWRITE) && driver->write(dev, &other, IO_NDELAY) == EWOULDBLOCK);
        cycle();
        assert(openFd() == EBUSY);
    };
    assert(driver->write(dev, &tx, 0) == EPIPE && tx.remaining == 7);
    assert(signals == before + 2); // hangup woke both select lanes
    assert(ready(FREAD) && ready(FWRITE) && !driver->read(dev, &rx, 0) && rx.remaining == 7);
    closeFd();
    assert(!openFd());
    usb([] { assert(!acm.txFill(0, buffer, 7)); });
    post(msg, 7);
    duringCopy = [] { cycle(); };
    assert(!driver->read(dev, &rx, 0) && rx.remaining == 7);
    closeFd();
    assert(!openFd() && driver->read(dev, &rx, IO_NDELAY) == EWOULDBLOCK);
    duringWait = [] { cycle(); return 0; };
    assert(!driver->read(dev, &rx, 0) && rx.remaining == 7);
    closeFd();
    assert(!openFd());
    post(msg, 7);
    login(502);
    assert(driver->read(dev, &rx, 0) == EACCES);
    login(501);
    assert(!driver->read(dev, &rx, 0) && rx.remaining == 7);
    closeFd();
    assert(openFd(3 | O_NONBLOCK) == EWOULDBLOCK);
}

static int disable() {
    IOLockLock(&lock);
    nx_usb::disableNodeLocked();
    IOLockUnlock(&lock);
    return 0;
}
int main(int argc, char **) {
    registration();
    streams();
    epochs();
    duringWait = disable;
    if (argc == 1) {
        cycle();
        assert(!openFd());
        uio rx{buffer, 1, 1};
        assert(!driver->read(dev, &rx, 0) && rx.remaining == 1);
        assert(driver->write(dev, &rx, 0) == EPIPE);
        closeFd();
    } else {
        assert(openFd() == ENXIO);
    }
    assert(!duringWait && !duringCopy && !lock.held && openFd() == ENXIO);
}
#endif
