// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "NxUsbAcm.h"
#include <assert.h>
#include <string.h>
using namespace nx_usb;

static void stream() {
    Acm port{};
    uint8_t bytes[33280], rx[33280];
    for (unsigned i = 0; i < sizeof bytes; ++i) bytes[i] = uint8_t(i);
    port.lineState(1, 3);
    port.lineState(0, 2);
    assert(!port.acquire() && !port.rxSpace(0));
    port.lineState(0, 1);
    assert(!port.rxSpace(0));
    auto first = port.acquire();
    assert(first && !port.acquire() && !port.rxSpace(1));
    port.lineState(0, 3);
    assert(port.live(first) && !port.acquire());
    assert(port.write(first, bytes, sizeof bytes) == 32768);
    assert(!port.writable(first) && !port.txFill(1, rx, sizeof rx));
    assert(port.txFill(0, rx, 251) == 251 && !memcmp(rx, bytes, 251));
    assert(port.write(first, bytes, 251) == 251);
    assert(port.txFill(0, rx, sizeof rx) == 32768 && !memcmp(rx, bytes + 251, 32768));
    port.rxData(0, bytes, 32768);
    assert(!port.rxSpace(0) && port.readable(first) == 32768);
    assert(port.read(first, rx, 512) == 512 && !memcmp(rx, bytes, 512));
    assert(port.rxSpace(0) == 512);
    assert(port.write(first, bytes, 512) == 512);
    port.lineState(0, 2);
    port.lineState(0, 1);
    auto second = port.acquire();
    assert(second && first != second && !port.live(first) && !port.readable(second));
    port.close(first);
    assert(!port.write(first, bytes, 1) && !port.read(first, rx, 1));
    assert(port.live(second) && !port.txFill(0, rx, sizeof rx));
    port.rxData(0, bytes, sizeof bytes);
    assert(!port.live(second) && !port.acquire() && !port.rxSpace(0));
    port.lineState(0, 0);
    port.lineState(0, 3);
    auto third = port.acquire();
    assert(port.live(third));
    port.close(third);
    assert(!port.live(third) && !port.acquire());
}

#if WITH_GADGET
#include "NxUsbSerial.h"
using namespace nx_usb::dma;
using namespace sm8750usb::dwc3;
static uint8_t buffer[kBytes + kTableBytes];
static uint64_t pool[2 * kTableBytes / 8];
static Window w{buffer + ((-uintptr_t(buffer)) & 0x3fff), kBytes,
                pool + (((-uintptr_t(pool)) & 0x3fff) / 8), kTableBytes};

// Register and transfer model. No host USB stack, physical address or
// Windows device enumeration is involved.
struct Board {
    bool owned = true, mapped = true;
    unsigned writes = 0, eventAt = 0;
    uint64_t now = 0;
    uint32_t regs[0x1000 / 4]{}, transfer[6]{};
    Board() {
        reg(GCTL) = GCTL_PRTCAP_DEVICE;
        reg(GSNPSID) = 0x33310000;
        reg(DSTS) = DSTS_DEVCTRLHLT;
    }
    bool snapshot(Grant &g) {
        g = {{Halted, 0xa00, 0, 7, 3, 0x33310000, 0x2000, 0x408002,
              0, 0x400000, 0x210005}, 1, 0x40, 9, 0x1011, owned, true, true};
        return true;
    }
    bool page(const void *ptr, Page &p) {
        const uintptr_t a = uintptr_t(ptr);
        const bool table = a - uintptr_t(w.tables) < kTableBytes;
        uint64_t pa = table ? 0xb0000000 + a - uintptr_t(w.tables) : 0xa0000000 + a - uintptr_t(w.data);
        p = {pa, true, true, true};
        return true;
    }
    bool installed(const Config &c) { return mapped && c.sid == kSid && c.iova == kIova; }
    bool held(const Config &c) { return owned && installed(c); }
    uint32_t &reg(uint32_t off) {
        assert(!(off & 3) && off >= 0xc100 && off < 0xc860);
        return regs[(off - 0xc000) / 4];
    }
    uint32_t rd(uint32_t off) { assert(owned); return reg(off); }
    void wr(uint32_t off, uint32_t v) {
        assert(owned && mapped);
        ++writes;
        if (off == GEVNTCOUNT) { assert(v <= reg(off)); reg(off) -= v; return; }
        if (off == DCTL) {
            v &= ~DCTL_CSFTRST;
            reg(DSTS) = v & DCTL_RUN_STOP ? 0 : DSTS_DEVCTRLHLT;
        }
        if (off >= 0xc800 && (off & 15) == 12) {
            const unsigned ep = (off - 0xc800) >> 4;
            assert(ep < 6);
            if ((v & 15) == CMD_STARTTRANSFER) {
                assert(!transfer[ep] && !reg(off - 4));
                transfer[ep] = reg(off - 8);
                assert(transfer[ep] - kIova <= kBytes - 16);
                v |= 1 << 16;
            } else if ((v & 15) == CMD_ENDTRANSFER) {
                transfer[ep] = 0;
            }
            v &= ~DEPCMD_CMDACT;
        }
        reg(off) = v;
    }
    void barrier() {}
    void udelay(unsigned n) { now += n; }
    uint64_t nowUs() { return now; }
    void event(uint32_t ev) {
        memcpy(w.data + eventAt, &ev, 4);
        eventAt = (eventAt + 4) % 4096;
        reg(GEVNTCOUNT) += 4;
    }
    void done(unsigned ep, const uint8_t *out = nullptr, unsigned n = 0) {
        assert(transfer[ep]);
        uint32_t t[4];
        auto *trb = w.data + (transfer[ep] - kIova);
        memcpy(t, trb, sizeof t);
        const auto length = trbResidual(t[2]);
        assert(t[3] & TRB_HWO);
        assert(!t[1] && t[0] >= kIova && length <= kBytes && t[0] - kIova <= kBytes - length);
        if (ep & 1) {
            assert(length == n && (!n || !memcmp(w.data + (t[0] - kIova), out, n)));
        } else if (n) {
            assert(n <= length);
            memcpy(w.data + (t[0] - kIova), out, n);
        }
        t[2] = length - n;
        t[3] &= ~TRB_HWO;
        memcpy(trb, t, sizeof t);
        transfer[ep] = 0;
        event(ep << 1 | EPT_XFER_COMPLETE << 6);
    }
    void command(Serial<Board> &dev, uint8_t kind, uint8_t request, uint8_t value) {
        const uint8_t setup[] = {kind, request, value, 0, 0, 0, 0, 0};
        done(0, setup, 8);
        assert(dev.poll());
        event(2 | EPT_XFER_NOT_READY << 6 | EP0_NOTREADY_STATUS << 12);
        assert(dev.poll());
        done(1);
        assert(dev.poll());
    }
};

