// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "NxUsbHandoff.h"
#include <assert.h>

using namespace nx_usb;

struct Word { uint64_t pa; uint32_t value; };
constexpr Word clocks[] = {
    {0x139008, 0x10000}, {0x15001c, 0x10000},
    {0x139000, 0}, {0x112000, 0}, {0x150000, 0}, {0x150008, 0},
    {0x139018, 1}, {0x139088, 1}, {0x13908c, 1}, {0x139028, 1}, {0x139024, 1},
    {0x139060, 1}, {0x139064, 1}, {0x139068, 1}, {0x13906c, 0},
    {0x1fd5108, 1}, {0x1fd5118, 1}
};
constexpr Word controller[] = {
    {0xa60c120, 0x33310000}, {0xa60c110, 2u << 12}, {0xa60c140, 0x408002},
    {0xa60c14c, 0x210005}, {0xa60c704, 0}, {0xa60c70c, 1u << 22}
};
constexpr unsigned n = sizeof clocks / sizeof *clocks;

struct Trace {
    unsigned calls = 0, regs = 0, fail = 0;
    uint64_t changed = 0;
    uint32_t value = 0;
    unsigned after = 0;
    Report run() {
        return sample([&](uint64_t pa, uint32_t &out) {
            assert(!fail || calls < fail);
            ++calls;
            if (calls == fail) return false;
            auto emit = [&](const Word &item) {
                out = pa == changed && calls > after ? value : item.value;
                return true;
            };
            for (const auto &item : clocks) if (pa == item.pa) return emit(item);
            assert(calls > 2 * n);
            for (const auto &item : controller) if (pa == item.pa) {
                ++regs;
                return emit(item);
            }
            assert(false); // no other MMIO, including event buffers or endpoints
            return false;
        });
    }
};

static Report changed(uint64_t pa, uint32_t value, unsigned after = 0) {
    Trace t{};
    t.changed = pa;
    t.value = value;
    t.after = after;
    auto r = t.run();
    if (r.state == ClocksUnavailable && after <= n) assert(t.regs == 0);
    return r;
}

// Exercise the actual XNU mapping and publication wrapper on synthetic MMIO.
#include "NxWcnSnapshot.h"
constexpr uint64_t kGcc = 0x100000;
using IOOptionBits = unsigned;
constexpr IOOptionBits kIOMapReadOnly = 4, kIOMapInhibitCache = 8;
struct Window { volatile uint32_t *va; };
static uint32_t gcc[nx_wcn::gccBytes / 4], refs[0x4000 / 4], dwc[0x4000 / 4];
static unsigned scenario, maps, releases;
static bool mapWindow(Window &w, uint64_t base, uint64_t size, IOOptionBits flags) {
    assert(!w.va && flags == (kIOMapInhibitCache | kIOMapReadOnly));
    assert(!releases && maps < 3);
    const uint64_t bases[] = {kGcc, 0x1fd4000, 0xa60c000};
    uint32_t *const buffers[] = {gcc, refs, dwc};
    assert(base == bases[maps] && size == (maps ? sizeof refs : sizeof gcc));
    if (++maps == scenario) return false;
    w.va = buffers[maps - 1];
    return true;
}
static void release(Window &w) {
    if (w.va) ++releases;
    w = {};
}
#include "UsbWorker.inc"

