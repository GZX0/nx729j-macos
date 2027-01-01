// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J XNU adapter for the single-port ACM owner. The Bus authorizes
// each call under its serialized lease and pins role, clocks and PHY.
// No remapping or release after a successful prepare until reboot.
#pragma once
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <kern/clock.h>
#include "NxUsbObserver.h"
#include "NxUsbSense.h"
#include "NxUsbDualSession.h"

namespace nx_usb {
class Port final {
    struct Mapping {
        IOMemoryMap *map;
        volatile uint32_t *words;
    };
    // Map only the GCC pages containing the checked clocks and resets.
    // PMIC arbiter channel windows at 0xc500000 are never mapped.
    enum { Usb, Phy, Reset, Ref, Dwc, Glue, Arb, Config, Obs, Count };
    static constexpr uint64_t base[Count] = {
        0x138000, 0x150000, 0x110000, 0x1fd4000, dwcPage, gluePage,
        0xc400000, 0xc42c000, 0xc440000
    };
    Mapping windows[Count]{};
    SenseChannels channels{};
    bool attempted = false, ready = false, network = false;
    unsigned dualStep = 0;
    uint32_t computerMisc = 0;
    Vbus previous = Vbus::Unknown;
    uint32_t pending = 0, par1 = 0, par0 = 0;