static void exercise() {
    Board b{};
    Config c{};
    assert(build(b, w, {1, false}, c) == Status::Ok);
    Serial<Board> rejected{};
    b.mapped = false;
    assert(!rejected.start(b, w, c) && !b.writes && rejected.phase() == Phase::Rejected);
    b.mapped = true;
    w.tables[1025] ^= 4096;
    Serial<Board> bad{};
    assert(!bad.start(b, w, c) && !b.writes);
    w.tables[1025] ^= 4096;
    b.reg(GSTS) = GSTS_CURMOD_HOST;
    Serial<Board> host{};
    assert(!host.start(b, w, c) && !host.halt() && !b.writes);
    b.reg(GSTS) = GSTS_CURMOD_DEVICE;
    Serial<Board> dev{};
    assert(dev.start(b, w, c) && dev.phase() == Phase::Online);
    assert(!dev.start(b, w, c));
    assert(b.reg(GEVNTADRLO) == kIova && !b.reg(GEVNTADRHI));
    b.event(1 | DEVT_RESET << 8);
    b.event(1 | DEVT_CONNECT_DONE << 8);
    assert(dev.poll());
    b.command(dev, 0, 5, 1);
    b.command(dev, 0, 9, 1);
    assert(b.reg(DALEPENA) == 0x3b && !dev.pipe().acquire());
    uint8_t msg[] = {'S','S','H',0,0xff,0x0d,0x0a}, reply[sizeof msg];
    for (unsigned i = 0; i < 2; ++i) {
        b.command(dev, 0x21, 0x22, 1);
        auto session = dev.pipe().acquire();
        assert(session && !dev.pipe().readable(session));
        assert(dev.poll() && b.transfer[4] && !b.transfer[5]);
        b.done(4, msg, sizeof msg);
        assert(dev.poll() && dev.pipe().read(session, reply, sizeof reply) == sizeof reply);
        assert(!memcmp(msg, reply, sizeof msg));
        assert(dev.pipe().write(session, reply, sizeof reply) == sizeof reply);
        assert(dev.poll());
        b.done(5, msg, sizeof msg);
        assert(dev.poll());
        // Leave both directions pending when DTR drops.
        assert(dev.pipe().write(session, msg, 2) == 2 && dev.poll() && b.transfer[4] && b.transfer[5]);
        b.command(dev, 0x21, 0x22, 0);
        assert(!dev.pipe().live(session) && !b.transfer[4] && !b.transfer[5]);
    }
    b.command(dev, 0x21, 0x22, 1);
    auto session = dev.pipe().acquire();
    assert(session && dev.poll());
    b.command(dev, 0, 9, 0);
    assert(!dev.pipe().live(session) && !b.transfer[4]);
    b.owned = false;
    unsigned writes = b.writes;
    assert(!dev.poll() && !dev.halt() && b.writes == writes && dev.phase() == Phase::Retained);
    b.owned = true;
    assert(dev.halt() && dev.phase() == Phase::Stopped);
    uint8_t desc[128]{};
    assert(sm8750usb::stringDescriptor(desc, sizeof desc, 3) == 20);
    for (unsigned i = 0; i < 9; ++i) assert(desc[2 + 2 * i] == "NX729JACM"[i]);
    assert(!sm8750usb::stringDescriptor(desc, sizeof desc, 5));
    assert(sm8750usb::configDescriptor(desc, sizeof desc, 2, true, 1, false) == 75);
    assert(desc[4] == 2 && desc[22] == 2 && desc[23] == 2);
}
#endif
int main() {
    stream();
#if WITH_GADGET
    exercise();
#endif
}
