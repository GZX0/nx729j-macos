// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J. Withdraw an inherited, USB-only PIPE from a *halted* device
// controller on a confirmed display attachment. No role or VBUS change.
// The subsequent display/USB request still needs its own two samples.
#pragma once
#include "NxPipe.h"
#include "NxDpProbe.h"

namespace nx_pipe {
namespace park {
constexpr unsigned branch=0x139068, mux=0x13906c, scratch=0xa6f8808, global=0xa60c000;
constexpr unsigned stopped=0x80000000, enable=0xf15a000, cc=0xaf08000;
constexpr unsigned pcs=base+0x1c00, hold=base+0x1c;
constexpr unsigned changed[]={pcs,pcs+0x44,pcs+0x40,hold,base+4,base};
constexpr unsigned masks[]={1,3,1,15,1,3};
constexpr unsigned initial[]={0,3,1,3,0,1};
constexpr unsigned final[]={1,0,0,15,1,0};
constexpr unsigned root[]={0x139030,0x139048,0x139074,base+8,base+0x10,
    nx_dp_aux::dp,enable,enable+4,enable+4096,enable+4100,global+0x1a0,global+0x14c,
    scratch+8,scratch+0x28,branch};
constexpr unsigned nc=sizeof(changed)/sizeof(*changed),nr=sizeof(root)/sizeof(*root);
static_assert(nc==6 && nr==15);
struct Stamp {
    unsigned chosen=UINT32_MAX, flip=2;
    unsigned fixed[nr]{},control[nc]{};
    bool same(const Stamp &v) const {
        if (chosen!=v.chosen || flip!=v.flip) return false;
        for (unsigned j=0;j<nr;++j) if (fixed[j]!=v.fixed[j]) return false;
        for (unsigned j=0;j<nc;++j) if (control[j]!=v.control[j]) return false;
        return true;
    }
};
struct Result {
    enum Step : unsigned { Empty, Clocks, Display, Pipe, Controller, Ready,
                           Selecting, Gating, Stopping, Confirm, Isolated };
    Step step=Empty;
    unsigned writes=0, pa=0, value=0;
    bool released=false, dirty=false;
    Stamp snapshot{};
};
// Do not export a raw write primitive. Each allowed transition has a
// distinct physical address, prior state and direction. Input and output
// are exact full register words with reserved bits preserved.
constexpr bool permitted(unsigned addr,unsigned from,unsigned to) {
    if ((addr&3) || from==UINT32_MAX || to==UINT32_MAX || from==to) return false;
    if (addr==scratch)
        return (from==4 && to==0x104) || (from==0x104 && (to==0x10d || to==4)) ||
               (from==0x10d && to==13);
    if (addr==branch) return (from&(stopped|3))==1 && to==(from&~1u);
    for (unsigned j=0;j<nc;++j) {
        if (addr!=changed[j]) continue;
        const unsigned mask=masks[j], prior=from&mask;
        return (prior==initial[j] || (addr==hold && !prior)) &&
               ((from&~mask)|final[j])==to;
    }
    return false;
}
template<class Bus>
class Park {
    Bus &hw;
    Result &r;
    Stamp &s;
    unsigned completed=0;
    bool admitted=false;
    bool fail(unsigned pa,unsigned v) {
        if (!r.pa) {r.pa=pa;r.value=v;}
        return false;
    }
    bool get(unsigned pa,unsigned &v) {
        v=UINT32_MAX;
        return (hw.parkRead(pa,v) && v!=UINT32_MAX) || fail(pa,v);
    }
    bool match(unsigned pa,unsigned mask,unsigned value) {
        unsigned v;
        return get(pa,v) && ((v&mask)==value || fail(pa,v));
    }
    bool exact(unsigned pa,unsigned v) {return match(pa,UINT32_MAX,v);}
    // Also usable while switching the selector. Do not read DWC registers
    // while CLK_DIS is set or before both power domains have stabilized.
    bool clocks() {
        if (!hw.parkOwned() || !match(0x139008,0x18000,0x10000) ||
            !match(0x15001c,0x18000,0x10000) || !match(0x139000,1,0) ||
            !match(0x112000,1,0) || !match(0x150000,1,0) || !match(0x150008,1,0) ||
            !match(0x1fd5108,1,1) || !match(0x1fd5118,1,1) ||
            !match(0x139060,stopped|1,1) || !match(0x139064,stopped|1,1) ||
            !match(mux,3,0) || !match(0x13902c,1,0) || !match(0x139044,1,0) ||
            !match(0x139070,1,0) || !match(0x13905c,15,0) ||
            !match(0x139048,0x371e,0) || !match(0x139074,0x371e,0)) return false;
        constexpr unsigned live[]={0x139018,0x139088,0x13908c,0x139028,0x139024};
        for (auto a:live) if (!match(a,stopped,0)) return false;
        return match(cc,1,0) && match(cc+0xa4,stopped|1,1) && match(cc+0x1000,stopped|1,stopped);
    }
    bool displayIdle() {
        constexpr unsigned ctrl=nx_dp_aux::dp;
        for (unsigned a=cc+0x40;a<=cc+0x54;a+=4)
            if (!match(a,stopped|1,stopped)) return false;
        if (!match(cc+0x58,stopped|1,stopped) || !match(ctrl+0x10,1,0) ||
            !match(ctrl+0x14,5,0) || !match(ctrl+0x400,1,0) ||
            !match(nx_dp_aux::aux+0x30,3,0) || !match(nx_dp_aux::trans,0x200,0) ||
            !match(nx_dp_aux::irq,nx_dp_aux::all|(nx_dp_aux::all<<2),0)) return false;
        return match(0xf10b000,UINT32_MAX,1) && match(0xf10b004,1,s.flip) &&
               match(base+0xc,3,0) && match(base+0x2a18,0xff,2);
    }
    bool device() {
        return exact(global+0x120,0x33313130) && exact(global+0x140,0x4020400a) &&
               match(global+0x110,0x3800,0x2000) && match(global+0x118,0xf3,0) &&
               exact(global+0x40c,0) && match(global+0x704,0xc0000000,0) &&
               match(global+0x70c,0x23c20000,0xc20000) && match(global+0x200,0x80020010,0) &&
               match(global+0x2c0,0x80020000,0);
    }
    unsigned expect(unsigned j) const {
        return j<completed ? ((s.control[j]&~masks[j])|final[j]) : s.control[j];
    }
    bool usbOnly() {
        Failure first{};
        const auto read=[&](unsigned a,unsigned &v){return get(a,v);};
        return warm(read,bool(s.flip),first) || fail(first.pa,first.value);
    }
    bool anchor(bool gated,unsigned cfg) {
        // A handoff cannot keep using a stale orientation/clock sample.
        // In particular, after clock gating the only differences permitted
        // on PIPE_CBCR are the SW enable and the clock-off indication.
        const unsigned cbcr=gated ? (s.fixed[14]&~1u)|stopped : s.fixed[14];
        return clocks() && exact(scratch,cfg) && exact(branch,cbcr) &&
               exact(base+8,s.fixed[3]) && exact(base+0x10,s.fixed[4]) &&
               exact(root[0],s.fixed[0]) && exact(root[1],s.fixed[1]) &&
               exact(root[2],s.fixed[2]) && (gated || usbOnly());
    }
    bool stable(bool gated,unsigned cfg) {
        if (!hw.parkLive() || !anchor(gated,cfg) || !displayIdle() || !device()) return false;
        for (unsigned j=5;j<nr-1;++j) if (!exact(root[j],s.fixed[j])) return false;
        for (unsigned j=0;j<nc;++j) if (!exact(changed[j],expect(j))) return false;
        return hw.parkLive() && anchor(gated,cfg) && displayIdle() && device();
    }
    bool store(unsigned a,unsigned old,unsigned v) {
        if (!admitted || !permitted(a,old,v) || !hw.parkOwned() || !exact(a,old)) return false;
        ++r.writes;
        r.dirty=true;
        return hw.parkStore(a,old,v) || fail(a,v);
    }
    // Downstream dwc3_msm_switch_utmi. Only QSCRATCH is touched between
    // these two waits. No clock vote, retimer, pad or PMIC data writes.
    bool switchClock() {
        if (!store(scratch,4,0x104)) return false;
        hw.delayUs(5);
        if (!store(scratch,0x104,0x10d)) return false;
        hw.delayUs(5);
        return store(scratch,0x10d,13) && exact(scratch,13);
    }
    // A failed store can still have reached the bridge. On a known
    // intermediate selector remove only CLK_DIS while the original PIPE
    // is still live. This does not allow the interrupted handoff to resume.
    void releaseClock() {
        unsigned v;
        if (!r.writes || !clocks() || !match(branch,stopped|3,1) ||
            !get(scratch,v) || (v!=0x104 && v!=0x10d)) return;
        hw.delayUs(5);
        if (!store(scratch,v,v&~256u)) return;
        r.released=exact(scratch,v&~256u);
    }
public:
    Park(Bus &b,Result &out):hw(b),r(out),s(out.snapshot) {}
    bool inspect(unsigned choice,unsigned reverse) {
        if (r.step!=Result::Empty || r.writes || (choice && choice!=7) || reverse>1) return false;
        s.chosen=choice;s.flip=reverse;
        r.step=Result::Clocks;
        if (!hw.parkLive() || !clocks() || !match(branch,stopped|3,1) ||
            !exact(scratch,choice?13:4)) return false;
        r.step=Result::Display;
        if (!displayIdle()) return false;
        r.step=Result::Pipe;
        if (!usbOnly()) return false;
        r.step=Result::Controller;
        if (!device()) return false;
        for (unsigned j=0;j<nr;++j) if (!get(root[j],s.fixed[j])) return false;
        for (unsigned j=0;j<nc;++j) {
            if (!get(changed[j],s.control[j])) return false;
            const auto a=s.control[j]&masks[j];
            if (a!=initial[j] && !(changed[j]==hold && a==0)) return fail(changed[j],s.control[j]);
        }
        const auto rate=s.fixed[0]&0x371f;
        if (rate!=0x104 && rate!=0x105 && rate!=0x108 && rate!=0x608) return fail(root[0],s.fixed[0]);
        if ((s.fixed[14]&(stopped|3))!=1) return fail(branch,s.fixed[14]);
        if ((s.fixed[3]&1)!=1 || (s.fixed[4]&3)!=2+s.flip || (s.fixed[5]>>28)!=1 ||
            (s.fixed[6]!=1 && s.fixed[6]!=0x201) || s.fixed[6]!=s.fixed[8] ||
            (s.fixed[7]&~3u) || !(s.fixed[7]&1) || (s.fixed[9]&~3u) ||
            (s.fixed[6]==0x201 && (s.fixed[7]!=3 || (s.fixed[9] && s.fixed[9]!=3))) ||
            ((s.fixed[11]&3)!=1 && (s.fixed[11]&3)!=2) ||
            (s.fixed[12]&~(1u<<28)) || s.fixed[13] ||
            !stable(false,choice?13:4)) return false;
        r.step=Result::Ready;
        return true;
    }
    bool apply(const Stamp &prior) {
        if (admitted || r.step!=Result::Ready || r.writes || !s.same(prior) ||
            !stable(false,s.chosen?13:4)) return false;
        admitted=true;
        r.step=Result::Selecting;
        if (!s.chosen && !switchClock()) {releaseClock();return false;}
        if (!stable(false,13)) return false;
        r.step=Result::Gating;
        if (!store(branch,s.fixed[14],s.fixed[14]&~1u)) return false;
        for (unsigned n=0;n<50;++n) {
            unsigned v;
            if (!get(branch,v)) return false;
            if ((v&(stopped|3))==stopped) break;
            if ((v&3) || n==49) return fail(branch,v);
            hw.delayUs(2);
        }
        r.step=Result::Stopping;
        for (;completed<nc;++completed) {
            const unsigned i=completed;
            if (!stable(true,13) || !store(changed[i],s.control[i],
                (s.control[i]&~masks[i])|final[i]) || !match(changed[i],masks[i],final[i])) return false;
        }
        r.step=Result::Confirm;
        if (!stable(true,13) || !stable(true,13)) return false;
        r.step=Result::Isolated;
        r.dirty=false;
        return true;
    }
};
} // namespace park
} // namespace nx_pipe