    bool map(unsigned i) {
        const IOOptionBits mode = kIOMapAnywhere | kIOMapInhibitCache |
            ((i == Dwc || i == Glue || i == Obs) ? 0u : unsigned(kIOMapReadOnly));
        const unsigned bytes = i == Obs ? 0x8000 : 0x4000;
        IODeviceMemory *memory = IODeviceMemory::withRange(base[i], bytes);
        if (!memory) return false;
        auto &w = windows[i];
        w.map = memory->map(mode);
        memory->release();
        if (!w.map || w.map->getLength() < bytes) return false;
        const uintptr_t va = w.map->getVirtualAddress();
        if (!va || (va & 3)) return false;
        w.words = reinterpret_cast<volatile uint32_t *>(va);
        return true;
    }
    bool failed() { ready = false; return false; }
    uint32_t load(unsigned index, unsigned offset) const {
        return windows[index].words[offset / 4];
    }
    void store(unsigned index, unsigned offset, uint32_t v) {
        windows[index].words[offset / 4] = v;
        barrier();
    }
    bool clockWord(uint64_t pa, uint32_t &word) const {
        unsigned i;
        switch (pa) {
        case 0x139000: case 0x139008: case 0x139018: case 0x139088: case 0x13908c:
        case 0x139028: case 0x139024: case 0x139060: case 0x139064: case 0x139068:
        case 0x13906c: i = Usb; break;
        case 0x150000: case 0x150008: case 0x15001c: i = Phy; break;
        case 0x112000: i = Reset; break;
        case 0x1fd5108: case 0x1fd5118: i = Ref; break;
        default: return false;
        }
        word = load(i, unsigned(pa - base[i]));
        return word != UINT32_MAX;
    }
    bool clocks() const {
        auto read = [&](uint64_t pa, uint32_t &v) { return clockWord(pa, v); };
        Report r{};
        return !detail::clocks(read, r);
    }
    bool device() const {
        return (load(Dwc, 0x110) & 0x3800u) == 0x2000u && !(load(Dwc, 0x118) & 3u);
    }
    bool identity() const {
        return load(Dwc, 0x120) == 0x33313130 && load(Dwc, 0x140) == 0x4020400a &&
               load(Dwc, 0x14c) == 0x10420086 && device();
    }
    // Gate the exact offsets used by the pinned Dwc3Gadget.h. No host,
    // OTG, FIFO resize, global reset or endpoint above physical 5.
    static bool readable(uint32_t off) {
        switch (off) {
        case 0xc110: case 0xc118: case 0xc120: case 0xc200: case 0xc2c0:
        case 0xc400: case 0xc404: case 0xc408: case 0xc40c:
        case 0xc700: case 0xc704: case 0xc70c: case 0xc720: return true;
        default: return off >= 0xc80c && off <= 0xc85c && (off & 15u) == 12;
        }
    }
    bool stopped() const {
        const auto d = load(Dwc, 0x704), s = load(Dwc, 0x70c);
        return !(d >> 30) && s != UINT32_MAX && (s & (1u << 22));
    }
    bool sessionValid() const {
        const auto hs = load(Glue, 0x810), ss = load(Glue, 0x830);
        if (dualStep) return dualStep == 2 && hs == 0x10100000 && ss == 0x1000000;
        return hs != UINT32_MAX && ss != UINT32_MAX &&
               (hs & 0x10100000u) == 0x10100000u && (ss & 0x01000000u);
    }
    // Dwc3Gadget::cmd writes PAR2, PAR1, PAR0 and CMDACT in order.
    // Only STARTTRANSFER consumes a DMA pointer. Permit the fixed TRB
    // for this physical endpoint in the port's own IOVA window.
    bool endpoint(uint32_t off, uint32_t v) {
        const unsigned ep = (off - 0xc800) / 16;
        switch (off & 15) {
        case 0: pending = off + 4; return !v;
        case 4: par1 = v; pending = off + 4; return true;
        case 8: par0 = v; pending = off + 4; return true;
        default: pending = 0; break;
        }
        if (v == 0x401) return (par1 >> 25) == ep;
        if (v == 0x402) return !par1 && par0 == 1;
        if (v == 0x406) return !par0 && par1 == dma::kIova + 0x1000 + 32 * ep;
        return !par1 && !par0 && (v == 0x404 || v == 0x405 || (v & ~0x7f0000u) == 0xc08 ||
                                 (v == 0x409 && !ep));
    }
    bool canWrite(uint32_t off, uint32_t v) {
        if ((off & 3u) || v == UINT32_MAX) return false;
        if (pending ? off != pending : (off >= 0xc800 && (off & 15))) return false;
        switch (off) {
        case 0xc110: return stopped() && v == (load(Dwc, 0x110) | 1u);
        case 0xc200: return stopped() && v == (load(Dwc, 0x200) & ~0x140u);
        case 0xc2c0: return stopped() && v == (load(Dwc, 0x2c0) & ~(1u << 17));
        case 0xc400: return v == dma::kIova && stopped();
        case 0xc404: return !v && stopped();
        case 0xc408: return v == 0x80001000u && stopped();
        case 0xc40c: return v && !(v & 3) && v <= 4096;
        case 0xc700: {
            const auto cfg = load(Dwc, 0x700);
            if (cfg == UINT32_MAX || !acmDeviceConfig(v)) return false;
            if (!((cfg ^ v) & ~(0x7fu << 3))) return true;
            return stopped() && v == ((cfg & ~(0x3ffu | (31u << 17) | (1u << 22))) | (16u << 17));
        }
        case 0xc704: {
            const auto ctl = load(Dwc, 0x704);
            if (ctl & (1u << 30)) return false;
            if (v == (ctl & ~(1u << 31))) return true; // halt, including detach
            if (!stopped()) return false;
            if (v & (1u << 30)) return v == ((ctl & ~0x1e0u) | (1u << 30));
            if (v != ((ctl & ~0x1ffeu) | (1u << 31))) return false;
            // Recheck the effective pair and the real sink just before RUN_STOP.
            return physicalVbus() == Vbus::Present && clocks() && identity() && stopped() &&
                   sessionValid() && !(load(Dwc, 0x700) & 0x3ffu) &&
                   load(Dwc, 0x400) == dma::kIova && !load(Dwc, 0x404) &&
                   load(Dwc, 0x408) == 0x80001000u && load(Dwc, 0x720) == 3;
        }
        case 0xc708: return v == 0x20f;
        case 0xc720: return v == 3 || v == 0x3b || (network && v==0x0b);
        default:
            return off >= 0xc800 && off < 0xc860 && endpoint(off, v);
        }
    }
public:
    Port() = default;
    Port(const Port &) = delete;
    Port &operator=(const Port &) = delete;
    bool healthy() const { return ready; }
    // Optional, one-time binding for the later USB-A route. Apply it
    // within the existing checks immediately before RUN and each write
    // to the paired session. A detached safe-zero observation remains
    // usable only for the orderly, stopped-controller restore.
    bool bindComputer(uint32_t misc) {
        if (!ready || dualStep || computerMisc || (misc!=0xa9 && misc!=0xab)) return false;
        computerMisc=misc;
        return true;
    }
    // NCM alternate 0 has only EP0 and the notification endpoint.
    // No FIFO resizing or expansion of the endpoint register aperture.
    bool networkOnly() {
        if (!computerMisc || network || dualStep || !dualPeripheralReady() || !stopped()) return false;
        network=true;
        return true;
    }
    bool prepare() {
        if (attempted) return false;
        attempted = true;
        unsigned i = 0;
        while (i < Count && map(i)) ++i;
        if (i == Count && clocks() && clocks() && identity()) {
            ready = true;
            return true;
        }
        for (auto &w : windows) {
            if (w.map) w.map->release();
            w = {};
        }
        return false;
    }
    bool readPhysical(uint64_t pa, uint32_t &word) {
        word = UINT32_MAX;
        if (!ready || (pa & 3u)) return false;
        if (pa < dwcPage) return clockWord(pa, word);
        if (allowed(pa, gluePage, glueRegs)) {
            if (!clocks() || !device()) return failed();
            word = load(Glue, unsigned(pa - gluePage));
        } else if (pa == dwcPage + 0x120 || pa == dwcPage + 0x110 ||
                   pa == dwcPage + 0x140 || pa == dwcPage + 0x14c ||
                   pa == dwcPage + 0x700 || pa == dwcPage + 0x704 ||
                   pa == dwcPage + 0x70c || allowed(pa, dwcPage, fifoRegs)) {
            if (!clocks() || (pa >= dwcPage + 0x700 && !device())) return failed();
            word = load(Dwc, unsigned(pa - dwcPage));
        } else return false;
        return word != UINT32_MAX || failed();
    }
    Vbus physicalVbus(Sense *initial = nullptr) {
        if (initial) *initial = {};
        if (!ready) return Vbus::Unknown;
        ObserverGuard guard;
        if (!guard.ready()) return Vbus::Unknown;
        const br_arbiter arb{windows[Arb].words, windows[Config].words + 0x1000 / 4, 0};
        const auto sample = sensePort(arb, [&](int apid, uint8_t reg, uint8_t *byte) {
            return br_read8(windows[Obs].words, &arb, apid, reg, byte);
        }, &channels);
        if (initial) *initial = sample;
        if (sample.state == -3) guard.poison();
        switch (portSignal(sample)) {
        case PortSignal::Sink5V:
            if (computerMisc && (sample.misc!=computerMisc || sample.sm!=0x19 || sample.sink!=8))
                return Vbus::Unknown;
            return Vbus::Present;
        case PortSignal::Safe0V: return Vbus::Absent;
        default: return Vbus::Unknown;
        }
    }
    // A17 maximum-speed is super-speed-plus. No verified HS-only path.
    bool hsPeripheralReady() const { return false; }
    bool writeScratch(uint64_t, uint32_t) const { return false; }
    bool dualPeripheralReady() const {
        return ready && clocks() && identity() && load(Glue, 0x808) == 4 &&
               dual_detail::Pair{load(Glue, 0x810), load(Glue, 0x830)}.matches(dualStep);
    }
    bool writeDualScratch(uint64_t pa, uint32_t word) {
        using namespace dual_detail;
        if (dualStep >= 4 || pa != (dualStep & 1 ? ss : hs) || !dualPeripheralReady()) return false;
        const auto v = physicalVbus();
        if ((v != Vbus::Present && !(dualStep >= 2 && v == Vbus::Absent)) ||
            ((dualStep & 1) && previous != v)) return false;
        Sample current{};
        auto get = [&](uint64_t a, uint32_t &w) { return readPhysical(a, w); };
        if (!current.take(get, dualStep, false, dualStep < 2) ||
            word != current.pair.next(dualStep)) return false;
        store(Glue, unsigned(pa - gluePage), word);
        ++dualStep;
        previous = v;
        uint32_t echo;
        return (readPhysical(pa, echo) && echo == word) || failed();
    }
    uint32_t rd(uint32_t off) {
        if (ready && readable(off) && device()) {
            const uint32_t v = load(Dwc, off - 0xc000);
            if (v != UINT32_MAX) return v;
        }
        failed();
        return UINT32_MAX;
    }
    void wr(uint32_t off, uint32_t word) {
        if (!ready || !device() || !canWrite(off, word)) { failed(); return; }
        store(Dwc, off - 0xc000, word);
    }
    void barrier() {
#if defined(__aarch64__)
        __asm__ volatile("dsb sy" ::: "memory");
#else
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
    }
    void udelay(unsigned us) { IODelay(us); }
    uint64_t nowUs() {
        uint64_t ns = 0;
        absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
        return ns / 1000;
    }
};
} // namespace nx_usb
