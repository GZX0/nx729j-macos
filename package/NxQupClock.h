// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J only. SM8550 gcc-sm8550.c, sm8550.dtsi, DTBO 14.
// No wrapper reset, PLL or source programming. Clock votes are additive
// and only the bits acquired here may be returned. No IOMMU or GPI client.
#pragma once
#include <stdint.h>
#include "NxUartClock.h"
#include "NxAccessoryPads.h"

namespace nx_qup {
struct Port {
    unsigned engine, id, halt, root, bit, first, count;
    constexpr bool uart() const { return engine==0x898000; }
    constexpr bool hub() const { return engine>=0x980000; }
    constexpr unsigned wrapper() const { return hub()?0x9c0000:0x8c0000; }
    constexpr unsigned vote() const { return hub()?0x52008:0x52010; }
    constexpr unsigned shared() const { return hub()?0x180:15; }
    constexpr unsigned peers() const { return hub()?0x3fe00:0xff0; }
    constexpr unsigned mask() const { return shared()|peers(); }
    constexpr unsigned gpio(unsigned i) const { return uart() && i==4?81:first+i; }
};
constexpr Port ports[]={
    {0x898000,493,0x1e754,0x1e760,1u<<10,76,5}, // UART14 / WCN7850
    {0x880000,405,0x1e004,0x1e010,1u<<4,56,2},  // SE8 / left
    {0x98c000,499,0x17058,0x1705c,1u<<13,22,2}, // Hub 3 / right
    {0x990000,500,0x17074,0x17078,1u<<14,4,2},  // Hub 4 / motor and amps
    {0x994000,501,0x17090,0x17094,1u<<15,6,2}   // Hub 5 / motor
};
constexpr unsigned count=sizeof ports/sizeof *ports;
constexpr unsigned loop=count+1;
static_assert(ports[0].halt==nx_bt::UartClock::Se6 && ports[1].halt==nx_bt::UartClock::Se0 &&
              ports[0].root==nx_bt::UartClock::Cmd && ports[0].gpio(4)==81);
struct Report {
    enum Step : unsigned { New, Guard, Interrupt, Pads, Source, Core, Branch, Wrapper, Engine, Local, Restore,
                           Done, Supply, Reset, Wiring, Timing, Sample, Recheck };
    enum Error : unsigned { Ok, Denied, Busy, Mapping, Mux, Config, Conflict, Halt, Unstable, Unsupported,
                            Active, Dma, Rejected, Expired, Bytes, Revoked, Quarantine,
                            RootRead, RootUpdate, RootDfs, HardwareControl };
    unsigned request=0;
    Step step=New;
    Error error=Ok;
    unsigned initial=0, taken=0, cfg=0, hz=0, version=0, protocol=0, revision=0;
    unsigned firmware=0, tx=0, rx=0, dma=0, irq=0, activity=0, writes=0, echoed=0;
    struct Device {
        unsigned rail=0, millivolts=0, lines=0, resets=0, driving=0, mux=0, gates=0;
        unsigned error=0, transfers=0, touched=0, retired=0, chip=0, state=0;
    } device{};
    bool changed=false, retained=false;
    bool ok() const { return step==Done && error==Ok && !retained; }
    bool fail(Error e) { if (error==Ok) error=e; return false; }
};
template <class IO> class Clock {
    using R=Report;
    using U=nx_bt::UartClock;
    IO &io;
    const Port &p;
    R &r;
    uint64_t key=0;
    uint32_t pins[5]{}, src[4]{};
    unsigned owned=0;
    bool uncertain=false, seen=false;
    static constexpr unsigned off=1u<<31;
    bool live() {
        if (uncertain) return false;
        if (key && io.live() && io.irq(p.id,2,key)) return true;
        uncertain=true;
        return r.fail(R::Revoked);
    }
    bool sample(unsigned offReg,unsigned &v) {
        v=io.gcc(offReg);
        return v!=UINT32_MAX;
    }
    bool votes() {
        unsigned v;
        return sample(p.vote(),v) && (v&p.mask())==(r.initial|owned);
    }
    // Never change mux or drive. The UART and BT_EN must be fully
    // disconnected. A pulled-down GPIO81 must actually read low too.
    bool pads(bool first) {
        constexpr unsigned cold[]={1,1,3,1,1};
        bool mapped=false;
        for (unsigned i=0;i<p.count;++i) {
            const unsigned pin=p.gpio(i);
            unsigned v=io.pad(pin,0);
            if (v==UINT32_MAX || ((v&0x1800) && (v&0x1800)!=0x1800)) return false;
            if (p.uart()) {
                const unsigned cfg=v&~0x1800u;
                if ((cfg!=cold[i] && !(i==0 && !cfg)) ||
                    (i==4 && (io.pad(pin,4)&1u))) return false;
            } else {
                const bool mux=nx_pads::matchesPad(v);
                if (!mux && (v&~0x19c3u)) return false; // input, GPIO mode
                if (i && mux!=mapped) return false;
                mapped=mux;
            }
            if (!first && pins[i]!=v) return false;
            pins[i]=v;
        }
        return true;
    }
    bool source(bool first) {
        // Later ownership checks report the failing operation instead.
        const auto reject=[&](R::Error why) { if (first) r.fail(why); return false; };
        unsigned cmd=0, dfs=0;
        if (!sample(p.root,cmd)) return reject(R::RootRead);
        if (cmd&1u) return reject(R::RootUpdate);
        if (!p.hub()) {
            if (!sample(p.root+0x14,dfs)) return reject(R::RootRead);
            if (dfs&1u) return reject(R::RootDfs);
        }
        const unsigned n=p.uart()?4u:1u;
        for (unsigned i=0;i<n;++i) {
            unsigned v=0;
            if (!sample(p.root+4+i*4,v)) return reject(R::RootRead);
            if (!first && src[i]!=v) return false;
            src[i]=v;
        }
        // An inherited hardware-controlled TCXO permits only a read-only
        // engine survey. Keep checking all source words across GCC votes.
        r.cfg=src[0]&U::cfgMask;
        if (U::crystal(r.cfg)) {
            r.hz=19200000;
            if ((r.cfg&U::hwControl) && (!r.request || r.request>count || &ports[r.request-1]!=&p))
                return r.fail(R::HardwareControl);
        }
        else if (p.uart() && r.cfg==0x2601 && (src[1]&65535)==384 &&
                 (src[2]&65535)==((~(15625u-384))&65535) && (src[3]&65535)==((~15625u)&65535)) {
            unsigned pll=0;
            if (!sample(U::Pll,pll) || !(pll&1)) return false;
            r.hz=7372800;
        } else return false;
        if (!sample(p.root,cmd)) return reject(R::RootRead);
        if (cmd&1u) return reject(R::RootUpdate);
        return true;
    }
    bool common() {
        const unsigned cc[]={U::Core,U::Slave,U::Master,U::Double};
        const unsigned hub[]={0x23140,0x23144};
        for (unsigned i=0;i<(p.hub()?2u:4u);++i) {
            const unsigned reg=p.hub()?hub[i]:cc[i];
            unsigned v;
            if (!sample(reg,v)) return false;
            const bool gated=(p.hub()?i==0:i==1 || i==2) && (v&U::autoGate);
            if ((v&off) && !gated) return false;
        }
        return true;
    }
    bool branch(bool on) {
        unsigned value;
        if (!sample(p.halt,value) || bool(value&off)==on) return false;
        // For an automatically gated root require CMD_ROOT_OFF and
        // CMD_UPDATE clear as well as a running branch before SE access.
        return !on || !(r.cfg&U::hwControl) || (sample(p.root,value) && !(value&(off|1u)));
    }
    bool stable() {
        return live() && votes() && source(false) && pads(false) && live();
    }
    bool update(unsigned set,unsigned drop) {
        if (!(set|drop)) return true;
        if (!stable() || (set&drop) || (set&(r.initial|owned)) || (drop&~owned) ||
            ((set|drop)&~(p.shared()|p.bit))) return r.fail(R::Conflict);
        ++r.writes;
        r.changed=true;
        // Even a failed AP-side update may have reached the register.
        if (!io.vote(p.vote(),drop,set)) { uncertain=true; return r.fail(R::Unstable); }
        io.fence();
        owned=(owned|set)&~drop;
        r.taken|=set;
        if (!stable()) { uncertain=true; return r.fail(R::Unstable); }
        return true;
    }
    bool wait(bool wantCore,bool on) {
        for (unsigned tries=0;tries<=200;++tries) {
            if (!live() || !votes()) return r.fail(R::Conflict);
            if ((!wantCore || common()) && branch(on)) {
                io.fence();
                if ((!wantCore || common()) && branch(on) && stable()) return true;
                return r.fail(R::Unstable);
            }
            if (tries<200) io.delay(5);
        }
        return r.fail(R::Halt);
    }
public:
    Clock(IO &hw,const Port &port,R &result):io(hw),p(port),r(result) {}
    Clock(const Clock &)=delete;
    Clock &operator=(const Clock &)=delete;
    bool start() {
        r.step=R::Guard;
        if (!io.live()) return r.fail(R::Denied);
        if (!io.open(p)) return r.fail(R::Mapping);
        r.step=R::Interrupt;
        if (!io.irq(p.id,1,key) || !key) return r.fail(R::Busy);
        r.retained=true;
        r.step=R::Pads;
        if (!live() || !pads(true)) return r.fail(R::Mux);
        r.step=R::Source;
        if (!source(true)) return r.fail(R::Config);
        unsigned value=0;
        if (!sample(p.vote(),value)) return r.fail(R::Conflict);
        r.initial=value&p.mask();
        // An idle-looking branch with a peer's explicit vote is not ours.
        if ((r.initial&p.bit) || ((r.initial&p.peers()) && (r.initial&p.shared())!=p.shared()) ||
            !branch(false)) return r.fail(R::Conflict);
        io.fence();
        if (!stable() || !branch(false)) return r.fail(R::Conflict);
        r.step=R::Core;
        if (!update(p.shared()&~r.initial,0) || !wait(true,false)) return false;
        r.step=R::Branch;
        if (!update(p.bit,0) || !wait(true,true)) return false;
        seen=true;
        return true;
    }
    bool holds() {
        return seen && stable() && common() && branch(true) && live();
    }
    uint64_t ticket() const { return key; }
    // Normalize only observed GCC bits for the selected bus. Do not
    // count a voted but currently gated branch as a live interconnect.
    bool capture(unsigned bus,nx_pads::Observation &out) {
        out={};
        if (bus>=4 || &p!=&ports[bus+1] || !holds()) return false;
        out.cfg[2*bus]=pins[0]; out.cfg[2*bus+1]=pins[1];
        unsigned v;
        if (!sample(p.vote(),v)) return false;
        out.votes=p.hub()?((v&0x180)>>2)|((v&0xe000)>>6):v&31;
        for (unsigned bit=0;bit<10;++bit) {
            if (!(nx_pads::branches[bus]&(1u<<bit))) continue;
            const auto &item=nx_pads::gcc[bit+2];
            if (!sample(nx_pads::pages[item.page]+item.offset,v)) return false;
            if (v&item.mask) out.off|=1u<<bit;
        }
        return holds();
    }
    // Unknown activity or lost ownership leaves the software reservation
    // in place. Only a verified idle engine can lose its clock.
    void finish(bool quiescent) {
        if (!key) return;
        const auto previous=r.step;
        if (r.error==R::Ok) r.step=R::Restore;
        if (uncertain || !quiescent || (seen && !holds())) { r.fail(R::Quarantine); return; }
        if (owned&p.bit) {
            // Do not drop a clock that came on late after a timeout.
            if (!seen || !update(0,p.bit) || !wait(true,false)) { r.fail(R::Quarantine); return; }
        }
        seen=false;
        if (owned && (!branch(false) || !update(0,owned))) { r.fail(R::Quarantine); return; }
        if ((r.changed && (!votes() || !branch(false))) ||
            !io.irq(p.id,3,key) || key) { r.fail(R::Quarantine); return; }
        r.retained=false;
        r.step=r.error==R::Ok?R::Done:previous;
    }
};
} // namespace nx_qup
