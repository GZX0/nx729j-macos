// SPDX-License-Identifier: BSD-2-Clause-Patent
// Instantiate only with the reviewed private headers from nx729j-acm.py.
// Board owns the controller lock and lifetime of both pinned allocations.
// Applies to an already halted USB device with PHY, VBUS and clocks held.
// There is no host takeover, PMIC write or stream programming here.
#pragma once
#include "NxUsbFifo.h"
#include "NxUsbAcm.h"
#include "Dwc3Gadget.h"

namespace nx_usb {
static_assert(sm8750usb::Layout::kBytes == dma::kBytes, "USB DMA window mismatch");
enum class Phase { Fresh, Rejected, Retained, Online, Stopped };

// Board::installed must confirm ownership, SMMU readback, SID translation,
// PHY/session and FIFO capacity. Board::held must cover every access,
// including the whole poll. The device and pipe have a single owner.
template<class Board,bool Online=false,class Pipe=Acm> class Serial final : private Pipe {
    static_assert(!Pipe::network || Online,"USB Ethernet needs a current UCSI and PMIC lease");
    Board *board = nullptr;
    dma::Window area{};
    dma::Config config{};
    sm8750usb::Gadget<Serial> core{};
    Phase state = Phase::Fresh;
    friend class sm8750usb::Gadget<Serial>;
    uint8_t *dma() { return area.data; }
    uint64_t dmaPhys() const { return config.iova; }
    uint32_t rd(uint32_t off) { return board->rd(off); }
    void wr(uint32_t off, uint32_t value) { board->wr(off, value); }
    void barrier() { board->barrier(); }
    void udelay(unsigned usec) { board->udelay(usec); }
    uint64_t nowUs() { return board->nowUs(); }
    void note(const char *, ...) {} // never log serial or setup payloads
    bool device() {
        using namespace sm8750usb::dwc3;
        return board->held(config) && core.deviceRole() &&
               (rd(GSTS) & GSTS_CURMOD_MASK) == GSTS_CURMOD_DEVICE;
    }
    bool quiescent() {
        using namespace sm8750usb::dwc3;
        if (!device() || (rd(DCTL) & (DCTL_CSFTRST | DCTL_RUN_STOP))) return false;
        const auto status = rd(DSTS);
        return status != UINT32_MAX && (status & DSTS_DEVCTRLHLT);
    }
    bool error() const {
        return (core.stats.connects && !acmConnectedSpeed(core.stats.speed)) ||
               core.wedged() || core.stats.disconnects || core.stats.overflows || core.stats.erratic ||
               core.stats.cmdErrors || core.stats.startErrors;
    }
    bool retain() {
        this->stop();
        state = Phase::Retained;
        return false;
    }
public:
    Serial() = default;
    Serial(const Serial &) = delete;
    Serial &operator=(const Serial &) = delete;
    Phase phase() const { return state; }
    Pipe &pipe() { return *this; }
    // Only publish counts and connection state. No control packet fields,
    // host addresses, DMA pointers, or data from either character ring.
    template<class Trace> void activity(Trace &s) const {
        s.connects=core.stats.connects;
        s.resets=core.stats.resets;
        s.events=core.stats.events;
        s.setups=core.stats.setups;
        s.speed=core.stats.connects ? unsigned(core.stats.speed) : 255u;
        s.configured=core.configured();
        if constexpr (Pipe::network) {
            s.network=true;
            s.net=this->view();
            s.node=s.net.ready;
            s.dtr=s.net.bps!=0;
            s.open=s.net.active();
            s.inBlocks=core.netStats.txNtbs;
            s.outBlocks=core.netStats.rxNtbs;
            s.badBlocks=core.netStats.ntbErrors;
            s.notifications=core.netStats.notifications;
        } else {
            s.dtr=this->lineOpen();
            s.open=this->inUse();
        }
    }
    bool start(Board &owner, dma::Window memory, const dma::Config &plan) {
        if (state != Phase::Fresh) return false;
        state = Phase::Rejected;
        if constexpr (Online) {
            // A private ASID/VMID on a live phone has a different TCR
            // and bank policy from the early, empty-domain handoff.
            if (!owner.verifyPeripheral(memory,plan)) return false;
        } else {
            if (!owner.lockStream()) return false;
            const bool valid = dma::audit(owner, memory, {1, false}, plan) == dma::Status::Ok &&
                               owner.installed(plan);
            owner.unlockStream(); // never hold the shared SMMU lock across USB reset
            if (!valid) return false;
        }
        board = &owner;
        area = memory;
        config = plan;
        if (!owner.held(config)) return false;
        using namespace sm8750usb::dwc3;
        if (roleOf(rd(GCTL)) != ROLE_DEVICE || (rd(GSTS) & GSTS_CURMOD_MASK) != GSTS_CURMOD_DEVICE ||
            (rd(DCTL) & (DCTL_CSFTRST | DCTL_RUN_STOP))) return false;
        const uint32_t status = rd(DSTS);
        if (status == UINT32_MAX || !(status & DSTS_DEVCTRLHLT)) return false;
        state = Phase::Retained; // all further failures require explicit teardown
        // Only the fresh, dedicated data region may be scrubbed.
        for (unsigned i = 0; i < nx_usb::dma::kBytes; ++i) area.data[i] = 0;
        barrier();
        core.bind(this, Pipe::network?0:1, sm8750usb::kProduct, 0, Pipe::network);
        if (core.net()!=Pipe::network || core.ports()!=(Pipe::network?0u:1u)) return retain();
        uint32_t waited = 0;
        if (!core.softReset((rd(GSNPSID) >> 16) != 0x5533, &waited) ||
            !quiescent() || !owner.afterReset(config) || !quiescent() || !core.init() ||
            !quiescent() || !acmDeviceConfig(rd(DCFG)) || !owner.beforeRun(config) || !quiescent() ||
            !core.run(10) || error() || !device()) return retain();
        state = Phase::Online;
        return true;
    }
    bool poll() {
        if (state != Phase::Online) return false;
        if (!device()) return retain();
        using namespace sm8750usb::dwc3;
        const unsigned pending = rd(GEVNTCOUNT) & 0xffffu;
        if (pending > sm8750usb::Layout::kEventBytes || (pending & 3)) return retain();
        core.poll();
        if (error() || !device()) return retain();
        core.pump();
        if (error()) return retain();
        core.tick();
        if (error()) return retain();
        return true;
    }
    // A halt never frees DMA. Even on success the owner must retire the
    // stream and invalidate translations before releasing the allocation.
    bool halt() {
        if (state != Phase::Online && state != Phase::Retained) return false;
        this->stop();
        if (!device() || !core.halt(10)) return retain();
        if constexpr (Online) {
            if (!quiescent()) return retain();
        }
        state = Phase::Stopped;
        return true;
    }
};
} // namespace nx_usb
