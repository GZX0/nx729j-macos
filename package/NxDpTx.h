// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J SM8550 DPTX0 only. No DP PLL/pixel consumer may be active.
// Linux 6.18.66 phy-qcom-qmp-combo.c qmp_v4_configure_dp_phy,
// dispcc-sm8550.c, clk-rcg2.c and dp_ctrl.c. No writes to shared
// domain votes, USB resets, DSI, display memory or interrupt masks.
#pragma once
#include "NxDpTraining.h"
#include "ShengQmpDpTables.h"
namespace nx_dp_aux {
namespace rbr {
constexpr unsigned pll=SHENG_QMP_PHY_BASE+SHENG_QMP_DP_SERDES_OFF;
constexpr unsigned a=SHENG_QMP_PHY_BASE+SHENG_QMP_DP_TX0_OFF, b=SHENG_QMP_PHY_BASE+SHENG_QMP_DP_TX1_OFF;
constexpr unsigned lanes=SHENG_QMP_PHY_BASE+SHENG_QMP_DP_PHY_OFF;
constexpr unsigned link=dp+SHENG_DP_LINK_OFF;
constexpr unsigned gc=SHENG_DISPCC_BASE;
constexpr unsigned root=gc+0x8170, cb=gc+0x8040, intf=gc+0x8048;
constexpr unsigned branchMask=0x80000001, off=0x80000000;
static_assert(pll==0x88ea000 && a==0x88ea200 && b==0x88ea600 && lanes==0x88eaa00 &&
              link==0xae90400 && cb==0xaf08040 && intf==0xaf08048 && root==0xaf08170);
template<unsigned N>
inline bool listed(unsigned pa,unsigned base,const ShengQmpDpRegPair (&table)[N]) {
    for (const auto &p:table) if (pa==base+p.off) return true;
    return false;
}
inline bool allowed(unsigned pa) {
    if (pa&3) return false;
    switch (pa) {
        case root: case root+4: case cb: case intf:
        case lanes+0x10: case lanes+0x14: case lanes+0x18: case lanes+0x1c:
        case lanes+0x70: case lanes+0x78: case lanes+0x9c:
        case pll+0x118:
        case link: case link+4: case link+8: case link+0x2c: case link+0x38: case link+0x44:
            return true;
    }
    if (pa>=pll && pa<a)
        return listed(pa,pll,kShengQmpV6DpSerdes) || listed(pa,pll,kShengQmpV6DpSerdesRbr);
    const unsigned base=pa>=b?b:a;
    switch (pa-base) {
        case 0x0c: case 0x14: case 0x54: case 0x58: case 0x5c: return true;
    }
    return listed(pa,base,kShengQmpV6DpTx);
}
} // namespace rbr

struct TxStatus {
    enum Phase : unsigned { None, Inherited, Serializer, Locked, Branches, Fifo, Main, Driving, Releasing, Stopped };
    Phase phase=None, failed=None;
    unsigned ready=0, common=0, phy=0, main=0, switches=0, steps=0;
};
struct TxBank {
    struct Record {unsigned pa,old,last;};
    Record undo[96]{};
};

// Worker-owned backing storage avoids kernel stack growth. Save the
// first value of each field, never replay reset pulses in reverse.
template<class Port>
class Rbr {
    Port &p;
    TxBank &bank;
    TxStatus &s;
    unsigned n=0, controller=0, original=0, changed=0, gates=0;
    bool updated=false, live=false, started=false, configured=false, command=false;
    static constexpr unsigned off=rbr::off, mask=rbr::branchMask;
    bool check(unsigned pa,unsigned field,unsigned expected) {return p.match(pa,field,expected);}
    bool wait(unsigned pa,unsigned field,unsigned want,unsigned &value,unsigned us,bool cleanup=false) {
        for (unsigned i=0;i<us;i+=20) {
            if ((!cleanup && !p.bus.current()) || !p.get(pa,value)) return false;
            if ((value&field)==want) return true;
            p.delayUs(20);
        }
        return p.bad(pa,value);
    }
    bool qualified() {
        return p.bus.current() && p.routing() && p.baseIdle() && p.opened &&
               check(rbr::gc+0x8058,mask,1) && check(rbr::gc+0x8068,mask,off);
    }
    bool write(unsigned pa,unsigned v) {
        if (!rbr::allowed(pa) || !qualified()) return false;
        ++s.steps;
        return p.put(pa,v) && check(pa,UINT32_MAX,v);
    }
    bool set(unsigned pa,unsigned v) {
        unsigned word=0;
        if (!qualified() || !p.get(pa,word)) return false;
        unsigned i=0;
        for (;i<n && bank.undo[i].pa!=pa;++i) {}
        if (i==n) {
            if (n>=sizeof bank.undo/sizeof *bank.undo) return p.bad(pa,word);
            bank.undo[n++]={pa,word,word};
        }
        auto &c=bank.undo[i];
        if (word!=c.last) return p.bad(pa,word);
        c.last=v;
        return write(pa,v);
    }
    bool unwind(unsigned limit) {
        while (n>limit) {
            const auto c=bank.undo[n-1];
            unsigned v=0;
            if (!p.bus.owned() || !p.baseIdle() || !p.routing() || !p.get(c.pa,v)) return false;
            if (v!=c.old) {
                if (v!=c.last || !rbr::allowed(c.pa)) return p.bad(c.pa,v);
                if (!p.put(c.pa,c.old) || !check(c.pa,UINT32_MAX,c.old)) return false;
            }
            --n;
        }
        return true;
    }
    template<unsigned N>
    bool apply(unsigned base,const ShengQmpDpRegPair (&table)[N]) {
        for (const auto &e:table) if (!set(base+e.off,e.val)) return false;
        return true;
    }
    // All DP RCGs share the PLL muxes. The DPTX1 USB-router branch at
    // 0x8068 also consumes the DPTX0 divider. Do not gate a peer.
    bool peers() {
        for (unsigned i=0x805c;i<=0x80a0;i+=4)
            if (i!=0x8074 && i!=0x808c && i!=0x809c && !check(rbr::gc+i,mask,off)) return false;
        return check(rbr::gc+0x8044,mask,off) && check(rbr::gc+0x804c,mask,off) &&
               check(rbr::gc+0x8050,mask,off) && check(rbr::gc+0x8054,mask,off) &&
               check(rbr::gc+0x81a4,3,0) && check(rbr::gc+0x818c,3,0);
    }
    bool settled() {
        return peers() && check(rbr::cb,mask,(gates&1)?1u:off) &&
               check(rbr::intf,mask,(gates&2)?1u:off);
    }
    bool gate(unsigned pa,unsigned bit,bool on) {
        unsigned v=0;
        if (!p.baseIdle() || !p.routing() || !peers() ||
            (on && !qualified()) || !p.get(pa,v)) return false;
        if (!on && (v&mask)==off) {gates&=~bit; return true;}
        if ((v&mask)!=(on?off:1u)) return p.bad(pa,v);
        if (on) gates|=bit;
        if (!p.put(pa,on?v|1u:v&~1u) || !wait(pa,mask,on?1u:off,v,2000,!on)) return false;
        if (!on) gates&=~bit;
        ++s.switches;
        return settled();
    }
    bool select(bool run) {
        using namespace rbr;
        unsigned cmd=0,word=0;
        if (!p.baseIdle() || !p.routing() || gates || !settled() ||
            !p.get(root,cmd) || (cmd&3) || !p.get(root+4,word)) return false;
        if (run) {
            if (!qualified() || word!=original) return false;
            // BI_TCXO -> DP0_PLL_LINK / 1. HID divider for /1 is 1.
            changed=(word&~0x371fu)|0x101;
            updated=true;
        } else if (word!=changed) {
            if (word!=original) return p.bad(root+4,word);
            return true;
        }
        const auto value=run ? changed : original;
        if (!p.put(root+4,value) || !check(root+4,UINT32_MAX,value) ||
            !p.put(root,cmd|1) || !wait(root,1,0,cmd,2000,!run)) return false;
        return check(root+4,UINT32_MAX,value) && settled();
    }
    const ShengQmpDpRegPair (&profile() const)[9] {
        return p.r.link.khz==270000 ? kShengQmpV6DpSerdesHbr : kShengQmpV6DpSerdesRbr;
    }
    bool ready() {
        using namespace rbr;
        for (const auto &reg:profile()) if (!check(pll+reg.off,UINT32_MAX,reg.val)) return false;
        return check(lanes+0x70,255,1) && check(pll+0x1f8,1,1) && check(pll+0x1d0,3,3) && check(lanes+0xe4,3,3);
    }
    bool serializer() {
        using namespace rbr;
        s.phase=TxStatus::Serializer;
        // qmp_combo_configure_dp_phy: on Pin D power only the pair
        // selected for DP by the actual Type-C orientation.
        const unsigned power=p.r.before.lanePower();
        if (!apply(pll,kShengQmpV6DpSerdes) || !apply(pll,profile()) ||
            !apply(a,kShengQmpV6DpTx) || !apply(b,kShengQmpV6DpTx) ||
            !set(lanes+0x14,15) || !set(lanes+0x18,power) ||
            !set(lanes+0x1c,p.r.before.direction ? 0x4c:0x5c) ||
            !check(lanes+0x24,255,0x13) || !check(lanes+0x28,255,0xa4) ||
            !set(lanes+0x78,5) || !set(lanes+0x9c,5) || !set(lanes+0x70,1)) return false;
        configured=true;
        constexpr unsigned seq[]={1,5,1,9};
        for (auto v:seq) if (!write(lanes+0x10,v)) return false;
        if (!set(pll+0x118,0x20) || !wait(pll+0x1f8,1,1,s.ready,10000) ||
            !wait(pll+0x1d0,3,3,s.common,10000) || !write(lanes+0x10,0x19) ||
            !wait(lanes+0xe4,3,3,s.phy,10000)) return false;
        s.phase=TxStatus::Locked;
        return ready();
    }
    bool fifoSync() {
        using namespace rbr;
        s.phase=TxStatus::Fifo;
        const bool both=p.r.before.count==4;
        if (!set(a+0x58,0x10) || !set(a+0x54,both || p.r.before.direction ? 0x3f:0x15) ||
            !set(b+0x58,0x10) || !set(b+0x54,both || !p.r.before.direction ? 0x3f:0x15) ||
            !write(lanes+0x10,0x18)) return false;
        p.delayUs(2000);
        return write(lanes+0x10,0x19) && wait(lanes+0xe4,3,3,s.phy,10000) && ready() &&
               set(a+0x5c,10) && set(b+0x5c,10) && set(a+0x14,0x27) && set(b+0x14,0x27) &&
               set(a+0xc,0x20) && set(b+0xc,0x20);
    }
    unsigned ctrl=0, programmed=0;
    bool enableMain(bool enhanced) {
        using namespace rbr;
        s.phase=TxStatus::Main;
        controller=n;
        if (!settled() || !ready() || !p.get(link,ctrl) || (ctrl&0x13) ||
            !check(link+4,UINT32_MAX,0) || !check(link+0x40,0x79,0)) return false;
        // Local mainlink soft reset only. Never reset the DPTX0 AHB
        // block, which would invalidate ownership of the AUX FIFO.
        const unsigned count=p.r.before.count;
        unsigned levels=0;
        if (!p.get(link+0x44,levels) || levels==UINT32_MAX) return false;
        programmed=(ctrl&~(3u<<23))|(1u<<25)|1u;
        command=true;
        if (!write(link,ctrl|2) || !write(link,ctrl) || !write(link,programmed) ||
            !set(link+0x38,0xe4) || !set(link+8,0x4107|((count-1u)<<4)|(enhanced?64u:0u)) ||
            !set(link+0x2c,0x21) || !set(link+0x44,(levels&~31u)|(count==2?8u:5u))) return false;
        p.mainlink=live=true;
        s.phase=TxStatus::Driving;
        return p.attached() && settled();
    }
public:
    Rbr(Port &port,TxBank &memory,TxStatus &out):p(port),bank(memory),s(out) {}
    bool start(bool enhanced) {
        using namespace rbr;
        if (started || s.phase!=TxStatus::None || p.r.before.count!=p.r.link.lanes ||
            (p.r.before.count!=4 && p.r.before.count!=2)) return false;
        const auto &l=p.r.link;
        if (l.khz>p.r.sink.rate || (l.khz!=162000 && !(l.khz==270000 && l.lanes==2 &&
            l.width==1920 && l.height==1080 && (l.hz==50 || l.hz==60)))) return false;
        s.phase=TxStatus::Inherited;
        if (!p.attached() || !settled() || !check(root,3,0) || !p.get(root+4,original) ||
            (original&0x371e) || !check(lanes+0x10,UINT32_MAX,0) || !check(lanes+0x18,255,0x67) ||
            !check(pll+0x1f8,1,0) || !check(pll+0x1d0,3,0) || !check(lanes+0xe4,3,0)) return false;
        started=true;
        if (!serializer()) return false;
        s.phase=TxStatus::Branches;
        return select(true) && gate(cb,1,true) && gate(intf,2,true) &&
               fifoSync() && enableMain(enhanced);
    }
    bool levels(unsigned v,unsigned e) {
        using namespace rbr;
        if (!live || v>3 || e>3 || v+e>3 || !p.attached() || !settled()) return false;
        const auto swing=kShengDpSwingHbrRbr[v][e], pre=kShengDpPreHbrRbr[v][e];
        return swing!=255 && pre!=255 &&
            set(a+0x14,swing|32) && set(a+0xc,pre|32) && set(b+0x14,swing|32) && set(b+0xc,pre|32);
    }
    bool pattern(unsigned n) {
        using namespace rbr;
        if (!live || n>4 || !p.attached() || !settled() || !write(link+4,0)) return false;
        return !n || (write(link+4,1u<<(n-1)) &&
            wait(link+0x40,1u<<(n+2),1u<<(n+2),s.main,10000) && p.attached());
    }
    bool stop() {
        using namespace rbr;
        if (!started) return true;
        if (p.videoHeld || p.pixelRun) return false;
        if (!live) s.failed=s.phase;
        s.phase=TxStatus::Releasing;
        if (!p.baseIdle() || !p.routing() || !peers()) return false;
        if (command) {
            unsigned word=0;
            if (gates!=3 || !settled() || !ready() || !p.get(link,word) ||
                (word!=programmed && word!=ctrl && word!=(ctrl|2))) return false;
            if (word==programmed && (!p.put(link+4,0) || !check(link+4,UINT32_MAX,0))) return false;
            if (!p.put(link,ctrl) || !check(link,UINT32_MAX,ctrl) || !unwind(controller)) return false;
            p.mainlink=live=false;
        }
        if ((gates&2) && !gate(intf,2,false)) return false;
        if ((gates&1) && !gate(cb,1,false)) return false;
        if (gates || !settled() || (updated && !select(false)) ||
            !check(root,3,0) || !check(root+4,UINT32_MAX,original) || !p.idle()) return false;
        if (configured) {
            if (!p.put(lanes+0x10,0) || !check(lanes+0x10,UINT32_MAX,0)) return false;
            p.delayUs(100);
        }
        if (!unwind(0)) return false;
        unsigned value=0;
        if (configured && (!wait(pll+0x1f8,1,0,value,2000,true) ||
                           !wait(lanes+0xe4,3,0,value,2000,true))) return false;
        started=false;
        s.phase=TxStatus::Stopped;
        return p.idle() && p.routing() && check(lanes+0x18,255,0x67);
    }
};
} // namespace nx_dp_aux
