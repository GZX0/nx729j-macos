// SPDX-License-Identifier: BSD-2-Clause-Patent
// Single-use NX729J owner. All MMIO remains in the bus adapter. Never
// infer a live grant from a diagnostic report recorded earlier in boot.
#pragma once
#include "NxUsbSerial.h"
#include "NxUsbSelect.h"
#include "NxUsbStream.h"

namespace nx_usb {
// Bus supplies pinned memory, an exclusive peripheral lease, the shared
// Apps SMMU lock and MMIO at the A17 offsets. The lease pins VBUS,
// power, clocks, coherent mappings, role and PHY independently of the
// QSCRATCH bits. It excludes other drivers and sleep for its lifetime.
// Failed or stopped instances retain any published resources until reboot.
// Callers must serialize the worker and Acm, and keep both off the stack.
template<class Bus>
class Owner final {
    Bus &bus;
    uint64_t lease = 0;
    bool attempted = false, locked_ = false;
    dma::Selection selected{};
    dma::Config plan{};
    dma::Stream<Owner> stream;
    Serial<Owner> serial{};
    friend class Serial<Owner>;
    friend class dma::Stream<Owner>;

    bool live() const { return lease && bus.peripheralHeld(lease); }
    bool lockStream() {
        if (locked_ || !live() || !bus.lockStream()) return false;
        locked_ = true;
        if (live()) return true;
        unlockStream();
        return false;
    }
    void unlockStream() { locked_ = false; bus.unlockStream(); }
    bool locked(uint64_t generation, dma::Reservation r) const {
        return locked_ && lease == generation && selected.state == 2 &&
               r.slot == selected.slot && r.bank == selected.bank && live();
    }
    bool load32(uint32_t off, uint32_t &word) {
        return locked_ && live() && !(off & 3) && off < 0xd0000 && bus.load32(off, word);
    }
    bool store32(uint32_t off, uint32_t word) {
        return locked_ && live() && !(off & 3) && off < 0xd0000 && bus.store32(off, word);
    }
    bool load64(uint32_t off, uint64_t &word) {
        return locked_ && live() && !(off & 7) && off < 0xd0000 && bus.load64(off, word);
    }
    bool store64(uint32_t off, uint64_t word) {
        return locked_ && live() && !(off & 7) && off < 0xd0000 && bus.store64(off, word);
    }
    bool cleanToPoC(void *p, unsigned bytes) {
        return locked_ && live() && bus.cleanToPoC(p, bytes);
    }
    void delayUs(unsigned us) { bus.udelay(us); }
    bool usable(Report &r) {
        auto read = [&](uint64_t pa, uint32_t &value) {
            return live() && bus.readPhysical(pa, value);
        };
        r = sample(read);
        const Wire wire = inspect(r, read);
        // Keep the inherited session. Never force a VBUS override. An
        // actual connection must also be independently assured by Bus.
        return auditFifos(r, wire) == FifoStatus::Ok && live() &&
               (wire.hs & 0x10100000u) == 0x10100000u && (wire.ss & 0x1000000u);
    }
    bool same(uint32_t off, uint32_t val) {
        uint32_t word = 0;
        return load32(off, word) && word == val;
    }
    bool installed(const dma::Config &c) {
        if (!held(c) || !locked_ || !same(0, selected.control) || !same(0x20, selected.id0) ||
            !same(0x24, selected.id1) || !same(0x28, selected.id2)) return false;
        const auto bank = selected.bank;
        const auto cb = ((1u << (((selected.id1 >> 28) & 7) + 1)) + bank) * 4096;
        if (!same(0x1000 + 4 * bank, c.cbar) || !same(0x1800 + 4 * bank, c.cba2r) ||
            !same(cb, c.sctlr) || !same(cb + 0x10, c.tcr2) || !same(cb + 0x30, c.tcr) ||
            !same(cb + 0x20, uint32_t(c.ttbr0)) || !same(cb + 0x24, uint32_t(c.ttbr0 >> 32)) ||
            !same(cb + 0x28, 0) || !same(cb + 0x2c, 0) || !same(cb + 0x38, c.mair) ||
            !same(cb + 0x3c, 0) || !same(cb + 0x58, 0) || !same(cb + 0x8f0, 0) ||
            !same(cb + 0x7f4, 0)) return false;
        for (unsigned i = 0; i < (selected.id0 & 255); ++i) {
            uint32_t match, route;
            if (!load32(0x800 + i * 4, match)) return false;
            if (i == selected.slot) {
                if (match != (0x80000000u | dma::kSid) || !same(0xc00 + i * 4, bank)) return false;
            } else if (match & 0x80000000u) {
                if (!((match ^ dma::kSid) & 0x7fffu & ~(match >> 16)) ||
                    !load32(0xc00 + i * 4, route) ||
                    (!(route & 0x30000) && (route & 255) == bank)) return false;
            }
        }
        return live();
    }
    bool held(const dma::Config &c) {
        return stream.state() == dma::StreamState::Mapped && c.generation == lease &&
               c.iova == dma::kIova && c.ttbr0 == plan.ttbr0 && c.dataPa == plan.dataPa && live();
    }
    bool revalidate(const dma::Config &c) {
        if (!lockStream()) return false;
        const bool ok = installed(c);
        unlockStream();
        return ok;
    }
    bool afterReset(const dma::Config &c) {
        Report r{};
        return usable(r) && revalidate(c);
    }
    bool beforeRun(const dma::Config &c) {
        using namespace sm8750usb::dwc3;
        uint32_t hs, ss;
        return revalidate(c) && live() && bus.readPhysical(gluePage + 0x810, hs) &&
               bus.readPhysical(gluePage + 0x830, ss) && hs != UINT32_MAX && ss != UINT32_MAX &&
               (hs & 0x10100000u) == 0x10100000u && (ss & 0x1000000u) &&
               rd(GEVNTADRLO) == dma::kIova && rd(GEVNTADRHI) == 0 &&
               rd(GEVNTSIZ) == (GEVNTSIZ_INTMASK | sm8750usb::Layout::kEventBytes) &&
               !rd(GEVNTCOUNT) && rd(DALEPENA) == 3 && live();
    }
    uint32_t rd(uint32_t off) { return bus.rd(off); }
    void wr(uint32_t off, uint32_t value) { bus.wr(off, value); }
    void barrier() { bus.barrier(); }
    void udelay(unsigned us) { bus.udelay(us); }
    uint64_t nowUs() { return bus.nowUs(); }
public:
    explicit Owner(Bus &context) : bus(context), stream(*this) {}
    Owner(const Owner &) = delete;
    Owner &operator=(const Owner &) = delete;

