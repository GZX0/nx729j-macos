// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercise only the candidate serial transactions, never real hardware.
#include <assert.h>
#include "../package/NxAccessoryBus.h"
using namespace nx_accessory;
using R=Result;

static Lease grant(unsigned id) {
    Lease l;
    l.target=Target(id);
    l.device=route(l.target);
    l.spi=irq[bus(l.target)];
    l.generation=17; l.sourceHz=19200000; l.clockHz=400000;
    l.l9bUv=2960000; l.rtl=id!=0;
    l.exclusive=l.pinsHeld=l.irqMaskedReserved=l.noDma=true;
    l.wrapperHeld=l.powerStable=l.clockHeld=l.interconnectHeld=true;
    l.resetsReleased=l.peersParked=l.readOnlyAuthorized=true;
    l.configured=l.se8AlternatesDetached=true;
    l.pads.votes=1023;
    for (auto &c:l.pads.cfg) c=7;
    return l;
}

#include "nx729j_accessory_model.h"
using accessory_model::Bus;

static void noData(const Result &r) {
    assert(!r.usable() && r.error!=R::None && r.shoulder.state==nx_game::Shoulder::Unavailable);
    assert(!r.motorId && !r.motorState && !r.revision[0] && !r.revision[1]);
}
static void exercise(unsigned id) {
    const auto lease=grant(id);
    assert(lease.valid());
    auto denied=[&](Lease l) {
        Bus io(id); auto r=Probe<Bus>(io).run(l);
        noData(r); assert(!r.touched && !io.accesses && !io.held && r.error==R::Denied);
    };
    using Flag=bool Lease::*;
    constexpr Flag required[]={&Lease::exclusive,&Lease::pinsHeld,&Lease::irqMaskedReserved,&Lease::noDma,
        &Lease::wrapperHeld,&Lease::powerStable,&Lease::clockHeld,&Lease::interconnectHeld,
        &Lease::resetsReleased,&Lease::peersParked,&Lease::readOnlyAuthorized,&Lease::configured};
    for (auto field:required) { auto a=lease; a.*field=false; denied(a); }
    auto a=lease; a.generation=0; denied(a);
    a=lease; a.device.address^=1; denied(a);
    a=lease; a.device.irq^=1; denied(a);
    a=lease; a.device.reset^=1; denied(a);
    a=lease; a.device.controller^=0x4000; denied(a);
    a=lease; a.spi+=32; denied(a);
    a=lease; a.target=Target(65535); denied(a);
    a=lease; a.clockHz=1000000; denied(a);
    a=lease; a.sourceHz=38400000; denied(a);
    a=lease; a.rtl=!a.rtl; denied(a);
    for (unsigned lane=0;lane<2;++lane) {
        a=lease; a.pads.cfg[bus(a.target)*2+lane]|=0x800; denied(a);
    }
    for (unsigned bit=1;bit<=512;bit<<=1) if (nx_pads::branches[bus(lease.target)]&bit) {
        a=lease; a.pads.votes^=bit; denied(a);
        a=lease; a.pads.off|=bit; denied(a);
    }
    if (!id) { a=lease; a.se8AlternatesDetached=false; denied(a); }
    if (id<2) {
        a=lease; a.l9bUv=2959999; denied(a);
        a.l9bUv=3008001; denied(a);
        a.l9bUv=3008000; assert(a.valid());
    }

    Bus io(id); Probe<Bus> probe(io);
    auto result=probe.run(lease);
    assert(result.usable() && !result.ownerRequired() && result.transfers==(id<2?8u:4u));
    assert(io.writes==io.fences && io.requests==2*result.transfers && result.transfers==io.done &&
           io.done==io.tail && !io.ctrl && !io.needHold && !io.rxLen && !io.len);
    if (id<2) {
        assert(result.shoulder.state==nx_game::Shoulder::Ok && result.shoulder.stage==2 &&
               result.shoulder.diff==-2 && result.shoulder.baseline==3);
    } else if (id<4) assert(result.motorId==0x9270 && result.motorState==2);
    else assert(result.revision[0]==0x1a74 && result.revision[1]==0x2b74);
    auto count=io.accesses;
    assert(probe.run(lease).error==R::Denied && io.accesses==count);
    for (unsigned k=1;k<=result.transfers;++k) {
        Bus b(id); b.allOnesAt=k;
        auto r=Probe<Bus>(b).run(lease);
        noData(r);
        assert(r.error==R::Invalid && r.retired && r.transfers==k-1 && b.done==k);
    }

    // Each failed MMIO and every single generation check must stop all IO.
    for (unsigned i=1;i<=io.accesses;++i) {
        Bus b(id); b.failAt=i; auto r=Probe<Bus>(b).run(lease);
        noData(r); assert(b.gone && r.error==R::Io && b.accesses==i);
    }
    for (unsigned i=1;i<=io.held;++i) {
        Bus b(id); b.revokedAt=i; auto r=Probe<Bus>(b).run(lease);
        noData(r); assert(b.gone && r.error==R::Revoked && b.held==i);
    }
    constexpr unsigned flip[]={0x64,0x7c,0x258,0xe18,0xe1c,0x614,0x644,0x48,0x278,0x254,0x260,0x264,
                              0x284,0x288,0x40,0x610,0x640,0x800,0x804,0x80c,0x908,0x26c,0x270};
    for (auto reg:flip) {
        if (id && reg==0x64) continue;
        Bus b(id); b.flip=reg;
        auto r=Probe<Bus>(b).run(lease); noData(r); assert(!b.writes && b.flips && !r.touched);
    }
    for (unsigned k=1;k<=Bus::AllOnes;++k) {
        Bus b(id); b.fault=Bus::Fault(k);
        auto r=Probe<Bus>(b).run(lease);
        if (k==Bus::FullSize || (k==Bus::BadSampling && id>=2)) {
            assert(r.usable()); continue;
        }
        noData(r);
        switch (b.fault) {
        case Bus::StuckTx: case Bus::StuckClock:
            assert(r.error==R::Timeout && r.ownerRequired() && r.cancelled==(!id) && !r.aborted); break;
        case Bus::StuckRx: case Bus::CancelTimeout: case Bus::AbortTimeout:
            assert(r.error==R::Timeout);
            assert(r.cancelled==(!id) && r.aborted==(!id && b.fault!=Bus::StuckRx));
            assert(r.ownerRequired()==(id!=0 || b.fault==Bus::AbortTimeout));
            break;
        case Bus::Busy: case Bus::WrongMux: case Bus::Stale: case Bus::RtlLow:
            assert(!r.touched && !b.writes); break;
        case Bus::Nack: case Bus::Arb: case Bus::FifoError: case Bus::LateNack:
            assert(r.error==R::BusError && r.ownerRequired() && !b.ctrl); break;
        case Bus::NoData: case Bus::NoLast: case Bus::Short: case Bus::Surplus:
            assert(!b.consumed && r.error==R::Invalid && !b.tail); break;
        case Bus::BadChip: case Bus::Unstable: assert(r.error==R::WrongChip && r.retired); break;
        case Bus::Changed: assert(r.error==R::Changed && r.retired); break;
        case Bus::BadSampling: assert(r.error==R::Unconfigured && r.transfers==2); break;
        case Bus::Altered: assert(r.error==R::Config && r.transfers==1); break;
        case Bus::EarlyDone: case Bus::OutOfOrder: assert(b.requests==1 && !b.done); break;
        default: break;
        }
    }
}
int main() {
    for (unsigned id=0;id<5;++id) exercise(id);
    return 0;
}