static void worker() {
    for (const auto &x : clocks) {
        if (x.pa < kGcc + sizeof gcc) gcc[(x.pa - kGcc) / 4] = x.value;
        else refs[(x.pa - 0x1fd4000) / 4] = x.value;
    }
    for (const auto &x : controller) dwc[(x.pa - 0xa60c000) / 4] = x.value;
    if (scenario == 4) gcc[0x39068 / 4] = 0;
    if (scenario == 5) refs[0x1118 / 4] = 0;
    if (scenario == 6) dwc[0x704 / 4] = 0x80000000;
    nxObserveUsb();
    nxObserveUsb(); // latched once, including failures
    if (scenario >= 1 && scenario <= 3) {
        assert(nx_usb_handoff[0] == ReadFailed && maps == scenario && releases == maps - 1);
    } else if (scenario == 4 || scenario == 5) {
        assert(nx_usb_handoff[0] == ClocksUnavailable && maps == scenario - 3 && releases == maps);
        assert(!nx_usb_handoff[5]); // no access to GSNPSID
    } else {
        assert(maps == 3 && releases == 3);
        assert(nx_usb_handoff[0] == (scenario == 6 ? Active : Halted));
        const uint32_t expected[] = {0xa00, 0, 7, 3, 0x33310000, 0x2000, 0x408002,
                                     scenario == 6 ? 0x80000000u : 0u, 0x400000, 0x210005};
        for (unsigned i = 0; i < 10; ++i) assert(uint32_t(nx_usb_handoff[i + 1]) == expected[i]);
    }
}

int main(int argc, char **argv) {
    assert(argc == 2);
    scenario = argv[1][0] - '0';
    worker();
    Trace good{};
    auto r = good.run();
    assert(r.state == Halted && good.regs == 12 && r.cap == 0x210005);
    assert(r.off == 0xa00 && !r.reset && r.pipe == 7 && r.ref == 3);
    assert(r.id == 0x33310000 && r.ctl == 0x2000 && r.hw == 0x408002);
    assert(r.dev == 0 && r.status == 0x400000);
    for (unsigned i = 1; i <= good.calls; ++i) {
        Trace broken{};
        broken.fail = i;
        assert(broken.run().state == ReadFailed && broken.calls == i);
    }
    for (unsigned i = 0; i < n; ++i) {
        const uint64_t addr = clocks[i].pa;
        if (i < 2) {
            for (uint32_t completion = 0; completion <= 3; ++completion)
                if (completion != 2) assert(changed(addr, completion << 15).state == ClocksUnavailable);
        } else if (i < 6) {
            r = changed(addr, 1);
            assert(r.state == ClocksUnavailable && r.reset == (1u << (i - 2)));
        } else if (i < 14) {
            r = changed(addr, 0x80000001);
            assert(r.state == ClocksUnavailable && r.off == (0xa00u | (1u << (i - 6))));
            if (i >= 11) assert(changed(addr, 0).state == ClocksUnavailable);
        } else if (i == 14) {
            assert(changed(addr, 1).state == ClocksUnavailable);
        } else {
            assert(changed(addr, 0).state == ClocksUnavailable);
        }
        assert(changed(addr, UINT32_MAX, n).state == ClocksUnavailable);
    }
    assert(changed(0x139068, 0, 2*n + 6).state == ClocksUnavailable);
    assert(changed(0x139068, 0, 3*n + 12).state == ClocksUnavailable);
    assert(changed(0xa60c120, 0x55330001).state == Halted);
    assert(changed(0xa60c120, 0x33320000).state == Halted);
    assert(changed(0xa60c120, 0).state == UnknownCore);
    assert(changed(0xa60c110, 1u << 12).state == WrongMode); // host
    assert(changed(0xa60c110, 0x2800).state == WrongMode); // global soft reset
    assert(changed(0xa60c140, 0x408001).state == WrongMode);
    assert(changed(0xa60c140, 0x408000).state == Halted); // gadget-only
    assert(changed(0xa60c140, 0x408003).state == WrongMode);
    assert(changed(0xa60c14c, 0).state == UnknownCore);
    assert(changed(0xa60c14c, UINT32_MAX).state == UnknownCore);
    assert(changed(0xa60c704, 1u << 30).state == WrongMode);
    assert(changed(0xa60c704, 1u << 31).state == Active);
    assert(changed(0xa60c70c, 0).state == Active);
    assert(changed(0xa60c70c, UINT32_MAX).state == UnknownCore);
    assert(changed(0xa60c70c, 0x400008, 2*n + 6).state == Halted); // SOF
    for (const auto &item : controller) {
        const uint32_t delta = item.pa == 0xa60c70c ? 1u << 22 : 1u << 4;
        assert(changed(item.pa, item.value ^ delta, 2*n + 6).state == Unstable);
    }
}
