// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8550 DSI0 v2.7 / BOE BF068 RM692H0. No display power, lane,
// timing, framebuffer, DMA address or IOMMU programming here.
#pragma once
#include <stdint.h>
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
             tpg=0, ack=0, timeout=0, fifo=0, phy=0, clock=0, pll=0, lanes=0;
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
template<class Bus> bool sample(Bus &io, Sample &s) {
    s.gate=Gate::Display;
    if (!io.displayOn()) return false;
    if (!clocks(io,s)) return false;
    s.gate=Gate::regVersion;
    if ((s.version=io.rd(regVersion))!=0x20070000) return false;
    s.ctrl=io.rd(regCtrl); s.status=io.rd(regStatus); s.dma=io.rd(regDma);
    s.irq=io.rd(regIrq); s.tpg=io.rd(regTpg); s.length=io.rd(regLength);
    s.ack=io.rd(regAck); s.timeout=io.rd(regTimeout); s.trigger=io.rd(regTrig);
    s.fifo=io.rd(regFifo); s.phy=io.rd(regPhy); s.clock=io.rd(regClock);
    s.pll=io.rd(regPll); s.lanes=io.rd(regLanes);
    s.gate=Gate::Mode;
    // Four lanes, enabled, command only, SW trigger, no shared trigger mux.
    if ((s.ctrl&0x1f7)!=0x1f5 || (s.trigger&0x1000f)!=4 ||
        (s.clock&0x23f)!=0x23f || s.clock==UINT32_MAX) return false;
    s.gate=Gate::Owner;
    if (s.tpg || (s.dma&0xc0000000u) || (s.irq & ((bta|done)<<1)) ||
        (io.rd(regRxCtrl)&0xffff) || io.rd(regReset) || s.length==UINT32_MAX) return false;
    s.gate=Gate::Fault;
    if (s.ack || s.timeout || (s.status&0x80000000u) || (s.phy&0x11111) || (s.fifo&0xcccc4480u) ||
        (s.pll&0x10000) || (s.irq&error) || s.lanes==UINT32_MAX) return false;
    s.gate=Gate::Busy;
    if (s.status || (s.lanes&0x11f0fu)!=0x1f0fu) return false;
    s.gate=Gate::Display;
    if (!io.displayOn()) return false;
    s.gate=Gate::Ready;
    return true;
}

// dsi_ctrl_hw_cmn_wait_for_cmd_mode_mdp_idle tests STATUS bit 2.
// Allow one frame at 60 Hz before touching a command. Do not wait through
// DMA, BTA, ULPS, loss of clocks, ownership changes or controller errors.
template<class Bus> bool acquireIdle(Bus &io, Sample &s) {
    constexpr unsigned polls = 340;
    for (unsigned i=0;;++i) {
        s = {};
        if (sample(io,s)) return true;
        if (s.gate!=Gate::Busy || s.status!=4 || (s.lanes&0x11f00u)!=0x1f00u || i==polls)
            return false;
        io.wait(50);
    }
}

struct Session {
    unsigned base=0, current=0, packets=0, writes=0, response=0, count=0;
    int last=0;
    bool stopped=false;