    // The DMA builder checks both allocations and takes a second grant
    // snapshot around the physical-page walk, always under the lock.
    bool page(const void *p, dma::Page &out) {
        return locked_ && live() && bus.page(p, out);
    }
    bool snapshot(dma::Grant &g) {
        Report r{};
        if (!locked_ || selected.state != 2 || !usable(r) || !same(0x28, selected.id2)) return false;
        g = {r, lease, dma::kSid, selected.asid, selected.id2, true, true, bus.coherent(lease)};
        return g.coherent;
    }
    bool start(dma::Window w) {
        if (attempted) return false;
        attempted = true;
        lease = bus.claimPeripheral(w);
        Report r{};
        if (!live() || !usable(r) || !lockStream()) return false;
        selected = dma::selectStream([&](uint32_t off, uint32_t &word) { return load32(off, word); });
        const bool attached = selected.state == 2 &&
            dma::build(*this, w, {1, false}, plan) == dma::Status::Ok &&
            stream.attach({selected.slot, selected.bank}, w, plan);
        unlockStream();
        return attached && serial.start(*this, w, plan);
    }
    bool poll() { return serial.poll(); }
    bool halt() { return serial.halt(); }
    Acm &pipe() { return serial.pipe(); }
    Phase phase() const { return serial.phase(); }
    dma::StreamState mapping() const { return stream.state(); }
};
} // namespace nx_usb
