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
#include "NxUsbBus.h"
using namespace nx_usb::dma;
using namespace sm8750usb::dwc3;
static uint8_t buffer[kBytes + kTableBytes];
static uint64_t pool[2 * kTableBytes / 8];
static Window w{buffer + ((-uintptr_t(buffer)) & 0x3fff), kBytes,
                pool + (((-uintptr_t(pool)) & 0x3fff) / 8), kTableBytes};

// Register and transfer model. No host USB stack, physical address or
// Windows device enumeration is involved.
struct Board {
    bool owned = true, mapped = true, resetOk = true, runOk = true, changeRole = false;
    bool eventRace = false, locked = false, busy = false, badConfig = false;
    bool lockStream() { assert(!locked); locked = !busy; return locked; }
    void unlockStream() { assert(locked); locked = false; }
    unsigned starts = 0, stops = 0, after = 0, before = 0;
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
    bool afterReset(const Config &c) {
        assert(held(c) && reg(DSTS) == DSTS_DEVCTRLHLT && !reg(GEVNTADRLO) && !starts);
        ++after;
        return resetOk;
    }
    bool beforeRun(const Config &c) {
        assert(held(c) && reg(DSTS) == DSTS_DEVCTRLHLT && reg(GEVNTADRLO) == kIova && !starts && after == 1);
        ++before;
        if (changeRole) reg(GSTS) = GSTS_CURMOD_HOST;
        return runOk;
    }
    uint32_t rd(uint32_t off) {
        assert(owned);
        if (off == GEVNTCOUNT && eventRace) { eventRace = false; reg(off) = 4097; return 0; }
        return reg(off);
    }
    void wr(uint32_t off, uint32_t v) {
        assert(owned && mapped && !locked);
        if (off == DCFG && badConfig) v |= 4;
        ++writes;
        if (off == GEVNTCOUNT) { assert(v <= reg(off)); reg(off) -= v; return; }
        if (off == DCTL) {
            if (v & DCTL_RUN_STOP) ++starts;
            if (!(v & DCTL_RUN_STOP) && (reg(off) & DCTL_RUN_STOP)) ++stops;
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
    template<class Port>
    void command(Port &dev, uint8_t kind, uint8_t request, uint8_t value) {
        const uint8_t setup[] = {kind, request, value, 0, 0, 0, 0, 0};
        done(0, setup, 8);
        assert(dev.poll());
        event(2 | EPT_XFER_NOT_READY << 6 | EP0_NOTREADY_STATUS << 12);
        assert(dev.poll());
        done(1);
        assert(dev.poll());
    }
};

// End-to-end owner test. GSNPSID, GCTL, DCTL, DSTS, GHWPARAMS0/3
// follow the device's Link capture. SMMU and FIFO are synthetic.
struct DeviceBus : Board {
    uint32_t smmu[0x8000/4]{};
    unsigned fault, locks = 0, unlocks = 0, probes = 0, stores = 0;
    bool clean = false, voltage = true;
    explicit DeviceBus(unsigned f) : fault(f) {
        reg(GSNPSID) = 0x33313130;
        reg(GCTL) = 0x102001;
        reg(DCTL) = 0xf00000;
        reg(DSTS) = 0xd2b8b4;
        reg(GHWPARAMS0) = 0x4020400a;
        reg(GHWPARAMS1) = 1 << 15;
        reg(GHWPARAMS3) = 0x10420086;
        reg(GHWPARAMS7) = (197u << 16) | 83;
        reg(GTXFIFOSIZ0) = 11;
        reg(GTXFIFOSIZ0 + 4) = (11 << 16) | 5;
        reg(GTXFIFOSIZ0 + 8) = (16 << 16) | 67;
        reg(GRXFIFOSIZ0) = 197;
        smmu[0] = 0x400; smmu[8] = 0x48000008; smmu[9] = 0x10000004; smmu[10] = 0x1022;
        smmu[0x800/4] = 0x80000060; smmu[0xc00/4] = 1;
        if (f == 4) smmu[0x808/4] = 0x803f0043;
        if (f == 5) reg(GRXFIFOSIZ0)--;
        if (f == 6) reg(GEVNTCOUNT) = 4;
    }
    uint64_t claimPeripheral(Window area) {
        assert(area.data == w.data && area.tables == w.tables);
        return fault == 1 ? 0 : 23;
    }
    bool peripheralHeld(uint64_t id) {
        assert(id == 23);
        return owned && voltage && fault != 2;
    }
    bool dualPeripheralReady(uint64_t) { assert(false); return false; }
    bool writeDualScratch(uint64_t, uint32_t) { assert(false); return false; }
    bool isolatedVm(uint64_t) { assert(false); return false; }
    bool hsPeripheralReady(uint64_t) { assert(false); return false; }
    Vbus physicalVbus(uint64_t) { assert(false); return Vbus::Unknown; }
    bool writeScratch(uint64_t, uint32_t) { assert(false); return false; }
    bool coherent(uint64_t id) { assert(id == 23 && locked); return fault != 3; }
    bool lockStream() {
        assert(!locked);
        ++locks;
        if ((fault >= 7 && fault <= 10) && locks == fault - 6) return false;
        locked = true;
        if (fault == 11 && locks == 2) smmu[0x808/4] = 0x80000040;
        if (fault == 12 && locks == 3) smmu[0x6020/4] ^= 0x1000;
        if (fault == 13 && locks == 4) smmu[0x6058/4] = 1;
        return true;
    }
    void unlockStream() { assert(locked); locked = false; ++unlocks; }
    bool readPhysical(uint64_t pa, uint32_t &v) {
        assert(owned && voltage);
        if (pa == 0x139008 || pa == 0x15001c) v = 0x10000;
        else if (pa == 0x139060 || pa == 0x139064 || pa == 0x139068 ||
                 pa == 0x1fd5108 || pa == 0x1fd5118) v = 1;
        else if (pa >= 0x100000 && pa < 0x180000) v = 0;
        else if (pa == gluePage + 0x808) v = 0;
        else if (pa == gluePage + 0x810) v = fault == 14 ? 0 : 0x10100000;
        else if (pa == gluePage + 0x830) v = fault == 15 ? 0 : 0x01000000;
        else {
            assert(pa >= dwcPage && pa < dwcPage + 0x1000);
            v = rd(uint32_t(pa - dwcPage + 0xc000));
        }
        return true;
    }
    bool load32(uint32_t reg, uint32_t &word) {
        assert(locked && reg < sizeof smmu);
        word = smmu[reg / 4];
        return true;
    }
    bool store32(uint32_t reg, uint32_t word) {
        assert(locked && reg < sizeof smmu && clean && !writes);
        if (reg == 0xc04 || reg == 0x804) assert(probes == 32);
        smmu[reg / 4] = word;
        ++stores;
        return true;
    }
    bool store64(uint32_t reg, uint64_t word) {
        assert(locked && reg == 0x6800 && word == kIova + probes * 4096);
        ++probes;
        return true;
    }
    bool load64(uint32_t reg, uint64_t &word) {
        assert(locked && reg == 0x6050 && probes);
        word = 0xa0000000 + (probes - 1) * 4096;
        if (fault == 16 && probes == 8) word |= 1;
        return true;
    }
    bool cleanToPoC(void *p, unsigned bytes) {
        assert(locked && p == w.tables && bytes == kTableBytes && !clean);
        clean = true;
        return true;
    }
    void wr(uint32_t off, uint32_t value) {
        assert(!locked && probes == 32 && smmu[0x804/4] == 0x80000040);
        Board::wr(off, value);
        if (off == DCTL && !(value & DCTL_RUN_STOP)) reg(DSTS) = 0xd2b8b4;
        if (fault == 17 && off == DCTL && (value & DCTL_CSFTRST)) reg(GRXFIFOSIZ0)--;
        if (fault == 18 && off == GEVNTSIZ) reg(GEVNTADRHI) = 1;
    }
};
static void owner() {
    for (unsigned i = 0; i <= 18; ++i) {
        DeviceBus b(i);
        nx_usb::Owner<DeviceBus> o(b);
        assert(o.start(w) == !i && !b.locked && b.starts == !i);
        assert(!o.start(w) && b.smmu[0x800/4] == 0x80000060 && b.smmu[0xc00/4] == 1);
        assert(b.locks == b.unlocks + (i >= 7 && i <= 10));
        if (i == 16) {
            assert(b.probes == 8 && o.mapping() == StreamState::Retained && !b.smmu[0x804/4]);
        } else if ((i >= 1 && i <= 7) || i == 14 || i == 15) {
            assert(!b.stores && !b.writes);
        } else {
            assert(o.mapping() == StreamState::Mapped && b.probes == 32);
        }
        if (i) {
            assert(!o.poll());
            if (i == 8 || i == 11) assert(!b.writes);
            continue;
        }
        assert(b.locks == 4);
        b.event(1 | DEVT_RESET << 8);
        b.event(1 | DEVT_CONNECT_DONE << 8);
        assert(o.poll());
        b.command(o, 0, 5, 1);
        b.command(o, 0, 9, 1);
        b.command(o, 0x21, 0x22, 1);
        const uint64_t id = o.pipe().acquire();
        uint8_t packet[] = {0x13, 0, 0xff, 0x0a, 0x0d}, rx[sizeof packet];
        assert(id && o.poll() && b.transfer[4]);
        b.done(4, packet, sizeof packet);
        assert(o.poll() && o.pipe().read(id, rx, sizeof rx) == sizeof rx);
        assert(!memcmp(packet, rx, sizeof rx));
        assert(o.pipe().write(id, rx, sizeof rx) == sizeof rx && o.poll());
        b.done(5, packet, sizeof packet);
        assert(o.poll() && b.locks == 4 && b.unlocks == 4);
        b.voltage = false;
        unsigned writes = b.writes;
        assert(!o.poll() && !o.halt() && b.writes == writes && !o.pipe().live(id));
    }
}

// Wire: the captured register geometry and FIFO layout, plus *synthetic*
// slot usage, HS-only PHY, cable detector and ownership. No hardware IO.
static uint32_t wireRegs[0xc6000/4];
struct WireBus : DeviceBus {
    bool isolated = true, ready = true;
    Vbus vbus = Vbus::Present;
    uint32_t hs = 0x10000000;
    unsigned changes = 0, tlb = 0;
    explicit WireBus(unsigned scenario) : DeviceBus(0) {
        fault = scenario;
        reg(GSTS) = 0x7e800000;
        reg(DSTS) = 0xd24a74;
        reg(GHWPARAMS1) = 0x1092486;
        reg(0xc158) = 0x1834003f;
        reg(GHWPARAMS7) = 0x8a00d86;
        reg(GTXFIFOSIZ0) = 0x43;
        reg(GTXFIFOSIZ0 + 4) = 0x43030d;
        reg(GTXFIFOSIZ0 + 8) = 0x3500083;
        reg(GRXFIFOSIZ0) = 0x313;
        memset(wireRegs, 0, sizeof wireRegs);
        wireRegs[0] = 0x2c0406;
        wireRegs[8] = 0x4c017e69;
        wireRegs[9] = 0x60000046;
        wireRegs[10] = 0x5111;
        wireRegs[0x800/4] = 0x80000060;
        wireRegs[0xc00/4] = 1;
        if (scenario == 2) isolated = false;
        if (scenario == 3) ready = false;
        if (scenario == 4) vbus = Vbus::Unknown;
        if (scenario == 5) vbus = Vbus::Absent;
        if (scenario == 6) wireRegs[0x808/4] = 0x803f0043;
        if (scenario == 7) ++wireRegs[8];
        if (scenario == 8) hs |= 1;
        if (scenario == 16) { // unrouted but enabled legacy display context
            wireRegs[0x80000/4] = 1;
            wireRegs[0x1000/4] = 0x10000;
            wireRegs[0x1800/4] = 1;
        }
    }
    bool peripheralHeld(uint64_t id) { assert(id == 23); return owned && voltage; }
    bool coherent(uint64_t id) { assert(id == 23 && locked); return true; }
    bool lockStream() { ++locks; return Board::lockStream(); }
    bool isolatedVm(uint64_t id) { assert(id == 23); return isolated; }
    bool hsPeripheralReady(uint64_t id) { assert(id == 23 && isolated); return ready; }
    Vbus physicalVbus(uint64_t id) { assert(id == 23 && isolated); return vbus; }
    bool readPhysical(uint64_t pa, uint32_t &v) {
        if (pa == gluePage + 0x808) v = 4;
        else if (pa == gluePage + 0x810) v = hs;
        else if (pa == gluePage + 0x830) v = 0;
        else return DeviceBus::readPhysical(pa, v);
        return true;
    }
    bool writeScratch(uint64_t pa, uint32_t word) {
        assert(!locked && isolated && ready && pa == gluePage + 0x810 && changes < 2);
        assert((reg(DSTS) & DSTS_DEVCTRLHLT) && reg(GEVNTADRLO) == kIova);
        assert(word == (hs ^ 0x100000) && vbus != Vbus::Unknown);
        if (!changes) assert(!starts && vbus == Vbus::Present && reg(DALEPENA) == 3);
        else assert(starts == 1 && stops == 1);
        hs = word;
        ++changes;
        return fault != 11;
    }
    bool load32(uint32_t off, uint32_t &word) {
        assert(locked && off < sizeof wireRegs);
        if (off >= 0x80000) assert((off & 4095) < 0x800 && (off & 4095) != 0x50);
        word = wireRegs[off/4];
        return true;
    }
    bool store32(uint32_t off, uint32_t word) {
        assert(locked && clean && isolated && off < sizeof wireRegs && !writes);
        if (off == 0x82618) { assert(!word); ++tlb; }
        if (off >= 0x80000) assert(off >= 0x82000 && off < 0x82800);
        wireRegs[off/4] = word;
        ++stores;
        return true;
    }
    bool load64(uint32_t, uint64_t &) { assert(false); return false; }
    bool store64(uint32_t, uint64_t) { assert(false); return false; }
    void wr(uint32_t off, uint32_t v) {
        assert(!locked && isolated && tlb == 1 && !probes && wireRegs[0x804/4] == 0x80000040);
        if (off == DCTL && (v & DCTL_RUN_STOP)) assert(changes == 1 && hs == 0x10100000);
        Board::wr(off, v);
        if (off == DCTL && !(v & DCTL_RUN_STOP)) reg(DSTS) = 0xd24a74;
        if (fault == 9 && off == DCTL && (v & DCTL_CSFTRST)) reg(GRXFIFOSIZ0) = 1;
        if (fault == 10 && off == GEVNTSIZ) reg(GEVNTADRHI) = 1;
        if (fault == 12 && off == GEVNTSIZ) vbus = Vbus::Absent;
    }
};
// The production early bus, including its independent MMIO write filter.
// Only the port registers, descriptor pages and kernel lock are simulated.
struct KernelModel {
    struct TestPort : WireBus {
        uint32_t ss = 0;
        explicit TestPort(unsigned i) : WireBus(i) {}
        bool dualPeripheralReady() { return ready; }
        Vbus physicalVbus() { return vbus; }
        bool readPhysical(uint64_t pa, uint32_t &v) {
            if (pa == gluePage+0x830) { v = ss; return true; }
            return WireBus::readPhysical(pa,v);
        }
        bool writeDualScratch(uint64_t pa, uint32_t v) {
            assert(!locked && changes < 4 && !reg(GEVNTCOUNT));
            assert(pa == gluePage + (changes & 1 ? 0x830 : 0x810));
            assert(reg(DSTS) & DSTS_DEVCTRLHLT);
            if (changes & 1) ss = v;
            else hs = v;
            ++changes;
            return fault != 31;
        }
        void wr(uint32_t off, uint32_t v) {
            assert(!locked && tlb == 1 && !probes && wireRegs[0x804/4] == 0x80000040);
            if (off == DCTL && (v & DCTL_RUN_STOP))
                assert(changes == 2 && hs == 0x10100000 && ss == 0x1000000);
            Board::wr(off,v);
            if (off == DCTL && !(v & DCTL_RUN_STOP)) reg(DSTS) = 0xd24a74;
        }
    } port;
    bool sealed = false;
    explicit KernelModel(unsigned scenario) : port(scenario) {}
    bool healthy() const { return port.owned; }
    bool claim(Window a) { return !sealed && port.claimPeripheral(a); }
    bool lock() { assert(!sealed); return port.lockStream(); }
    void unlock() { assert(!sealed); port.unlockStream(); }
    bool exclusive() { return port.locked && port.fault != 23; }
    bool coherent() { return port.fault != 24; }
    bool page(const void *p, Page &page) { return port.page(p,page); }
    uint64_t root() { return port.fault == 25 ? 0xb0004000 : 0xb0000000; }
    bool clean(void *p, unsigned n) { return port.cleanToPoC(p,n); }
    void dropMapping() { assert(!sealed && !port.locked); sealed = true; }
    void report(const Selection &, const Isolation &) {}
    bool readWord(unsigned off, uint32_t &v) { assert(!sealed); return port.load32(off,v); }
    bool writeWord(unsigned off, uint32_t v) { assert(!sealed); return port.store32(off,v); }
};
static void bootOwner() {
    using Bus = EarlyBus<KernelModel>;
    constexpr unsigned cases[] = {0, 3, 4, 5, 6, 7, 8, 16, 23, 24, 25, 31};
    for (unsigned i : cases) {
        KernelModel model(i);
        auto &port = model.port;
        Bus bus(model);
        Owner<Bus> o(bus);
        const bool ok = o.start(w,Startup::WireDual);
        bus.seal();
        assert(ok == !i && !port.locked && port.unlocks == port.locks);
        assert(!bus.lockStream() && !bus.store32(0,0) && !o.start(w,Startup::WireDual));
        assert(wireRegs[0x800/4] == 0x80000060 && wireRegs[0xc00/4] == 1);
        if (i) {
            assert(!port.starts);
            if (i == 31) assert(o.sessionRetained());
            else if (i == 25) assert(port.stores == 4 && !port.writes);
            else assert(!port.stores && !port.writes);
            continue;
        }
        assert(port.starts == 1 && port.changes == 2 && port.stores == 15);
        port.event(1 | DEVT_RESET << 8);
        port.event(1 | DEVT_CONNECT_DONE << 8);
        assert(o.poll());
        port.command(o, 0, 5, 1);
        port.command(o, 0, 9, 1);
        for (unsigned pass = 0; pass < 2; ++pass) {
            port.command(o,0x21,0x22,1);
            const auto id = o.pipe().acquire();
            uint8_t packet[] = {0x53,0x53,0x48,0,0xff,13,10}, rx[sizeof packet];
            assert(id && o.poll());
            port.done(4,packet,sizeof packet);
            assert(o.poll() && o.pipe().read(id,rx,sizeof rx) == sizeof rx && !memcmp(packet,rx,sizeof rx));
            assert(o.pipe().write(id,rx,sizeof rx) == sizeof rx && o.poll());
            port.done(5,packet,sizeof packet);
            assert(o.poll());
            port.command(o,0x21,0x22,0);
            assert(!o.pipe().live(id));
        }
        port.vbus = Vbus::Absent;
        assert(!o.poll() && o.phase() == Phase::Stopped && port.changes == 4);
        assert(port.stops == 1 && port.hs == 0x10000000 && !port.ss);
    }
}

static void wireOwner() {
    for (unsigned i = 0; i <= 17; ++i) {
        WireBus b(i);
        nx_usb::Owner<WireBus> o(b);
        const bool start = !i || (i >= 13 && i <= 15);
        const auto mode = i == 1 ? Startup::Inherited :
                          i == 17 ? Startup::WireInherited : Startup::WireHighSpeed;
        assert(o.start(w, mode) == start && b.starts == unsigned(start) && !b.probes);
        assert(!b.locked && b.unlocks == b.locks && !o.start(w, Startup::WireHighSpeed));
        assert(wireRegs[0x800/4] == 0x80000060 && wireRegs[0xc00/4] == 1);
        if (!start) {
            assert(!o.poll());
            if (i <= 8 || i >= 16) assert(!b.stores && !b.writes && !b.changes);
            else assert(b.stores == 15 && b.changes == unsigned(i == 11));
            if (i == 11) assert(o.sessionRetained() && !o.halt() && b.changes == 1);
            continue;
        }
        assert(b.changes == 1 && b.stores == 15 && wireRegs[0xc04/4] == 2);
        b.event(1 | DEVT_RESET << 8);
        b.event(1 | DEVT_CONNECT_DONE << 8);
        assert(o.poll());
        b.command(o, 0, 5, 1);
        b.command(o, 0, 9, 1);
        b.command(o, 0x21, 0x22, 1);
        const uint64_t id = o.pipe().acquire();
        assert(id && o.poll() && b.transfer[4]);
        uint8_t packet[] = {0, 0xff, 13, 10}, rx[sizeof packet];
        b.done(4, packet, sizeof packet);
        assert(o.poll() && o.pipe().read(id, rx, sizeof rx) == sizeof rx);
        assert(!memcmp(rx, packet, sizeof rx));
        assert(o.pipe().write(id, rx, sizeof rx) == sizeof rx && o.poll());
        b.done(5, packet, sizeof packet);
        assert(o.poll());
        if (i == 13) b.vbus = Vbus::Absent;
        if (i == 14) b.vbus = Vbus::Unknown;
        if (i == 15) b.isolated = false;
        const unsigned before = b.writes;
        if (!i) assert(o.halt());
        else assert(!o.poll());
        assert(!o.pipe().live(id) && !o.poll() && !o.halt() && b.starts == 1);
        if (i == 15) assert(before == b.writes && !b.stops && b.changes == 1);
        else if (i == 14) assert(o.sessionRetained() && b.changes == 1 && b.stops == 1);
        else assert(!o.sessionRetained() && b.changes == 2 && b.hs == 0x10000000);
    }
}

static void terminal() {
    for (unsigned scenario = 0; scenario < 12; ++scenario) {
        Board b{};
        Config c{};
        assert(build(b, w, {1, false}, c) == Status::Ok);
        Serial<Board> dev{};
        b.resetOk = scenario != 0;
        b.runOk = scenario != 1;
        b.changeRole = scenario == 2;
        if (scenario <= 2) {
            assert(!dev.start(b, w, c) && dev.phase() == Phase::Retained);
            assert(b.after == 1 && b.before == unsigned(scenario != 0) && !b.starts);
            if (scenario == 2) assert(!dev.halt());
            continue;
        }
        assert(dev.start(b, w, c) && b.starts == 1 && b.before == 1);
        b.event(1 | DEVT_RESET << 8);
        if (scenario == 10) b.reg(DSTS) = SPEED_SS;
        if (scenario == 11) b.reg(DSTS) = SPEED_LS;
        b.event(1 | DEVT_CONNECT_DONE << 8);
        if (scenario >= 10) {
            assert(!dev.poll() && dev.phase() == Phase::Retained && b.starts == 1);
            continue;
        }
        assert(dev.poll());
        b.command(dev, 0, 5, 1);
        unsigned writes = b.writes;
        if (scenario == 3) b.reg(GSTS) = GSTS_CURMOD_HOST;
        if (scenario == 4) b.eventRace = true;
        if (scenario == 5) b.now += 11000000; // no SET_CONFIGURATION, never reconnect
        if (scenario == 6) b.event(1 | DEVT_ERRATIC << 8);
        if (scenario == 7) b.event(1 | DEVT_OVERFLOW << 8);
        if (scenario == 8) b.reg(GEVNTCOUNT) = 3;
        if (scenario == 9) {
            b.command(dev, 0, 9, 1);
            b.command(dev, 0x21, 0x22, 1);
            auto id = dev.pipe().acquire();
            assert(dev.pipe().live(id));
            b.event(1 | DEVT_DISCONNECT << 8);
            b.event(1 | DEVT_RESET << 8); // trailing reset must be discarded
            writes = b.writes;
        }
        assert(!dev.poll() && dev.phase() == Phase::Retained);
        assert(b.starts == 1 && !b.stops && !dev.pipe().live(1));
        if (scenario == 3 || scenario == 4 || scenario == 5 || scenario == 8)
            assert(writes == b.writes);
        if (scenario == 9) assert(b.writes == writes + 1); // event ack only
        writes = b.writes;
        assert(!dev.poll() && !dev.start(b, w, c) && b.writes == writes);
        if (scenario == 3) assert(!dev.halt() && writes == b.writes);
        else assert(dev.halt() && b.stops == 1);
    }
}

static void exercise() {
    Board b{};
    Config c{};
    assert(build(b, w, {1, false}, c) == Status::Ok);
    Serial<Board> blocked{};
    b.busy = true;
    assert(!blocked.start(b, w, c) && !b.locked && !b.writes);
    b.busy = false;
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
    Board fail{};
    fail.badConfig = true;
    Serial<Board> wrongSpeed{};
    assert(!wrongSpeed.start(fail, w, c) && !fail.locked && !fail.starts && !fail.before);
    assert(wrongSpeed.halt());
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
    terminal();
    owner();
    wireOwner();
    bootOwner();
#endif
}
