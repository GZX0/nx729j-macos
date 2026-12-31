// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <string.h>
#include "NxDpRoute.h"

namespace {
using namespace nx_dp_switch;
using Pan=nx_alt::Subscription;
constexpr uint32_t base=3u<<16 | 1u<<19 | 1u<<22;
struct Cable {
    nx_alt::Sample a{};
    Pan::View pan{Pan::Listening,Pan::None,1,1,false};
    nx_ucsi::View port{nx_ucsi::View::Ready,1,base | 2u<<29,0x120,0,100};
    Cable(unsigned orientation=0, unsigned pin=3, unsigned flags=64) {
        a.listening=true;
        uint8_t msg[32]={12,128,0,0, 2,0,0,0, 0x16,0,1,255};
        msg[13]=uint8_t(orientation);
        msg[14]=pin==3 || pin==5 ? 2 : 3;
        msg[20]=uint8_t(pin|flags);
        assert(a.observe(msg,sizeof msg,99));
    }
    Target get(uint64_t now=100,bool pending=false) const {return Target::select(a,pan,port,pending,now);}
};

void notifications() {
    for(unsigned dir=0;dir<3;++dir) for(unsigned i=0;i<256;++i) {
        Cable c(dir,i&63,i&192);
        const auto t=c.get();
        const unsigned pin=i&63;
        const bool dp=dir<2 && pin>=3 && pin<=6 && (i&192)!=128;
        assert(t.routed()==dp);
        if(!dp) continue;
        assert(t.path==(dir ? Path::Reverse : Path::Normal) && t.lanes==((pin&1) ? 4 : 2));
        assert(t.hpd==bool(i&64) && t.irq==bool(i&128));
        assert(!c.get(99).routed() && !c.get(100,true).routed());
        assert(!c.get(4100).routed() && c.get(4099).routed());
        assert(!c.get(30099).routed());
    }
    Cable c;
    for(unsigned peer=0;peer<8;++peer) for(unsigned mode=0;mode<8;++mode)
    for(unsigned flags=0;flags<16;++flags) for(unsigned err=0;err<=1;++err) {
        c.port.status=peer<<29 | flags<<19 | mode<<16 | err<<15;
        const bool good=(peer==2 || peer==4) && (flags&9)==9 && !err && mode==3;
        assert(c.get().routed()==good);
    }
    c=Cable();
    c.pan.waiting=true;
    assert(!c.get().routed());
    c.pan.waiting=false; c.pan.confirmed=0;
    assert(!c.get().routed());
    c.pan.confirmed=1; c.pan.state=Pan::Failed;
    assert(!c.get().routed());
    c=Cable(); c.port.sampled=98;
    assert(!c.get().routed());
    c.port.sampled=99; assert(!c.get().routed());
    c=Cable(); c.port.status|=1u<<2; assert(!c.get().routed());
    c=Cable(); c.port.status|=1u<<12; assert(!c.get().routed());
    c=Cable();
    c.port.sampled=100; c.port.generation=0;
    assert(!c.get().routed());
    c.a.mux=0;
    assert(c.get().path==Path::Isolated);
    assert(decode(true,1,false,0)==Path::Isolated && decode(true,0,false,0)==Path::Unknown);
}

// A stable DP dock generates HPD service interrupts at roughly one-second
// intervals. An IRQ must not move a GET to a different insertion or relabel
// a pre-HPD query. This exercises the parser without the GLINK transport.
void irqOrder() {
    using Sample=nx_alt::Sample;
    auto pulse=[](Cable &c,uint64_t at,unsigned flags,unsigned direction=0,unsigned pin=4) {
        uint8_t msg[32]={12,128,0,0, 2,0,0,0, 0x16,0,1,255};
        msg[13]=uint8_t(direction);
        msg[14]=pin==3 || pin==5 ? 2 : 3;
        msg[20]=uint8_t(flags|pin);
        const auto prev=c.a;
        assert(c.a.observe(msg,sizeof msg,at));
        ++c.pan.notices;
        return c.a.carryDpIrq(prev);
    };
    for (unsigned flip=0;flip<2;++flip) for (unsigned pin=3;pin<=6;++pin) {
        Cable c(flip,pin);
        for (unsigned i=0;i<3;++i) {
            const unsigned at=1100+i*1000;
            assert(pulse(c,at,i==1?64:192,flip,pin));
            assert(c.a.events==2+i && c.a.received==at && c.a.irqSince==99);
            assert(!c.get(at).routed()); // newest PAN still owes an ACK
            ++c.pan.confirmed;
            const auto route=c.get(at);
            assert(route.routed() && route.event==2+i && route.generation==1);
            assert(route.hpd && route.irq==(i!=1));
            const unsigned invalid[]={98u,99u,at,at+1};
            for (unsigned bad : invalid) {
                auto t=c;
                t.port.sampled=bad;
                assert(!t.get(at).routed());
            }
            auto newer=c;
            newer.port.sampled=at+1;
            assert(newer.get(at+1).routed());
        }
        assert(c.get(4099).routed() && !c.get(4100).routed());
        // A falling HPD destroys the chain even on the same DP pin.
        assert(!pulse(c,3200,0,flip,pin));
        ++c.pan.confirmed;
        assert(!c.a.irqChain && !c.a.irqSince && !c.get(3200).routed());
        assert(!pulse(c,3300,192,flip,pin));
        ++c.pan.confirmed;
        assert(!c.get(3300).routed());
        c.port.sampled=3301;
        assert(c.get(3301).routed());
    }
    for (unsigned i=0;i<12;++i) {
        Cable c(0,4);
        unsigned at=200, flags=192, dir=0, pin=4;
        switch (i) {
            case 0: at=99; break; // same millisecond
            case 1: at=98; break;
            case 2: at=30099; break; // stale
            case 3: dir=1; break;
            case 4: pin=6; break; // same mux, different assignment
            case 5: pin=3; break;
            case 6: flags=64; break; // no IRQ asserted on either side
            case 7: flags=128; break;
            case 8: c.a.withdraw(Sample::Change); break;
            case 9: c.a.withdraw(Sample::Frame); break;
            case 10: c.a.events=UINT32_MAX; break;
            case 11: c.a.hpd=0; break;
        }
        assert(!pulse(c,at,flags,dir,pin) && !c.a.irqChain && !c.a.irqSince);
    }
    Cable c(0,4);
    assert(pulse(c,30098,192));
    ++c.pan.confirmed;
    c.port.sampled=30000;
    assert(c.get(30098).routed() && !c.get(30099).routed());
    assert(!pulse(c,30099,192)); // new frame must earn a fresh GET
    ++c.pan.confirmed;
    assert(!c.get(30100).routed());
    c.port.sampled=30100;
    assert(c.get(30100).routed());
    assert(pulse(c,30101,192));
    c.a.withdraw(Sample::Change);
    assert(!c.a.irqChain && !c.a.irqSince && !c.a.confirmedBy(30100,30101));
}

struct Bus {
    uint32_t cfg[2]={0x200,0x1a03}, val[2]={2,0};
    uint32_t in11=1, cfg11=1;
    unsigned orientations=0, flipAt=0;
    unsigned seen=0, revoke=0, writes=0, failed=0, dropped=0, garbled=0, reads=0;
    unsigned log[1024]{};
    bool revoked=false;
    bool owned() {
        assert(!revoked);
        revoked=++seen==revoke;
        return !revoked;
    }
    uint32_t read(unsigned pin,unsigned offset) {
        assert(!revoked && (pin==11 || pin==90 || pin==91) && (offset==0 || offset==4));
        if(++reads==garbled) return ~0u;
        if(pin==11) {
            if(!offset) return cfg11;
            if(++orientations==flipAt) in11^=1;
            return in11;
        }
        return offset ? val[pin-90] : cfg[pin-90];
    }
    bool write(unsigned pin,unsigned offset,uint32_t value) {
        assert(!revoked && (pin==90 || pin==91) && offset==4 && (value==0 || value==2));
        assert(pin!=91 || val[0]==2);
        assert(writes<1024);
        log[writes++]=pin*10+value/2;
        if(writes!=dropped) val[pin-90]=value;
        return writes!=failed;
    }
};
void switches() {
    auto live=[](const Target &) {return true;};
    Target a=Cable().get(), b=Cable(1,4).get(), off{};
    Bus io{};
    Switch sw{};
    io.in11=0;
    assert(sw.set(io,off,live)==Switch::Unavailable && !io.seen && !io.writes);
    assert(sw.set(io,a,live)==Switch::Ready && io.writes==1 && io.log[0]==900);
    assert(sw.set(io,a,live)==Switch::Ready && io.writes==1);
    io.in11=1;
    assert(sw.set(io,b,live)==Switch::Ready && io.writes==4);
    assert(io.log[1]==901 && io.log[2]==911 && io.log[3]==900);
    assert(sw.set(io,off,live)==Switch::Disconnected && io.writes==5 && io.log[4]==901 && io.val[1]==2);
    for(unsigned i=0;i<100;++i) {
        io.in11=0;
        assert(sw.set(io,a,live)==Switch::Ready && sw.applied==Path::Normal);
        io.in11=1;
        assert(sw.set(io,b,live)==Switch::Ready && sw.applied==Path::Reverse);
        assert(sw.set(io,off,live)==Switch::Disconnected && sw.applied==Path::Isolated);
    }
    io.val[0]=0;
    unsigned before=io.writes;
    assert(sw.set(io,b,live)==Switch::Contended && io.writes==before);
    constexpr unsigned badCfg[]={0u,4u,0xa00u,0x1200u,0x2201u,~0u};
    for(unsigned cfg : badCfg) {
        Bus bad{}; bad.cfg[0]=cfg;
        assert(sw.set(bad,b,live)==Switch::Unavailable && !bad.writes);
    }
    Bus ref{}; Switch route{};
    unsigned steps=0;
    assert(route.set(ref,b,[&](const Target &){++steps;return true;})==Switch::Ready);
    assert(ref.orientations==8);
    for(unsigned i=1;i<=ref.orientations;++i) {
        Switch s{}; Bus x{}; x.flipAt=i;
        assert(s.set(x,b,live)==Switch::Stale && x.val[0]==2 && s.applied==Path::Isolated);
        if(i<=2) assert(!x.writes);
        if(i<=4) assert(x.writes<=1);
    }
    {
        Switch s{}; Bus x{}; x.cfg11=0x201;
        assert(s.set(x,b,live)==Switch::Stale && !x.writes && !x.orientations);
        x.cfg11=1;
        assert(s.set(x,b,live)==Switch::Ready);
        x.in11=0;
        assert(s.set(x,b,live)==Switch::Stale && x.val[0]==2 && s.applied==Path::Isolated);
    }
    for(unsigned i=1;i<=steps;++i) {
        Switch s{}; Bus x{}; unsigned k=0;
        assert(s.set(x,b,[&](const Target &){return ++k!=i;})==Switch::Stale && x.val[0]==2);
    }
    for(unsigned i=1;i<=ref.writes;++i) for(unsigned lost=0;lost<2;++lost) {
        Bus x{}; Switch s{};
        (lost ? x.dropped : x.failed)=i;
        assert(s.set(x,b,live)==Switch::Failed && x.val[0]==2 && s.fault);
        unsigned n=x.writes;
        assert(s.set(x,b,live)==Switch::Failed && x.writes==n);
    }
    for(unsigned i=1;i<=ref.seen;++i) {
        Bus x{}; Switch s{}; x.revoke=i;
        assert(s.set(x,b,live)!=Switch::Ready && x.revoked);
    }
    for(unsigned i=1;i<=ref.reads;++i) {
        Bus x{}; Switch s{}; x.garbled=i;
        assert(s.set(x,b,live)!=Switch::Ready);
    }
    ref.cfg[0]=0xa00;
    assert(route.set(ref,off,live)==Switch::Failed && ref.writes==2);
    Bus x{}; Switch s{};
    assert(s.set(x,b,live)==Switch::Ready);
    assert(s.set(x,a,[](const Target &){return false;})==Switch::Stale && x.val[0]==2);
}
}
int main() {notifications(); irqOrder(); switches();}