    int stop(int rc) { stopped=true; return rc; }
    template<class Bus> int send(Bus &io, uint32_t cmd, unsigned level=0) {
        Sample s;
        const bool reading=cmd==getDbv;
        if (!acquireIdle(io,s)) return (s.gate==Gate::Busy || s.gate==Gate::Display) ? EBUSY : ENOTSUP;
        const unsigned bytes=cmd==longThree ? 8 : 4;
        const uint32_t masks=s.irq&~irqEvents;
        const uint32_t dma=s.dma|embeddedLP;
        if (io.rd(regStatus) || (io.rd(regLanes)&0x11f0fu)!=0x1f0fu || !io.displayOn()) return EBUSY;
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
        if (!clocks(io,check)) return stop(EIO);
        bool ours=io.rd(regTpg)==tpgFifo && io.rd(regDma)==dma &&
                  io.rd(regLength)==bytes && io.rd(regCtrl)==s.ctrl &&
                  io.rd(regTrig)==s.trigger && (io.rd(regIrq)&~irqEvents)==masks;
        if (!ours) return stop(EIO);
        // Blanking can race FIFO preparation. Veto the trigger, but never
        // abandon an owned FIFO or an in-flight transaction just because
        // the display went dark. Keep the hardware checks during cleanup.
        bool fired=false, complete=false;
        if (!(io.rd(regIrq)&(done|bta|error)) && !io.rd(regStatus) &&
            (io.rd(regLanes)&0x11f0fu)==0x1f0fu && io.displayOn()) {
            io.wr(regGo,1);
            ++packets;
            fired=true;
            for (unsigned i=0;i<500;++i) {
                io.wait(10);
                if (!clocks(io,check)) return stop(EIO);
                const auto irq=io.rd(regIrq);
                if (irq&error) break;
                if ((irq&done) && !(io.rd(regStatus)&0x13) &&
                    (!reading || (io.rd(regRxCtrl)>>16))) { complete=true; break; }
            }
        }
        // Never reset or retarget an in-flight engine, even on timeout.
        if (!clocks(io,check) || (io.rd(regStatus)&0x13) || io.rd(regTpg)!=tpgFifo ||
            io.rd(regDma)!=dma || io.rd(regLength)!=bytes || io.rd(regCtrl)!=s.ctrl ||
            io.rd(regTrig)!=s.trigger || (io.rd(regIrq)&~irqEvents)!=masks) return stop(EIO);
        const uint32_t irq=io.rd(regIrq);
        if (reading && complete) {
            count=io.rd(regRxCtrl)>>16;
            const uint32_t reply=io.rd(regRx);
            response=reply>>24;
            if (count==4 && response==0x22) received=(reply>>8)&0xffff;
            else complete=false;
        }
        io.wr(regTpg,0); io.wr(regReset,1); io.wait(1); io.wr(regReset,0);
        io.wr(regLength,s.length); io.wr(regDma,s.dma);
        if (irq&(done|bta)) io.wr(regIrq,masks|(irq&(done|bta)));
        if (io.rd(regDma)!=s.dma || io.rd(regLength)!=s.length || io.rd(regTpg) ||
            (irq&error) || io.rd(regAck) || io.rd(regTimeout) || (io.rd(regFifo)&0xcccc4480u))
            return stop(EIO);
        if (!fired) return EBUSY;
        if (!complete) return stop((irq&done) ? EIO : ETIMEDOUT);
        return 0;
    }
    template<class Bus> int read(Bus &io) {
        if (int rc=send(io,maxTwo)) return rc;
        if (int rc=send(io,getDbv)) return rc;
        return io.displayOn() ? 0 : EBUSY;
    }
    template<class Bus> int step(Bus &io, int direction) {
        if (direction < -1 || direction > 1) return EINVAL;
        if (stopped) return EIO;
        if (!base && direction) return EAGAIN; // require an explicit baseline read first
        if (int rc=send(io,page0)) return rc;
        if (int rc=read(io)) return rc;
        if (!base) {
            // No fallback to the Linux default. Capture two consistent
            // 0x52 replies before even considering a brightness write.
            unsigned first=received;
            if (int rc=read(io)) return rc;
            if (received!=first || first<64 || first>3515) return stop(ERANGE);
            current=base=first;
        }
        if (received!=current) return stop(EIO);
        const int target=direction ? int(current)+direction*32 : int(base);
        if (target==int(current)) return 0;
        if (target<64 || target>3515 || target<int(base)-128 || target>int(base)+128 ||
            (target>2047 && target>int(base))) return ERANGE;
        if (int rc=send(io,longThree,unsigned(target))) return rc;
        ++writes;
        if (int rc=read(io)) return stop(rc);
        if (received!=unsigned(target)) return stop(EIO);
        current=received;
        return 0;
    }
private:
    unsigned received=0;
};
} // namespace nx_panel
