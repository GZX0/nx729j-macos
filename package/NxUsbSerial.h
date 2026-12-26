// SPDX-License-Identifier: BSD-2-Clause-Patent
// Instantiate only with the reviewed private headers from nx729j-acm.py.
// Board owns the controller lock and lifetime of both pinned allocations.
// Applies to an already halted USB device with PHY, VBUS and clocks held.
// There is no host takeover, PMIC write or stream programming here.
#pragma once
#include "NxUsbDma.h"
#include "NxUsbAcm.h"
#include "Dwc3Gadget.h"

namespace nx_usb {
static_assert(sm8750usb::Layout::kBytes == dma::kBytes, "USB DMA window mismatch");
enum class Phase { Fresh, Rejected, Retained, Online, Stopped };

// Board::installed must confirm ownership, SMMU readback, SID translation,
// PHY/session and FIFO capacity. Board::held must cover every access,
// including the whole poll. The device and pipe have a single owner.
template<class Board> class Serial final : private Acm {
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
    bool usbcEmpty(uint32_t *detaches) { *detaches = 0; return false; }
    bool sessionOverride(bool) { return false; }
    bool retain() {
        stop();
        state = Phase::Retained;
        return false;
    }
public:
    Serial() = default;
    Serial(const Serial &) = delete;
    Serial &operator=(const Serial &) = delete;
    Phase phase() const { return state; }
    Acm &pipe() { return *this; }
    bool start(Board &owner, dma::Window memory, const dma::Config &plan) {
        if (state != Phase::Fresh) return false;
        state = Phase::Rejected;
        if (dma::audit(owner, memory, {1, false}, plan) != dma::Status::Ok ||
            !owner.installed(plan)) return false;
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
        core.bind(this, 1, sm8750usb::kProduct, 0, false);
        uint32_t waited = 0;
        if (!core.softReset((rd(GSNPSID) >> 16) != 0x5533, &waited) ||
            !owner.held(config) || !core.deviceRole() || !(rd(DSTS) & DSTS_DEVCTRLHLT) ||
            !core.init() || !core.run(10)) return false;
        state = Phase::Online;
        return true;
    }
    bool poll() {
        if (state != Phase::Online) return false;
        if (!board->held(config) || !core.deviceRole()) return retain();
        using namespace sm8750usb::dwc3;
        const unsigned pending = rd(GEVNTCOUNT) & 0xffffu;
        if (pending > sm8750usb::Layout::kEventBytes || (pending & 3)) return retain();
        core.poll();
        if (core.wedged() || core.stats.overflows || core.stats.cmdErrors || core.stats.startErrors)
            return retain();
        core.pump();
        core.tick();
        if (core.wedged() || core.stats.cmdErrors || core.stats.startErrors) return retain();
        return true;
    }
    // A halt never frees DMA. Even on success the owner must retire the
    // stream and invalidate translations before releasing the allocation.
    bool halt() {
        if (state != Phase::Online && state != Phase::Retained) return false;
        stop();
        if (!board->held(config) || !core.deviceRole() ||
            (rd(sm8750usb::dwc3::GSTS) & sm8750usb::dwc3::GSTS_CURMOD_MASK) !=
                sm8750usb::dwc3::GSTS_CURMOD_DEVICE || !core.halt(10)) return retain();
        state = Phase::Stopped;
        return true;
    }
};
} // namespace nx_usb
