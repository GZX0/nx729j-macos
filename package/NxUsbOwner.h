// SPDX-License-Identifier: BSD-2-Clause-Patent
// Single-use NX729J owner. All MMIO remains in the bus adapter. Never
// infer a live grant from a diagnostic report recorded earlier in boot.
#pragma once
#include "NxUsbSerial.h"
#include "NxUsbSelect.h"
#include "NxUsbStream.h"
#include "NxUsbDualSession.h"
#include "NxSmmuIsolation.h"

namespace nx_usb {
// Requesting a software table walk alone must never authorize a session write.
enum class Startup { Inherited, WireInherited, WireHighSpeed, WireDual };

// Bus supplies pinned memory, an exclusive peripheral lease, the shared
// Apps SMMU lock and MMIO at the A17 offsets. The lease pins VBUS,
// power, clocks, coherent mappings, role and PHY independently of the
// QSCRATCH bits. It excludes other drivers and sleep for its lifetime.
// isolatedVm is a lease guarantee: there are no locked translations or
// possible global aliases from other VMID 0 contexts, and the selected
// ASID remains exclusive. A snapshot of an unused bank is insufficient.
// Failed or stopped instances retain any published resources until reboot.
// Callers must serialize the worker and Acm, and keep both off the stack.
template<class Bus>
class Owner final {
    Bus &bus;
    uint64_t lease = 0;
    bool attempted = false, locked_ = false, wireWalk = false;
    dma::Selection selected{};
    dma::Config plan{};
    dma::Stream<Owner> stream;
    Serial<Owner> serial{};
    friend class Serial<Owner>;
    friend class dma::Stream<Owner>;

    HsSession<Owner> session;
    DualSession<Owner> dual;
    bool needsHs = false, permitHs = false, useDual = false;
    friend class DualSession<Owner>;
    friend class HsSession<Owner>;

    bool live() const {
        return lease && bus.peripheralHeld(lease) && (!wireWalk || bus.isolatedVm(lease));
    }
    bool peripheralHeld(uint64_t id) const { return id == lease && live(); }
    bool hsPeripheralReady(uint64_t id) { return peripheralHeld(id) && bus.hsPeripheralReady(id); }
    bool dualPeripheralReady(uint64_t id) { return useDual && peripheralHeld(id) && bus.dualPeripheralReady(id); }
    bool writeDualScratch(uint64_t pa, uint32_t word) {
        return useDual && needsHs && wireWalk && !locked_ && live() && bus.writeDualScratch(pa, word);
    }
    Vbus physicalVbus(uint64_t id) { return peripheralHeld(id) ? bus.physicalVbus(id) : Vbus::Unknown; }
    bool readPhysical(uint64_t pa, uint32_t &word) {
        return live() && bus.readPhysical(pa, word);
    }
    bool writeScratch(uint64_t pa, uint32_t word) {
        return !useDual && needsHs && wireWalk && !locked_ && live() && bus.writeScratch(pa, word);
    }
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
    bool usable(Report &r, bool first = false) {
        auto read = [&](uint64_t pa, uint32_t &value) {
            return live() && bus.readPhysical(pa, value);
        };
        r = sample(read);
        const Wire wire = inspect(r, read);
        if (auditFifos(r, wire) != FifoStatus::Ok || !live()) return false;
        // Do not silently change session strategy across a reset.
        const bool inherited = (wire.hs & 0x10100000u) == 0x10100000u && (wire.ss & 0x1000000u);
        // Only the explicit dual-PHY strategy may update both session
        // indications. It may not adopt a pre-existing connection.
        if (useDual && inherited) return false;
        if (first) needsHs = !inherited;
        if (!needsHs) return inherited;
        return permitHs && wireWalk && wire.general == 4 && wire.hs == 0x10000000 && !wire.ss &&
               (useDual ? dual.eligible(lease) : session.eligible(lease));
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
            !same(cb + 0x3c, 0) || !same(cb + 0x58, 0) || (!wireWalk && !same(cb + 0x8f0, 0)) ||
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
        if (!revalidate(c) || !live() || rd(GEVNTADRLO) != dma::kIova || rd(GEVNTADRHI) ||
            rd(GEVNTSIZ) != (GEVNTSIZ_INTMASK | sm8750usb::Layout::kEventBytes) ||
            rd(GEVNTCOUNT) || rd(DALEPENA) != 3 || !live()) return false;
        if (needsHs) return useDual ? dual.begin(lease) : session.begin(lease);
        uint32_t hs, ss;
        return readPhysical(gluePage + 0x810, hs) && readPhysical(gluePage + 0x830, ss) &&
               hs != UINT32_MAX && ss != UINT32_MAX && (hs & 0x10100000u) == 0x10100000u &&
               (ss & 0x1000000u) && live();
    }
    uint32_t rd(uint32_t off) { return bus.rd(off); }
    void wr(uint32_t off, uint32_t value) { bus.wr(off, value); }
    void barrier() { bus.barrier(); }
    void udelay(unsigned us) { bus.udelay(us); }
    uint64_t nowUs() { return bus.nowUs(); }
public:
    explicit Owner(Bus &context) : bus(context), stream(*this), session(*this), dual(*this) {}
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
    // Only a board-specific caller can request the alternative check.
    // Even then an unknown implementation or a failed ATOS is terminal.
    bool start(dma::Window w, Startup mode = Startup::Inherited) {
        if (attempted) return false;
        attempted = true;
        lease = bus.claimPeripheral(w);
        Report r{};
        // The read-only scan precedes the choice of session path.
        if (!live() || !lockStream()) return false;
        auto read = [&](uint32_t off, uint32_t &word) { return load32(off, word); };
        selected = dma::selectStream(read);
        useDual = mode == Startup::WireDual;
        permitHs = useDual || mode == Startup::WireHighSpeed;
        wireWalk = (permitHs || mode == Startup::WireInherited) &&
                   dma::wireLayout(selected.control, selected.id0, selected.id1, selected.id2);
        const bool attached = (!useDual || wireWalk) && selected.state == 2 && (!(selected.id0 & (1u << 26)) || wireWalk) &&
            live() && usable(r, true) && (!wireWalk || dma::verifyIsolation(bus, lease, read)) &&
            dma::build(*this, w, {1, false}, plan) == dma::Status::Ok &&
            stream.attach({selected.slot, selected.bank}, w, plan, wireWalk);
        unlockStream();
        return attached && serial.start(*this, w, plan);
    }
    bool poll() {
        if (serial.phase() != Phase::Online) return false;
        if (needsHs && ((useDual ? (!dual.active() || !dualPeripheralReady(lease)) :
                                  (!session.active() || !hsPeripheralReady(lease))) ||
                        physicalVbus(lease) != Vbus::Present)) {
            halt();
            return false;
        }
        return serial.poll();
    }
    bool halt() {
        // No session change until the controller has stopped. Unknown
        // cable state, a lost lease or a failed write cannot be retried.
        if (!serial.halt() || sessionRetained()) return false;
        if (useDual) return !dual.active() || dual.restore(lease);
        return !session.active() || session.restore(lease);
    }
    bool sessionRetained() const { return useDual ? dual.retained() : session.retained(); }
    Acm &pipe() { return serial.pipe(); }
    Phase phase() const { return serial.phase(); }
    dma::StreamState mapping() const { return stream.state(); }
};
} // namespace nx_usb
