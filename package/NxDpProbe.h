// SPDX-License-Identifier: BSD-2-Clause-Patent
// One port, one stable Pin C or D assignment, one serialized DPTX0 AUX probe.
// SM8550 dispcc-sm8550.c, phy-qcom-qmp-combo.c (sm8550_usb3dpphy_cfg,
// qmp_v4_dp_aux_init). A distinct request may train the mainlink.
// No user modes, GX/DSI, USB PIPE, VBUS or tablet mux programming.
#pragma once
#include "NxDpRoute.h"
#include "NxDpPattern.h"

namespace nx_dp_aux {
constexpr unsigned qmp=0x088e8000, phy=qmp+0x2a00, cc=0x0af00000;
constexpr unsigned tlmm=0x0f100000, enable=tlmm+90*4096, mode=enable+4096;
constexpr unsigned clock=cc+0x8058, mask=0x80000001u;
static_assert(phy==SHENG_QMP_PHY_BASE+SHENG_QMP_DP_PHY_OFF &&
              clock==SHENG_DISPCC_BASE+SHENG_DISPCC_DPTX0_AUX_CBCR);
struct Snapshot {
    unsigned gpio[2]{}, ctl[2]{}, version=0, branch=0, direction=0, utmi=0, count=0;
    bool cold=false, parked=false, service=false;
    bool pipeOff() const {return parked || utmi==3 || utmi==0x203;}
    unsigned lanePower() const {return count==4 ? 0x7d : direction ? 0x6d : 0x75;}
    bool same(const Snapshot &s) const {
        return count==s.count && utmi==s.utmi && service==s.service && version==s.version &&
                branch==s.branch && cold==s.cold && parked==s.parked && direction==s.direction &&
                gpio[0]==s.gpio[0] && gpio[1]==s.gpio[1] && ctl[0]==s.ctl[0] && ctl[1]==s.ctl[1];
    }
};
struct Report {
    enum Stage : unsigned { Off, Resources, Pads, Pll, Controller, Qualified, Clocks,
                            Power, Setup, Switch, Receiver, Restoring, Complete };
    Stage stage=Off;
    unsigned writes=0, reg=0, value=0, generation=0, input=0;
    bool dirty=false, restored=false;
    Snapshot before{};
    Sink sink{};
    LinkResult link{};
    TxStatus tx{};
    Video video{};
};
// Small reversible register journal. A completed probe owns only the
// exact bits it changed. Never replay a saved register across a new owner.
template<class Bus>
class Probe {
    friend class Rbr<Probe>;
    friend class Pattern<Probe>;
    using Switch=nx_dp_switch::Switch;
    using Target=nx_dp_switch::Target;
    struct Change {unsigned pa,mask,old,set;};
    Bus &bus;
    Report &r;
    Target target{};
    Switch pads{};
    Change changes[36]{};
    unsigned count=0;
    bool isolation=false, opened=false, accessed=false, changedPads=false, mainlink=false;
    bool pixelRun=false, videoHeld=false;
    bool bad(unsigned pa,unsigned word=UINT32_MAX) {
        if (!r.reg) {r.reg=pa; r.value=word;}
        return false;
    }
    bool get(unsigned pa,unsigned &v) {
        return (bus.owned() && bus.fetch(pa,v) && v!=UINT32_MAX) || bad(pa);
    }
    bool match(unsigned pa,unsigned mask,unsigned want) {
        unsigned v=0;
        return get(pa,v) && (((v&mask)==want) || bad(pa,v));
    }
    bool put(unsigned pa,unsigned value) {
        if (!bus.owned()) return bad(pa);
        ++r.writes;
        return bus.put(pa,value) || bad(pa,value);
    }
    bool program(unsigned pa,unsigned field,unsigned val,bool wait=false) {
        unsigned word=0;
        if ((val&~field) || count>=sizeof changes/sizeof *changes ||
            !bus.current() || !get(pa,word)) return false;
        if ((word&field)==val) return true;
        changes[count++]={pa,field,word&field,val};
        if (!put(pa,(word&~field)|val)) return false;
        return wait ? branch(true) : match(pa,field,val);
    }
    bool branch(bool on) {
        unsigned word=0;
        for (unsigned n=0;n<100;++n) {
            if (!get(clock,word)) return false;
            if ((word&mask)==(on?1u:0x80000000u)) return true;
            delayUs(2);
        }
        return bad(clock,word);
    }
    // Check all six link branches, including PIXEL1. In particular do
    // not assert SW_RESET_PLL while any consumer still selects that PLL.
    bool baseIdle() {
        if (!bus.owned() || !match(cc+0x9000,mask,0x80000000) ||
            !match(cc+0x8000,1,0) || !match(cc+0x80a4,mask,1) ||
            !match(0x139008,0x18000,0x10000) || !match(0x15001c,0x18000,0x10000) ||
            !match(0x139000,1,r.before.parked?1u:0u) || !match(0x150000,1,0) || !match(0x150008,1,0) ||
            !match(0x1fd5108,1,1) || !match(0x1fd5118,1,1) ||
            !match(0x139060,mask,1) || !match(0x139064,mask,1) ||
            !match(0x139068,mask,r.before.pipeOff()?0x80000000u:1u) ||
            (!r.before.parked && !match(0x13906c,3,r.before.utmi>>8))) return false;
        // Only a pre-existing 19.2 MHz bi_tcxo root, no reparenting.
        return match(cc+0x81bc,1,0) && match(cc+0x81c0,0x371e,0);
    }
    bool idle() {
        if (!baseIdle()) return false;
        for (unsigned off=0x8040;off<=0x8054;off+=4) {
            const bool on=mainlink && (off==0x8040 || off==0x8048 || (pixelRun && off==0x8050));
            if (!match(cc+off,mask,on?1u:0x80000000u)) return false;
        }
        if (pixelRun && (!mainlink || !match(chart::pixel,3,0) ||
                         !match(chart::pixel+4,0x371f,0x2201))) return false;
        if (!mainlink) return true;
        return match(cc+0x8068,mask,0x80000000) && match(rbr::root,3,0) &&
            match(rbr::root+4,0x371f,0x101) && match(rbr::link,3,1) &&
            match(rbr::pll+0x1f8,1,1) && match(rbr::pll+0x1d0,3,3) &&
            match(phy+0xe4,3,3) && match(phy+0x18,255,r.before.lanePower());
    }
    bool routing() {
        // Pin D leaves the other pair reserved for USB3. Keep that
        // client held in reset and its PIPE parked for this whole test.
        const bool split=r.before.count==2;
        return (!split || (r.before.pipeOff() && match(qmp+0x1c44,3,0) &&
               match(qmp+0x1c00,1,1))) &&
               match(qmp+8,1,1) && match(qmp+4,1,0) && match(qmp,3,split?3:2) &&
               match(qmp+0x10,3,r.before.direction?3:2) && match(qmp+0x1c,15,12) &&
               match(qmp+0xc,3,0);
    }
    bool inspect() {
        r.stage=Report::Resources;
        unsigned resetWord=0;
        if (!get(0x139000,resetWord)) return false;
        // Parked core: never read DWC3. Otherwise the board must have
        // verified the halted DWC3, including the inherited QSCRATCH
        // and UTMI clocks. A running PIPE requires warm DP-only routing.
        r.before.parked=resetWord&1;
        const auto u=r.before.utmi;
        if (u && (r.before.parked || (u!=3 && u!=0x203 && u!=7 && u!=0x207))) return false;
        r.before.service=target.service;
        r.before.count=target.lanes;
        if (!target.hpd || (target.irq && !target.service) ||
            (target.lanes!=4 && !(target.lanes==2 && r.before.pipeOff())) || !target.routed() ||
            !target.event || target.generation!=r.generation || !r.generation ||
            !bus.current() || !idle()) return false;
        auto &s=r.before;
        s.direction=target.path==nx_dp_switch::Path::Reverse;
        r.stage=Report::Pads;
        const auto direction=nx_dp_switch::orientation([&](unsigned off){return read(11,off);});
        if (direction!=int(s.direction)) return bad(tlmm+11*4096+4,unsigned(direction));
        for (unsigned i=0;i<2;++i) {
            const unsigned addr=enable+i*4096;
            if (!get(addr,s.ctl[i]) || !get(addr+4,s.gpio[i])) return false;
            if ((s.ctl[i]!=1 && s.ctl[i]!=0x201) || (s.gpio[i]&~3u)) return bad(addr,s.ctl[i]);
            if (!match(addr,UINT32_MAX,s.ctl[i]) || !match(addr+4,UINT32_MAX,s.gpio[i])) return false;
        }
        if (s.ctl[0]!=s.ctl[1] || !(s.gpio[0]&1) ||
            (s.ctl[0]==0x201 && (s.gpio[0]!=3 || (s.gpio[1]!=0 && s.gpio[1]!=3))))
            return bad(enable+4,s.gpio[0]);
        r.stage=Report::Pll;
        // A cold combo must be held in reset with both clients quiet.
        // Never reset a live USB or shared PHY to manufacture this state.
        unsigned reset=0;
        if (!get(qmp+4,reset) || !match(qmp+0x1c44,3,0) ||
            !match(qmp+0x1c00,1,1)) return false;
        s.cold=reset&1;
        if (s.cold) {
            if (!s.pipeOff()) return bad(qmp+4,reset);
            if (!match(qmp,3,0) || !match(qmp+0x1c,15,15) || !match(qmp+0xc,3,0)) return false;
        } else if (!routing()) return false;
        r.stage=Report::Controller;
        if (!get(clock,s.branch)) return false;
        if ((s.branch&mask)!=1 && (s.branch&mask)!=0x80000000) return bad(clock,s.branch);
        if (!get(dp,s.version) || (s.version>>28)!=1) return bad(dp,s.version);
        return match(dp+0x10,1,0) && match(dp+0x14,5,0) && match(dp+0x400,1,0) &&
            match(aux+0x30,3,0) && match(trans,0x200,0) && match(irq,all|(all<<2),0) &&
            idle() && bus.current();
    }
    bool configure() {
        r.stage=Report::Clocks;
        if (!program(clock,1,1,true) || !idle()) return false;
        r.stage=Report::Power;
        if (r.before.cold && (!program(qmp+8,1,1) ||
            !program(qmp+0x10,3,r.before.direction?3:2) || !program(qmp,3,r.before.count==2?3:2) ||
            !program(qmp+0x1c,15,12) || !program(qmp+4,1,0) ||
            !program(qmp+0x1c40,1,1))) return false;
        if (!routing() || !idle() || !match(phy+0x10,0x1f,0) ||
            !match(phy+0x18,0x7d,0)) return false;
        // Only AUX and COM bias. No SerDes PLL, lane, PHY reset or swing.
        static constexpr uint8_t table[]={0,0x13,0xa4,0,0x0a,0x26,0x0a,3,0xb7,3};
        if (!program(phy+0x18,0x7f,0x67) || !program(qmp+0x20dc,0xff,0x17)) return false;
        for (unsigned i=0;i<sizeof table;++i)
            if (!program(phy+0x20+i*4,255,table[i])) return false;
        if (!program(phy+0x54,31,31)) return false;
        r.stage=Report::Setup;
        if (!program(aux+0x3c,0xffff,0xffff) || !program(aux+0x40,0xffff,0xffff) ||
            !program(aux+0x30,3,1) || !idle() || !bus.current()) return false;
        r.stage=Report::Switch;
        isolation=true;
        auto current=[&](const Target &){return bus.current() && idle() && routing();};
        if (r.before.ctl[0]==1 && pads.prepareInputs(*this,target,current)!=Switch::Prepared)
            return false;
        if (pads.set(*this,target,current)!=Switch::Ready) return false;
        opened=true;
        delayUs(1000);
        return attached();
    }
    // Isolate first, then close our local AUX path. Never put an old
    // polarity back on a connected SBU pair or send a packet on release.
    bool isolate() {
        if (!isolation || !changedPads) return true;
        if (pads.fault || !owned()) return false;
        if (!pads.acquired || pads.set(*this,{},[](const Target &){return false;})!=Switch::Disconnected)
            return false;
        opened=false;
        if (!match(enable+4,3,3)) return false;
        for (int i=1;i>=0;--i) {
            const unsigned pa=enable+unsigned(i)*4096;
            const unsigned cfg=r.before.ctl[i], prior=r.before.gpio[i];
            if (!owned() || !match(pa,UINT32_MAX,0x201)) return false;
            if (cfg==1 && (!put(pa,1) || !match(pa,UINT32_MAX,1))) return false;
            if (!put(pa+4,prior&2) || !match(pa+4,cfg==1 ? 2u : 3u,prior&(cfg==1 ? 2u : 3u))) return false;
        }
        return true;
    }
    bool restore() {
        if (mainlink || pixelRun || videoHeld || (r.tx.phase!=TxStatus::None && r.tx.phase!=TxStatus::Inherited &&
                         r.tx.phase!=TxStatus::Stopped)) return false;
        if (!r.writes) return true;
        if (!bus.owned() || !idle()) return false;
        const bool separated=isolate();
        if (accessed && (!match(trans,0x200,0) || !match(irq,all|(all<<2),0))) return false;
        while (count) {
            const auto c=changes[--count];
            unsigned word=0;
            if (!idle() || !get(c.pa,word) || (word&c.mask)!=c.set) return bad(c.pa,word);
            if (!put(c.pa,(word&~c.mask)|c.old)) return false;
            if (c.pa==clock ? !branch(false) : !match(c.pa,c.mask,c.old)) return false;
        }
        return separated && idle();
    }
public:
    Probe(Bus &hw,Report &out):bus(hw),r(out) {}
    bool run(const Target &assignment,unsigned pair,bool passive,const Snapshot &prior,Scratch &storage,
             TxBank *bank=nullptr,VideoBank *pattern=nullptr,unsigned independent=0,
             const Sink *expected=nullptr,Feed *feed=nullptr,Stream *stream=nullptr) {
        r={}; r.generation=assignment.generation; r.input=pair; target=assignment;
        r.before.utmi=independent;
        if (!pair || (passive && bank) || ((expected || pattern) && !bank) ||
            (feed && (!pattern || !feed->valid())) ||
            (stream && (!feed || !stream->valid() || stream->scratch!=&storage)) || !inspect()) return false;
        if (passive) {r.stage=Report::Qualified;return true;}
        if (!prior.same(r.before)) return false;
        bool success=configure();
        if (success) {
            r.stage=Report::Receiver;
            accessed=true;
            Transfer<Probe> transfer{*this,r.sink,storage};
            if (bank) {
                Rbr<Probe> source(*this,*bank,r.tx);
                Training<Probe,Rbr<Probe>> training(transfer,source,r.link);
                success=transfer.discover([&](const ShengDpStatusSnapshot &s,const uint8_t *d) {
                    if (expected && !r.sink.matches(*expected)) {
                        transfer.fail(Sink::Data);
                        return false;
                    }
                    return training.run(s,d,[&](const ShengDpTiming &m){
                        if (!pattern) return true;
                        // The desktop consumer runs inside this callback. Bind
                        // its mode to the live training result, not DPCD maxima.
                        if (!r.link.stable || !r.link.recovered || !r.link.aligned || !attached() ||
                            r.link.khz!=nx_dp_mode::streamRate(m,r.link.lanes)) return false;
                        auto &live=storage.snap;
                        live.dp_active=live.alt_valid=live.hpd_state=1;
                        live.trained=live.cr_ok=live.eq_ok=1;
                        live.four_lane=r.link.lanes==4;
                        live.link_lanes=uint8_t(r.link.lanes);
                        live.link_rate_khz=r.link.khz;
                        live.active_mode=m;
                        live.active_mode_valid=1;
                        Pattern<Probe> output(*this,*pattern,r.video);
                        return output.show(m,feed,stream);
                    },pattern!=nullptr,r.before.count);
                },target.service,r.before.count) && attached();
            } else success=transfer.discover(target.service,r.before.count) && attached();
        }
        const auto stopped=r.stage;
        r.stage=Report::Restoring;
        r.restored=restore();
        r.dirty=r.writes && (!r.restored || r.link.pending);
        if (!success || !r.restored || !bus.current()) {
            if (r.restored) r.stage=stopped;
            r.sink.clearResult();
            return false;
        }
        r.stage=Report::Complete;
        return true;
    }
    bool owned() {return bus.owned();}
    bool ownsIsolation() {return isolation && owned() && idle();}
    unsigned read(unsigned pin,unsigned off) {
        unsigned word=0;
        if ((pin!=11 && pin!=90 && pin!=91) || (off!=0 && off!=4) ||
            !get(tlmm+pin*4096+off,word)) return UINT32_MAX;
        return word;
    }
    bool write(unsigned pin,unsigned off,unsigned value) {
        if ((pin!=90 && pin!=91) || (off!=0 && off!=4) || (off ? value>3 : value!=0x201)) return false;
        if (!ownsIsolation()) return false;
        changedPads=true;
        return put(tlmm+pin*4096+off,value);
    }
    void delayUs(unsigned us) {bus.delayUs(us);}
    bool attached() {
        return opened && bus.current() && idle() && routing() && match(clock,mask,1) &&
               match(enable,UINT32_MAX,0x201) && match(mode,UINT32_MAX,0x201) &&
               match(enable+4,3,0) && match(mode+4,3,r.before.direction?3:0) &&
               match(aux+0x30,3,1);
    }
    bool load(unsigned pa,unsigned &v) {
        return opened && (pa==trans || pa==irq || pa==fifo || pa==aux+0xbc) &&
               bus.current() && get(pa,v);
    }
    bool store(unsigned pa,unsigned v) {
        return opened && (pa==trans || pa==irq || pa==fifo || pa==aux+0x4c) &&
               bus.current() && put(pa,v);
    }
};
} // namespace nx_dp_aux
