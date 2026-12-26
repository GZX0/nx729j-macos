// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <string.h>
#include "BootResetCore.h"
static int observed(volatile uint32_t *, const br_arbiter *, int, uint8_t, uint8_t *);
#define br_read8 observed
#include "NxUsbPort.h"
#undef br_read8
#if WITH_GADGET
#include "NxUsbAcm.h"
#include "Dwc3Gadget.h"
#endif
using namespace nx_usb;
bool otherObserver();

// IOKit facade. Only the nine known (16 KiB aligned) ranges can map.
static constexpr uint64_t addr[] = {0x138000, 0x150000, 0x110000, 0x1fd4000, 0xa60c000,
                                    0xa6f8000, 0xc400000, 0xc42c000, 0xc440000};
static uint32_t memory[9][0x8000 / 4];
static unsigned allocated, mapped, dropped, released, fault, failAt;
static IODeviceMemory objects[9];
static IOMemoryMap maps[9];
static uint64_t ns;
static unsigned samples, error;
static uint8_t sink, sm, misc;
static uint32_t &core(unsigned off) {
    assert(off >= 0xc000 && off < 0xd000 && !(off & 3));
    return memory[4][(off - 0xc000) / 4];
}
static uint32_t &glue(unsigned off) { return memory[5][off / 4]; }
static unsigned size(unsigned i) { return i == 8 ? 0x8000 : 0x4000; }
IODeviceMemory *IODeviceMemory::withRange(uint64_t pa, unsigned length) {
    unsigned i = allocated++;
    assert(i < 9 && addr[i] == pa && length == size(i) && !(pa & 0x3fff));
    objects[i].i = i;
    return fault == 1 && failAt == i ? nullptr : &objects[i];
}
IOMemoryMap *IODeviceMemory::map(IOOptionBits mode) {
    assert(mode == ((i == 4 || i == 5 || i == 8) ? 3u : 7u));
    ++mapped;
    maps[i].i = i;
    return fault == 2 && failAt == i ? nullptr : &maps[i];
}
void IODeviceMemory::release() { ++dropped; }
uint64_t IOMemoryMap::getLength() { return size(i) - (fault == 3 && failAt == i); }
uintptr_t IOMemoryMap::getVirtualAddress() {
    return fault == 4 && failAt == i ? 0 : uintptr_t(memory[i]);
}
void IOMemoryMap::release() { ++released; }
void IODelay(unsigned us) { ns += uint64_t(us) * 1000; }
uint64_t mach_absolute_time() { return ns; }
void absolutetime_to_nanoseconds(uint64_t t, uint64_t *out) { *out = t; }
static int observed(volatile uint32_t *obs, const br_arbiter *arb, int id, uint8_t off, uint8_t *byte) {
    assert(!otherObserver() && obs == memory[8] && !arb->ee);
    assert(arb->core == memory[6] && arb->cnfg == memory[7] + 0x1000 / 4);
    ++samples;
    if (error) return int(error);
    if (!id && off == 4) *byte = 0x51;
    else if (!id && off == 5) *byte = 0x47;
    else if (id == 767 && off == 4) *byte = 2;
    else if (id == 767 && off == 5) *byte = 0xae;
    else if (id == 767 && off == 6) *byte = sink;
    else if (id == 767 && off == 0x0a) *byte = sm;
    else if (id == 767 && off == 0x0b) *byte = misc;
    else assert(false);
    return 0;
}
static void reset() {
    memset(memory, 0, sizeof memory);
    allocated = mapped = dropped = released = fault = failAt = samples = error = 0;
    memory[0][0x1008 / 4] = memory[1][0x1c / 4] = 0x10000;
    memory[0][0x1060 / 4] = memory[0][0x1064 / 4] = memory[0][0x1068 / 4] = 1;
    memory[3][0x1108 / 4] = memory[3][0x1118 / 4] = 1;
    memory[6][0] = 0x70000001;
    memory[6][1] = 768;
    memory[6][0x2000 / 4] = 0x70100;
    memory[6][0x2000 / 4 + 767] = 0x72b00;
    core(0xc110) = 0x102001;
    core(0xc118) = 0x7e800000;
    core(0xc120) = 0x33313130;
    core(0xc140) = 0x4020400a;
    core(0xc144) = 0x1092486;
    core(0xc14c) = 0x10420086;
    core(0xc158) = 0x1834003f;
    core(0xc15c) = 0x8a00d86;
    core(0xc300) = 0x43;
    core(0xc304) = 0x43030d;
    core(0xc308) = 0x3500083;
    core(0xc380) = 0x313;
    core(0xc700) = 4;
    core(0xc704) = 0xf00000;
    core(0xc70c) = 0xd24a74;
    glue(0x808) = 4;
    glue(0x810) = 0x10000000;
    sink = 4; sm = 0x20; misc = 0x2b;
}
static void mapping() {
    for (unsigned i = 1; i <= 4; ++i) {
        for (unsigned j = 0; j < 9; ++j) {
            Port p;
            reset(); fault = i; failAt = j;
            assert(!p.prepare() && !p.healthy() && !p.prepare());
            assert(allocated == j + 1 && dropped == mapped && released == mapped - (i == 2));
        }
    }
    for (int i = 0; i < 7; ++i) {
        Port p;
        reset();
        switch (i) {
        case 0: memory[0][0x1008 / 4] = 0; break;
        case 1: memory[2][0x2000 / 4] = 1; break;
        case 2: memory[3][0x1108 / 4] = UINT32_MAX; break;
        case 3: core(0xc110) = 0x1000; break;
        case 4: core(0xc118) |= 1; break;
        case 5: core(0xc120) ^= 1; break;
        case 6: core(0xc14c) ^= 1; break;
        }
        assert(!p.prepare() && mapped == 9 && released == 9);
    }
}
static void protection() {
    reset();
    Port p;
    assert(p.physicalVbus() == Vbus::Unknown && !p.healthy());
    assert(p.prepare() && !p.prepare() && p.healthy() && !released && dropped == 9);
    const auto read = [&](uint64_t addr, uint32_t &v) { return p.readPhysical(addr, v); };
    const Report r = sample(read);
    const Wire w = inspect(r, read);
    assert(auditFifos(r, w) == FifoStatus::Ok && w.general == 4 && w.hs == 0x10000000 && !w.ss);
    constexpr uint64_t bad[] = {0, 0x139001, 0x150004, 0x1fd5114, 0xa600000, 0xa60c800,
                                 0xc440000, 0xc500000, 0xa6f880c, UINT64_MAX};
    uint32_t v;
    for (auto a : bad) assert(!p.readPhysical(a, v) && !p.writeDualScratch(a, 0));
    assert(p.dualPeripheralReady() && !p.hsPeripheralReady() && !p.writeScratch(0xa6f8810, 0x10100000));
    assert(!p.writeDualScratch(0xa6f8830, 0x1000000) && !p.writeDualScratch(0xa6f8810, 0x10100000));
    core(0xc700) = 0;
    assert(!p.writeDualScratch(0xa6f8810, 0x10100001));
    misc = 0;
    assert(!p.writeDualScratch(0xa6f8810, 0x10100000));
    assert(glue(0x810) == 0x10000000 && !glue(0x830));
    constexpr uint32_t badWrites[][2] = {{0,0}, {0xc110,0x1000}, {0xc200,0x140}, {0xc2c0,0x20000},
        {0xc300,1}, {0xc400,0x80000000}, {0xc404,1}, {0xc408,0x1000}, {0xc40c,5}, {0xc700,4},
        {0xc704,0x80f00000}, {0xc704,0xc0f00000}, {0xc708,0xffff}, {0xc720,0x3f},
        {0xc80c,0x407}, {0xc81c,0x409}, {0xc85d,0}, {0xc860,0}, {0xf8810,0x10100000}};
    for (const auto &item : badWrites) {
        reset();
        Port q;
        assert(q.prepare());
        uint32_t before[0x4000 / 4];
        memcpy(before, memory[4], sizeof before);
        q.wr(item[0], item[1]);
        assert(!q.healthy() && !memcmp(before, memory[4], sizeof before));
        assert(q.rd(0xc704) == UINT32_MAX);
    }
    for (unsigned i = 0; i < 6; ++i) {
        reset();
        Port q;
        assert(q.prepare());
        const unsigned ep = 0xc800 + i * 16;
        q.wr(ep, 0);
        q.wr(ep + 4, dma::kIova + 0x1000 + 32 * ((i + 1) % 6));
        q.wr(ep + 8, 0);
        assert(q.healthy());
        q.wr(ep + 12, 0x406);
        assert(!q.healthy() && !core(ep + 12));
    }
}
static void observer() {
    reset();
    Port p;
    assert(p.prepare());
    {
        ObserverGuard busy;
        assert(busy.ready() && p.physicalVbus() == Vbus::Unknown && !samples);
    }
    Sense initial{};
    assert(otherObserver() && p.physicalVbus(&initial) == Vbus::Present && samples == 16);
    assert(initial.state == 2 && initial.kind == 0x2ae && initial.misc == misc);
    sink = 0; sm = 0xc0; misc = 0;
    assert(p.physicalVbus() == Vbus::Absent && samples == 32);
    misc = 0x2b;
    assert(p.physicalVbus() == Vbus::Unknown && samples == 48);
    memory[7][0x1000 / 4 + 767] ^= 1;
    assert(p.physicalVbus() == Vbus::Unknown && samples == 48);
    memory[7][0x1000 / 4 + 767] ^= 1;
    memory[6][0x2000 / 4] ^= 1u << 24;
    assert(p.physicalVbus() == Vbus::Unknown && samples == 48);
    memory[6][0x2000 / 4] ^= 1u << 24;
    error = 1;
    assert(p.physicalVbus(&initial) == Vbus::Unknown && samples == 49 && !otherObserver());
    assert(initial.state == -3 && !initial.misc);
    assert(p.physicalVbus() == Vbus::Unknown && samples == 49);
}
struct Lease {
    Port port;
    bool peripheralHeld(uint64_t id) { return id == 1 && port.healthy(); }
    bool dualPeripheralReady(uint64_t) { return port.dualPeripheralReady(); }
    Vbus physicalVbus(uint64_t) { return port.physicalVbus(); }
    bool readPhysical(uint64_t pa, uint32_t &v) { return port.readPhysical(pa, v); }
    bool writeDualScratch(uint64_t pa, uint32_t v) { return port.writeDualScratch(pa, v); }
};
static void lifecycle() {
    Lease b;
    reset();
    DualSession<Lease> s(b);
    assert(b.port.prepare() && s.eligible(1));
    core(0xc700) = 0x200000;
    assert(s.begin(1) && glue(0x810) == 0x10100000 && glue(0x830) == 0x1000000);
    sink = 0; sm = 0xc0; misc = 0;
    assert(s.restore(1) && glue(0x810) == 0x10000000 && !glue(0x830));
    assert(!b.port.writeDualScratch(0xa6f8810, 0x10100000));
}
#if WITH_GADGET
struct Hal : Lease, Acm {
    alignas(64) uint8_t bytes[0x20000]{};
    uint8_t *dma() { return bytes; }
    uint64_t dmaPhys() { return nx_usb::dma::kIova; }
    void note(const char *, ...) {}
    void barrier() { port.barrier(); }
    uint64_t nowUs() { return port.nowUs(); }
    void udelay(unsigned us) { port.udelay(us); }
    uint32_t rd(uint32_t off) { return port.rd(off); }
    void wr(uint32_t off, uint32_t v) {
        port.wr(off, v);
        assert(port.healthy() && core(off) == v);
        // Simulate the hardware completing commands after the real store.
        if (off == 0xc704) {
            core(off) &= ~(1u << 30);
            core(0xc70c) = (v >> 31) ? 0 : 0xd24a74;
        }
        if (off == 0xc40c) core(off) = 0;
        if (off >= 0xc800 && (off & 15) == 12) core(off) &= ~0x400u;
    }
};
static void gadget() {
    reset();
    static Hal h{};
    DualSession<Hal> s(h);
    assert(h.port.prepare() && s.eligible(1));
    sm8750usb::Gadget<Hal> g{};
    g.bind(&h, 1, sm8750usb::kProduct, 0, false);
    uint32_t waited = 0;
    assert(g.softReset(true, &waited) && s.eligible(1) && g.init() && s.begin(1));
    assert(g.run(10) && h.port.healthy() && h.nowUs() >= 51000);
    using namespace sm8750usb::dwc3;
    unsigned pos = 0;
    auto event = [&](uint32_t e) {
        memcpy(h.bytes + pos, &e, sizeof e);
        pos += 4;
        core(GEVNTCOUNT) = 4;
        assert(g.poll() == 1 && !g.wedged() && h.port.healthy());
    };
    auto done = [&](unsigned ep) {
        auto *trb = reinterpret_cast<uint32_t *>(h.bytes + sm8750usb::Layout::kTrbs + 32 * ep);
        assert(trb[3] & TRB_HWO);
        trb[3] &= ~TRB_HWO;
        trb[2] = 0;
        event((ep << 1) | (EPT_XFER_COMPLETE << 6));
    };
    auto setup = [&](uint8_t type, uint8_t op, uint8_t value) {
        const uint8_t data[] = {type, op, value, 0, 0, 0, 0, 0};
        memcpy(h.bytes + sm8750usb::Layout::kSetup, data, 8);
        done(0);
        event(2 | EPT_XFER_NOT_READY << 6 | EP0_NOTREADY_STATUS << 12);
        done(1);
    };
    event(1 | DEVT_RESET << 8);
    event(1 | DEVT_CONNECT_DONE << 8);
    setup(0, 5, 42);
    setup(0, 9, 1);
    setup(0x21, 0x22, 1);
    assert(h.acquire() && core(DALEPENA) == 0x3b && ((core(DCFG) >> 3) & 127) == 42);
    g.pump();
    setup(0x21, 0x22, 0);
    assert(g.halt(10) && s.restore(1) && !glue(0x830) && glue(0x810) == 0x10000000);
}
#endif
int main() {
    mapping();
    protection();
    lifecycle();
#if WITH_GADGET
    gadget();
#endif
    observer(); // leaves channels permanently retired after timeout
    return 0;
}
