// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J, opt-in USB-only cold PHY. See SM8550 GCC, Linux 6.18
// phy-qcom-qmp-combo.c and downstream dwc3_msm_switch_utmi().
// Neither a PAN nor an idle PCS alone is permission to change lanes.
#pragma once
#include "NxPipe.h"

namespace nx_pipe {
struct ColdState {
    unsigned choice=0,master=0,aux=0,utmi=0,common=0,orientation=0,power=0;
    bool same(const ColdState &b) const {
        return choice==b.choice && master==b.master && aux==b.aux && utmi==b.utmi &&
               common==b.common && orientation==b.orientation && power==b.power;
    }
};

template<class Bus>
class Cold {
    static constexpr unsigned branch=0x139068, mux=0x13906c, scratch=0xa6f8808;
    static constexpr unsigned off=0x80000000;
    Bus &hw;
    Failure &fault;
    ColdState before{};
    bool reverse=false, admitted=false, switched=false, enabled=false, selected=false, switching=false;
    bool bad(unsigned pa,unsigned v) {
        if (!fault.pa) fault={pa,v};
        return false;
    }
    bool get(unsigned pa,unsigned &v) {
        v=UINT32_MAX;
        return (hw.coldRead(pa,v) && v!=UINT32_MAX) || bad(pa,v);
    }
    bool match(unsigned pa,unsigned mask,unsigned want) {
        unsigned v=0;
        return get(pa,v) && ((v&mask)==want || bad(pa,v));
    }
    // Safe with PIPE gated. No DWC3 core reads here. In particular check
    // the two pixel branches and DP crypto clock before accessing COM.
    bool supplies() {
        if (!hw.coldOwned() ||
            !match(0x139008,0x18000,0x10000) || !match(0x15001c,0x18000,0x10000) ||
            !match(0x139000,1,0) || !match(0x150000,1,0) || !match(0x150008,1,0) ||
            !match(0x1fd5108,1,1) || !match(0x1fd5118,1,1) ||
            !match(0x139060,off|1,1) || !match(0x139064,off|1,1) ||
            !match(0x139070,1,0) || !match(0x139074,0x371e,0) || !match(0x139070,1,0) ||
            !match(0xaf080a4,off|1,1) || !match(0xaf09000,off|1,off) ||
            !match(0xaf08000,1,0)) return false;
        for (unsigned pa=0xaf08040;pa<=0xaf08054;pa+=4)
            if (!match(pa,off|1,off)) return false;
        return true;
    }
    bool roots() {
        if (!supplies() || !match(0x13902c,1,0) || !match(0x139044,1,0) ||
            !match(0x13905c,15,0) || !match(0x139048,0x371e,0)) return false;
        constexpr unsigned clocks[]={0x139018,0x139088,0x13908c,0x139028,0x139024};
        for (unsigned pa:clocks)
            if (!match(pa,off,0)) return false;
        return match(0x139030,UINT32_MAX,before.master) && match(0x139074,UINT32_MAX,before.aux) &&
               match(0x139048,UINT32_MAX,before.utmi) &&
               match(0x13902c,1,0) && match(0x139044,1,0) && match(0x139070,1,0);
    }
    bool stopped() {
        return match(branch,off|3,off) && match(mux,3,before.choice>>8) &&
               match(scratch,UINT32_MAX,13) && match(base,3,0) && match(base+4,1,1) &&
               match(base+0x1c,15,15) && match(base+0xc,3,0) &&
               match(base+0x1c44,3,0) && match(base+0x1c00,1,1) &&
               match(base+8,UINT32_MAX,before.common) &&
               match(base+0x10,UINT32_MAX,before.orientation) &&
               match(base+0x1c40,UINT32_MAX,before.power);
    }
    bool put(unsigned pa,unsigned v) {
        if (!admitted || !hw.coldOwned()) return false;
        ++writes;
        return hw.coldStore(pa,v) || bad(pa,v);
    }
    bool restore(unsigned offset,unsigned mask,unsigned prior) {
        unsigned v=0;
        const unsigned pa=base+offset;
        if (!get(pa,v)) return false;
        return (v&mask)==(prior&mask) ||
               (put(pa,(v&~mask)|(prior&mask)) && match(pa,mask,prior&mask));
    }
    bool gate(unsigned pa,unsigned bit,bool on) {
        if (!admitted || !hw.coldOwned()) return false;
        ++writes;
        return (hw.coldGate(pa,on?0:bit,on?bit:0) && match(pa,bit,on?bit:0)) ||
               bad(pa,UINT32_MAX);
    }
    // The selector and the software PHY status bit must change together.
    // Only the scratch aperture is touched between the two 5 us waits.
    bool switchClock(bool toPipe) {
        const unsigned from=toPipe?13:4,to=toPipe?4:13;
        if (!match(scratch,UINT32_MAX,from)) return false;
        switching=true;
        if (!put(scratch,from|256)) return false;
        delayUs(5);
        if (!match(scratch,UINT32_MAX,from|256) || !put(scratch,to|256)) return false;
        delayUs(5);
        if (!match(scratch,UINT32_MAX,to|256) || !put(scratch,to) || !match(scratch,UINT32_MAX,to)) return false;
        switching=false;
        return true;
    }
public:
    unsigned writes=0;
    nx_qmp::Result result=nx_qmp::Result::Invalid;
    Cold(Bus &bus,Failure &f):hw(bus),fault(f) {}
    bool inspect(unsigned choice,bool flip,ColdState &out) {
        if (admitted || writes || (choice!=3 && choice!=0x203)) return bad(scratch,choice);
        before.choice=choice;
        if (!supplies() || !get(0x139030,before.master) || !get(0x139074,before.aux) ||
            !get(0x139048,before.utmi) || !roots()) return false;
        const auto rate=before.master&0x371f;
        if (rate!=0x104 && rate!=0x105 && rate!=0x108 && rate!=0x608)
            return bad(0x139030,before.master);
        if (!get(base+8,before.common) || !get(base+0x10,before.orientation) ||
            !get(base+0x1c40,before.power) || !stopped() || !roots()) return false;
        reverse=flip;
        out=before;
        return true;
    }
    bool read(unsigned offReg,unsigned &v) {
        return admitted && offReg<0x2000 && !(offReg&3) && get(base+offReg,v);
    }
    bool write(unsigned offReg,unsigned v) {
        return offReg<0x2000 && !(offReg&3) && put(base+offReg,v);
    }
    void delayUs(unsigned us) {hw.delayUs(us);}
    bool pipe() {
        if (selected || enabled || !hw.coldLive() || !roots() ||
            !match(scratch,UINT32_MAX,13) || !match(branch,off|3,off) ||
            !match(mux,3,before.choice>>8) || !match(base,3,1) || !match(base+0x1c,15,3) ||
            !match(base+0x10,3,reverse?3:2)) return false;
        if (before.choice>>8) {
            selected=true;
            if (!gate(mux,2,false) || !match(mux,3,0)) return false;
        }
        if (!hw.coldLive()) return false;
        enabled=true;
        if (!gate(branch,1,true)) return false;
        delayUs(2);
        return hw.coldLive() && match(branch,3,1) && match(mux,3,0);
    }
    bool pipeReady() {
        if (!enabled || !hw.coldLive() || !roots() || !match(mux,3,0)) return false;
        unsigned v=0;
        for (unsigned i=0;i<50;++i) {
            if (!get(branch,v)) return false;
            if ((v&(off|3))==1) return hw.coldLive();
            delayUs(2);
        }
        return bad(branch,v);
    }
    template<class Entry,size_t N>
    bool start(const ColdState &prior,const Entry (&seq)[N]) {
        if (admitted || writes || !before.choice || !prior.same(before) ||
            !hw.coldLive() || !roots() || !stopped()) return false;
        admitted=true;
        // Never synthesize a Route on a non-PAN USB dock. This path
        // cannot select a DP lane, touch a reset controller or vote rails.
        const auto current=[&]() {
            return hw.coldLive() && supplies() && match(scratch,UINT32_MAX,13) &&
                   match(mux,3,selected?0:before.choice>>8) &&
                   match(branch,enabled?3:off|3,enabled?1:off);
        };
        const auto snap=nx_qmp::detail::sequence(*this,nx_qmp::Mode::Usb3,reverse,current,seq);
        result=snap.result;
        if (result!=nx_qmp::Result::Ready) {
            if (result==nx_qmp::Result::Timeout) bad(base+0x1c14,snap.pcs);
            return false;
        }
        if (!current() || !pipeReady() || !match(base+0x1c14,64,0) ||
            !match(base+0x1c,15,3) || !switchClock(true)) return false;
        switched=true;
        return roots() && hw.coldLive() && match(branch,off|3,1) && match(mux,3,0);
    }
    bool usingPipe() const {return switched;}
    bool running() {
        return switched && admitted && roots() && match(scratch,UINT32_MAX,4) &&
               match(branch,off|3,1) && match(mux,3,0) &&
               match(base+0x1c,15,3) && match(base+0x1c14,64,0);
    }
    // The caller proves xHC halted before requesting teardown. Return the
    // DWC clock to UTMI *before* stopping PIPE. Recover an interrupted
    // gate only if its exact intermediate state still belongs to us.
    bool isolate() {
        if (!admitted || !writes || !roots() || !match(base,2,0) || !match(base+0x1c,3,3)) return false;
        unsigned v=0;
        if (!get(scratch,v)) return false;
        if (v==4) {
            if ((!switching && !switched) || !enabled || !match(branch,off|3,1) ||
                !match(mux,3,0) || !switchClock(false)) return false;
        } else if ((v==0x104 || v==0x10d) && enabled && switching && !switched) {
            delayUs(5);
            if (!match(scratch,UINT32_MAX,v) || !put(scratch,0x10d)) return false;
            delayUs(5);
            if (!match(scratch,UINT32_MAX,0x10d) || !put(scratch,13)) return false;
        } else if (v!=13 || switched) return bad(scratch,v);
        switched=false;
        if (!match(scratch,UINT32_MAX,13) || !roots()) return false;
        if (enabled) {
            if (!match(mux,3,0) || !match(branch,2,0) || !gate(branch,1,false)) return false;
            for (unsigned i=0;i<50;++i) {
                if (!get(branch,v)) return false;
                if ((v&(off|3))==off) break;
                delayUs(2);
            }
        }
        if (!match(branch,off|3,off) ||
            (selected && !gate(mux,2,true)) || !match(mux,3,before.choice>>8)) return false;
        // USB PCS in reset, both clients held, common block in reset.
        // The tuning table is dormant, not a claim of bitwise rollback.
        if (!restore(0x1c00,1,1) || !restore(0x1c44,3,0) ||
            !restore(0x1c40,1,before.power) || !restore(0x1c,15,15) ||
            !restore(4,1,1) || !restore(0,3,0) || !restore(0x10,3,before.orientation) ||
            !restore(8,1,before.common) || !stopped() || !roots()) return false;
        admitted=false;
        return true;
    }
};
} // namespace nx_pipe
