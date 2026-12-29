// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8550 DSI0 v2.7 / BOE BF068 RM692H0. No display power, lane,
// timing, framebuffer, DMA address or IOMMU programming here.
#pragma once
#include <stdint.h>
#include "NxSlider.h"
#if defined(KERNEL) || defined(XNU_KERNEL_PRIVATE)
#include <sys/errno.h>
#else
#include <errno.h>
#endif

namespace nx_panel {
// Raw offsets, including the 6G shift. OnePlusOSS SM8550 display-drivers
// msm/dsi/dsi_ctrl_reg.h and dsi_ctrl_hw_cmn.c, kickoff_fifo_command,
// clear_rdbk_reg, get_cmd_read_data. The internal TPG FIFO is the source
// of *every* packet, including the read requests. Never fall back to DDR.
enum Reg : unsigned {
    regVersion=0, regCtrl=4, regStatus=8, regFifo=0xc, regDma=0x3c, regLength=0x4c,
    regAck=0x68, regRx=0x6c, regTrig=0x84, regGo=0x90, regLanes=0xa8, regPhy=0xb4,
    regTimeout=0xc0, regIrq=0x110, regClock=0x11c, regPll=0x120, regTpg=0x15c,
    regPush=0x17c, regRxCtrl=0x1d4, regReset=0x1ec
};
constexpr uint32_t tpgFifo=0x30006, embeddedLP=0x14000000;
constexpr uint32_t done=1, bta=1u<<20, error=1u<<24;
constexpr uint32_t irqEvents=0x51115501u; // W1C. Keep all enable bits.
constexpr uint32_t page0=0x801500fe, maxTwo=0x80370002, getDbv=0xa0060052;
constexpr uint32_t longThree=0xc0390003;
// Both ZTE panel variants use LP FE 00, then 51 MSB LSB to restore.
// Keep the running panel's control-display (53), CABC and HDR untouched.
constexpr uint32_t dbvWord(unsigned v) {
    return 0xff000051u | (v & 0xff00u) | ((v & 255u)<<16);
}
enum class Gate { Profile, Mapping, Display, Gcc, Power, Branch, regVersion, Mode,
                  Owner, Fault, Busy, Ready };
// GopFramebuffer 53f49cd NativeLegacyDisplay.cpp initializes panel_off to
// zero even before the desktop takes over. Require evidence of a frame on
// this copy-only path, and fail closed if the exports are unavailable.
inline bool desktopActive(const volatile uint32_t *off, const volatile uint32_t *swaps) {
    return off && swaps && __atomic_load_n(swaps+7,__ATOMIC_RELAXED) &&
           __atomic_load_n(swaps+11,__ATOMIC_RELAXED) && !__atomic_load_n(off,__ATOMIC_ACQUIRE);
}
struct Sample {
    Gate gate = Gate::Profile;
    uint32_t gcc=0, power=0, cfg=0, cfg2=0, ahb=0, mdp=0, pixel=0, byte0=0, intf=0, esc=0;
    uint32_t version=0, ctrl=0, status=0, irq=0, trigger=0, dma=0, length=0,
             tpg=0, ack=0, timeout=0, fifo=0, phy=0, clock=0, pll=0, lanes=0, rxCtrl=0;
};
inline bool running(uint32_t v) { return (v & 0x80000001u)==1; }
// SM8550 gcc-kalama.c gcc_disp_ahb_clk: enable bit 0, HWCG bit 1.
// clk-branch.c skips the halt check while HWCG is active. On NX729J this
// reads 0x80000003 even with an active desktop. No clock writes here.
inline bool gccAhbAvailable(uint32_t v) {
    return v!=UINT32_MAX && (running(v) || (v&3u)==3u);
}
// SM8550 dispcc-sm8550.c mdss_gdsc uses POLL_CFG_GDSCR, also selected
// by qcom,support-cfg-gdscr on NX729J. In gdsc.c the completion bits
// are at GDSCR + 4. Require UP (16) without DOWN (15) on both sides
// of the branch reads. GDSCR bit 31 is diagnostic only on this domain.
inline bool mdssPowerUp(uint32_t cfg) {
    return (cfg & 0x18000u)==0x10000u;
}
template<class Bus> bool clocks(Bus &io, Sample &s) {
    s.gate=Gate::Gcc;
    if (!gccAhbAvailable(s.gcc=io.gcc())) return false;
    s.gate=Gate::Power;
    s.power=io.cc(0x9000);
    if (s.power==UINT32_MAX || !mdssPowerUp(s.cfg=io.cc(0x9004))) return false;
    s.ahb=io.cc(0x80a4); s.mdp=io.cc(0x800c); s.pixel=io.cc(0x8004);
    s.byte0=io.cc(0x8028); s.intf=io.cc(0x802c); s.esc=io.cc(0x8038);
    if (!mdssPowerUp(s.cfg2=io.cc(0x9004))) return false;
    s.gate=Gate::Branch;
    return running(s.ahb) && running(s.mdp) && running(s.pixel) &&
           running(s.byte0) && running(s.intf) && running(s.esc);
}
// Common hardware checks also apply while our own FIFO is loaded. In that
// case a blank cancels GO but we must still check whether we can unwind.
template<class Bus> bool controller(Bus &io, Sample &s) {
    if (!clocks(io,s)) return false;
    s.gate=Gate::regVersion;
    if ((s.version=io.rd(regVersion))!=0x20070000) return false;
    s.ctrl=io.rd(regCtrl); s.dma=io.rd(regDma);
    s.tpg=io.rd(regTpg); s.length=io.rd(regLength);
    s.ack=io.rd(regAck); s.timeout=io.rd(regTimeout); s.trigger=io.rd(regTrig);
    s.fifo=io.rd(regFifo); s.phy=io.rd(regPhy); s.clock=io.rd(regClock);
    s.pll=io.rd(regPll); s.irq=io.rd(regIrq);
    s.gate=Gate::Mode;
    // Four lanes, enabled, command only, SW trigger, no shared trigger mux.
    if ((s.ctrl&0x1f7)!=0x1f5 || (s.trigger&0x1000f)!=4 ||
        (s.clock&0x23f)!=0x23f || s.clock==UINT32_MAX) return false;
    s.gate=Gate::Owner;
    if ((s.dma&0xc0000000u) || (s.irq & ((bta|done)<<1)) ||
        ((s.rxCtrl=io.rd(regRxCtrl))&0xffff) || io.rd(regReset) || s.length==UINT32_MAX) return false;
    s.lanes=io.rd(regLanes); s.status=io.rd(regStatus);
    s.gate=Gate::Fault;
    if (s.ack || s.timeout || (s.status&0x80000000u) || (s.phy&0x11111) || (s.fifo&0xcccc4480u) ||
        (s.pll&0x10000) || (s.irq&error) || s.lanes==UINT32_MAX) return false;
    return true;
}
inline bool idle(const Sample &s) {
    return !s.status && (s.lanes&0x11f0fu)==0x1f0fu;
}
template<class Bus> bool sample(Bus &io, Sample &s) {
    s.gate=Gate::Display;
    if (!io.displayOn() || !controller(io,s)) return false;
    s.gate=Gate::Owner;
    if (s.tpg) return false;
    s.gate=Gate::Busy;
    if (!idle(s)) return false;
    s.gate=Gate::Display;
    if (!io.displayOn()) return false;
    s.gate=Gate::Ready;
    return true;
}

// dsi_ctrl_hw_cmn_wait_for_cmd_mode_mdp_idle tests STATUS bit 2.
// The NX729J also asserts CMD_BUSY during MDP scanout (5, lanes 1f00).
// Only allow read-only waiting in these two states. A standalone CMD,
// DMA, BTA, ULPS or an unknown bit cannot qualify as a frame.
constexpr unsigned framePolls = 340; // 50 us each, one frame at 60 Hz
inline bool frameActive(const Sample &s) {
    return (s.status==4 || s.status==5) && (s.lanes&0x11f00u)==0x1f00u;
}
template<class Bus> bool acquireIdle(Bus &io, Sample &s) {
    for (unsigned i=0;;++i) {
        s = {};
        if (sample(io,s)) return true;
        if (s.gate!=Gate::Busy || !frameActive(s) || i==framePolls)
            return false;
        io.wait(50);
    }
}

// During a frame edge the separate STATUS and lane STOP reads can straddle
// scanout (STATUS=0, active data lanes). Only defer before loading this
// packet. Confirm idle or MDP activity independently, with unchanged
// controller ownership. A command, DMA, BTA, ULPS or fault cannot qualify.
template<class Bus> bool frameBoundary(Bus &io, const Sample &s, Sample *confirmedIdle=nullptr) {
    if (!frameActive(s) && (s.status || (s.lanes&0x11f0fu)!=0x1f00u)) return false;
    if ((s.irq&(done|bta)) || (s.rxCtrl && s.rxCtrl!=(4u<<16))) return false;
    Sample check;
    if (!sample(io,check) && (confirmedIdle || check.gate!=Gate::Busy || !frameActive(check))) return false;
    if (check.ctrl!=s.ctrl || check.trigger!=s.trigger || check.dma!=s.dma ||
        check.length!=s.length || check.rxCtrl!=s.rxCtrl ||
        ((s.irq^check.irq)&(~irqEvents|done|bta))) return false;
    if (confirmedIdle) *confirmedIdle=check;
    return true;
}

struct Session {
    unsigned base=0, current=0, packets=0, writes=0, response=0, count=0;
    // All 16 bits, including zero, are meaningful when diagnosing a reply.
    // Rechecks count recovered read admissions, never repeated GO writes.
    unsigned rechecks=0;
    static constexpr unsigned absent=UINT32_MAX;
    unsigned target=absent, observed=absent, first=absent, delayed=absent, retries=0;
    // Keep the transaction context distinct from the next status sample.
    const char *phase="idle";
    uint32_t command=0, status=0, admissionLanes=0;
    bool fired=false;
    int last=0;
    bool stopped=false;

    int stop(int rc) { stopped=true; return rc; }
    template<class Bus> int send(Bus &io, uint32_t cmd, unsigned level=0, bool defer=false,
                                 const uint32_t *verifyEpoch=nullptr) {
        Sample s;
        const bool reading=cmd==getDbv;
        phase="admit";
        command=cmd;
        fired=false;
        if (reading) response=count=0; // never attribute an earlier 0x52 to this request
        auto finalSample=[&]() {
            status=s.status=io.rd(regStatus);
            admissionLanes=s.lanes=io.rd(regLanes);
            return io.displayOn();
        };
        auto admit=[&]() -> int {
            if (acquireIdle(io,s)) {
                if (!finalSample()) return EBUSY;
                if (idle(s)) return 0;
            } else if (s.gate!=Gate::Busy) {
                status=s.status;
                admissionLanes=s.lanes;
                return s.gate==Gate::Display ? EBUSY : ENOTSUP;
            }
            status=s.status;
            admissionLanes=s.lanes;
            if (defer) return frameBoundary(io,s) ? EAGAIN : EBUSY;
            // After a slider write we cannot return EAGAIN to the ramp.
            // For the unissued 0x37/0x52 only, permit one immediately
            // idle resample on a frame edge, then repeat the last check.
            // No FIFO is loaded, no sleep and no command is replayed.
            if (!verifyEpoch || (cmd!=maxTwo && !reading) || !io.displayOn() ||
                io.blankFrames()!=*verifyEpoch || !frameBoundary(io,s,&s) ||
                !finalSample() || !idle(s) || io.blankFrames()!=*verifyEpoch) return EBUSY;
            ++rechecks;
            return 0;
        };
        if (const int rc=admit()) return rc;
        const unsigned bytes=cmd==longThree ? 8 : 4;
        const uint32_t masks=s.irq&~irqEvents;
        const uint32_t dma=s.dma|embeddedLP;
        phase="load";
        if (s.irq&(done|bta)) io.wr(regIrq,masks|(s.irq&(done|bta)));
        if (reading) {
            io.wr(regRxCtrl,1); io.wr(regRxCtrl,0);
            if (io.rd(regRxCtrl)) return stop(EIO);
        }
        if ((io.rd(regIrq)&(done|bta|error)) || io.rd(regTpg)) return stop(EIO);
        io.wr(regReset,1); io.wait(1); io.wr(regReset,0);
        io.wr(regTpg,tpgFifo);
        if (io.rd(regTpg)!=tpgFifo) return stop(EIO);
        io.wr(regPush,cmd);
        io.wr(regPush,bytes==8 ? dbvWord(level) : 0); // FIFO accepts pairs
        io.wr(regDma,dma); io.wr(regLength,bytes);
        Sample check;
        bool blanked=false, replyReady=false, replyChanged=false;
        auto owned=[&]() {
            if (!controller(io,check)) return false;
            status=check.status;
            if (!io.displayOn()) blanked=true;
            if (replyReady && check.rxCtrl!=(4u<<16)) replyChanged=true;
            return check.tpg==tpgFifo && check.dma==dma && check.length==bytes &&
                   check.ctrl==s.ctrl && check.trigger==s.trigger && (check.irq&~irqEvents)==masks &&
                   (!reading || fired || !check.rxCtrl) && // cleared RDBK must stay empty up to GO
                   (!(check.irq&bta) || (fired && reading));
        };
        // Never restart a transaction. Wait in place with the same FIFO,
        // checking ownership on every poll, including the first idle one.
        auto ownedIdle=[&]() {
            for (unsigned i=0;;++i) {
                if (!owned() || bool(check.irq&done)!=fired) return false;
                if (idle(check)) return true;
                if (!frameActive(check) || i==framePolls) return false;
                io.wait(50);
            }
        };
        phase="armed";
        if (!ownedIdle()) return stop(EIO);
        bool complete=false;
        if (!blanked && io.displayOn()) {
            io.wr(regGo,1);
            ++packets;
            // Count a 0x51 attempt even if its completion or readback is
            // lost. Only a verified post-write 0x52 can change current.
            if (cmd==longThree) ++writes;
            fired=true;
            phase="done";
            // Keep the vendor's 5 ms DMA completion budget independent of
            // the following MDP frame. BTA may still be returning a reply.
            bool seenDone=false;
            for (unsigned i=0;i<500;++i) {
                io.wait(10);
                if (!owned() || (status&~(reading ? 0x17u : 7u)) ||
                    (check.lanes&0x1f00u)!=0x1f00u) return stop(EIO);
                if (seenDone && !(check.irq&done)) return stop(EIO);
                seenDone=(check.irq&done)!=0;
                if (seenDone && (idle(check) || frameActive(check))) {
                    if (reading) {
                        count=check.rxCtrl>>16;
                        if (!count) continue;
                        replyReady=true;
                        replyChanged=count!=4;
                    }
                    complete=true;
                    break;
                }
            }
            if (!complete) return stop(seenDone ? EIO : ETIMEDOUT);
        }
        // Even if blanked, unwind only a confirmed idle FIFO. Do not
        // consume the reply or reset a FIFO during the following frame.
        phase="drain";
        if (!ownedIdle()) return stop(EIO);
        if (reading && complete) {
            // Qualcomm get_cmd_read_data returns the short packet in
            // network order. RM692H0 uses DCS GET_DISPLAY_BRIGHTNESS
            // large (MSB, LSB). Reject a changing byte count, including
            // an extra 4-byte ACK/error reported during the drain.
            if ((io.rd(regRxCtrl)>>16)!=4) replyChanged=true;
            const uint32_t reply=replyChanged ? 0 : io.rd(regRx);
            response=reply>>24;
            if (!ownedIdle()) return stop(EIO);
            if (!replyChanged && response==0x22) received=(reply>>8)&0xffff;
            else { count=check.rxCtrl>>16; complete=false; }
        }
        phase="reset";
        const uint32_t irq=check.irq;
        io.wr(regTpg,0); io.wr(regReset,1); io.wait(1); io.wr(regReset,0);
        io.wr(regLength,s.length); io.wr(regDma,s.dma);
        if (irq&(done|bta)) io.wr(regIrq,masks|(irq&(done|bta)));
        if (io.rd(regDma)!=s.dma || io.rd(regLength)!=s.length || io.rd(regTpg) ||
            (irq&error) || io.rd(regAck) || io.rd(regTimeout) || (io.rd(regFifo)&0xcccc4480u))
            return stop(EIO);
        if (!fired) return EBUSY;
        if (!complete) { phase="reply"; return stop(EIO); }
        // A transient blank during a frame wait invalidates the request
        // even if the desktop has already returned. Never replay a write.
        if (blanked || !io.displayOn()) {
            phase="blank";
            return cmd==longThree ? stop(EBUSY) : EBUSY;
        }
        phase="idle";
        return 0;
    }
    template<class Bus> int read(Bus &io, bool defer=false, const uint32_t *verifyEpoch=nullptr) {
        observed=absent;
        if (int rc=send(io,maxTwo,0,defer,verifyEpoch)) return rc;
        if (int rc=send(io,getDbv,0,defer,verifyEpoch)) return rc;
        if (!io.displayOn()) return EBUSY;
        observed=received;
        return 0;
    }
    // Some panels may latch DBV at a frame boundary. A complete 0x52
    // returning the previous verified level permits ONE extra read pair.
    // Never leave a loaded FIFO over the sleep, or replay the 0x51.
    template<class Bus> int checkDelayed(Bus &io, uint32_t blanks, bool sliderRead) {
        phase="settle";
        Sample before, after;
        auto ready=[&](Sample &s) {
            if (!io.displayOn() || io.blankFrames()!=blanks || !acquireIdle(io,s))
                return false;
            return io.blankFrames()==blanks && !(s.irq&(done|bta)) &&
                   (!s.rxCtrl || s.rxCtrl==(4u<<16));
        };
        if (!ready(before)) return stop(EIO);
        io.sleepMs(20); // At least one frame interval at 60 or 120 Hz.
        if (!ready(after) || before.ctrl!=after.ctrl || before.trigger!=after.trigger ||
            before.dma!=after.dma || before.length!=after.length ||
            before.rxCtrl!=after.rxCtrl || ((before.irq^after.irq)&~irqEvents))
            return stop(EIO);
        ++retries;
        if (int rc=read(io,false,sliderRead?&blanks:nullptr)) return stop(rc);
        delayed=observed;
        return 0;
    }
    template<class Bus> int step(Bus &io, int direction, unsigned amount=32) {
        if (direction < -1 || direction > 1 || amount<1 || amount>32 ||
            (!direction && amount!=32)) return EINVAL;
        return apply(io,direction,amount,0,0);
    }
    // Separate from the root-only relative testing command. A native
    // request advances at most 128 units. Only the 1920 to 2048 restore
    // has been verified on hardware at this distance.
    template<class Bus> int slider(Bus &io, unsigned goal, uint32_t epoch) {
        if (stopped) return EIO;
        if (base!=nx_slider::high || !nx_slider::scale(current) || !nx_slider::scale(goal))
            return ERANGE;
        if (!io.displayOn() || io.blankFrames()!=epoch) return EBUSY;
        if (current==goal) return 0;
        const unsigned prior=writes;
        const int rc=apply(io,0,0,nx_slider::next(current,goal),epoch);
        if (rc!=EAGAIN) return rc;
        // A pre-read may have completed, but the 0x51 must never have
        // fired. A later attempt starts anew with a fresh DBV comparison.
        if (stopped || fired || writes!=prior) return stop(EIO);
        return io.displayOn() && io.blankFrames()==epoch ? EAGAIN : EBUSY;
    }
private:
    template<class Bus> int apply(Bus &io, int direction, unsigned amount, unsigned level, uint32_t epoch) {
        if (stopped) return EIO;
        target=observed=first=delayed=absent;
        if (!base && direction) return EAGAIN; // require an explicit baseline read first
        const bool defer=level!=0; // slider only, up to (but not including) GO on 0x51
        if (int rc=send(io,page0,0,defer)) return rc;
        if (int rc=read(io,defer)) return rc;
        if (!base) {
            // No fallback to the Linux default. Capture two consistent
            // 0x52 replies before even considering a brightness write.
            const unsigned initial=observed;
            if (int rc=read(io)) return rc;
            if (observed!=initial || initial<64 || initial>3515) return stop(ERANGE);
            current=base=initial;
        }
        if (observed!=current) return stop(EIO);
        const int requested=level ? int(level) : direction ? int(current)+direction*int(amount) : int(base);
        if (requested==int(current)) return 0;
        if (!level && (requested<64 || requested>3515 || requested<int(base)-128 || requested>int(base)+128 ||
            (requested>2047 && requested>int(base)))) return ERANGE;
        const uint32_t blanks=io.blankFrames();
        if (level && (blanks!=epoch || !io.displayOn())) return EBUSY;
        target=unsigned(requested);
        observed=absent; // A pre-write value is not evidence of a post-write sample.
        if (int rc=send(io,longThree,target,defer)) return rc;
        if (int rc=read(io,false,level?&blanks:nullptr)) return stop(rc);
        first=observed;
        if (first==current) {
            if (int rc=checkDelayed(io,blanks,level!=0)) return rc;
        }
        if (observed!=target) { phase="mismatch"; return stop(EIO); }
        if (!io.displayOn() || io.blankFrames()!=blanks) { phase="blank"; return stop(EBUSY); }
        current=observed;
        return 0;
    }
    unsigned received=0;
};
} // namespace nx_panel
