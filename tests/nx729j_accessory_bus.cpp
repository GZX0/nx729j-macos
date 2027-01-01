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

struct Bus {
    enum Fault { Normal, Nack, Short, Surplus, StuckTx, StuckRx, CancelTimeout, AbortTimeout,
                 EarlyDone, FifoError, NoLast, NoData, Arb, Unknown, BadChip, Changed,
                 WrongMux, Altered, Busy, BadSampling, FullSize, Unstable, TailError, Rollback,
                 StuckClock, Slow, Stale, LateNack, RtlLow, OutOfOrder, EndLow, AllOnes };
    unsigned id,allOnesAt=0;
    Fault fault=Normal;
    explicit Bus(unsigned device):id(device) {}
    unsigned accesses=0,held=0,revokedAt=0,failAt=0,flip=0,flips=0,done=0,writes=0,fences=0;
    unsigned len=0,rxLen=0,wm=0,ctrl=0,cmd=0,status=0,flags=0,rx=0,rxStatus=0;
    unsigned requests=0,activeRead=0,activeWrite=0,tail=0,waits=0,now=0;
    bool gone=false,consumed=false,needHold=false;
    bool holds(uint64_t key,Target t) {
        assert(key==17 && unsigned(t)==id && !gone);
        if (++held==revokedAt) { gone=true; return false; }
        return true;
    }
    void fence(){ assert(!gone); ++fences; }
    bool access() {
        assert(!gone);
        if (++accesses==failAt) { gone=true; return false; }
        return true;
    }
    uint64_t nowUs() { return fault==Rollback && now>5?1:now; }
    void waitUs(unsigned n) {
        assert(!gone && n==5 && ++waits<5000);
        if (fault!=StuckClock) now+=fault==Slow?30000:n;
    }
    unsigned address() const {
        return id==4?(done==1 || done==2?0x35:0x34):id==0?0x12:id==1?0x13:0x5a;
    }
    unsigned tx() const {
        if (id<2) {
            // Data lanes in the CPU word, in order 0xff00, 0x1a00, ...
            constexpr unsigned index[]={0xff,0x1a,0x181a,0x801a,0x841a,0x181a,0x1a,0xff};
            assert(done<8); return index[done];
        }
        if (id==4) return 3;
        return done==0 || done==3 ? 0x57 : 0x3f;
    }
    unsigned receiveBytes() const {
        return id<2 ? 4 : id==4 || done==0 || done==3 ? 2 : 1;
    }
    unsigned payload() const {
        if (fault==AllOnes || allOnesAt==done+1) return ~0u;
        if (id<2) {
            constexpr unsigned reply[]={0x05622220,0x01010000,0x01010000,0x000c0000,
                                        0x00f8ffff,0x01010000,0x01010000,0x05622220};
            if (fault==BadChip && !done) return 0x001f0020;
            if (fault==Changed && done==5) return 0;
            if (fault==BadSampling && done==1) return 0;
            if (fault==Unstable && done==7) return 0x03622220;
            return reply[done];
        }
        if (id==4) {
            if (fault==Changed && done==2) return 0x7433;
            if (fault==BadChip && done==1) return 0x7311;
            if (fault==Unstable && done==3) return 0x7374;
            return address()==0x34?0x741a:0x742b;
        }
        if (done==0 || done==3) return (fault==BadChip || (fault==Unstable && done==3))?0x9270:0x7092;
        return fault==Changed && done==2 ? 3 : 2;
    }

    bool read(unsigned off,unsigned &v) {
        if (!access()) return false;
        assert(!id || (off!=0x64 && off!=0xe24 && off!=0xe28));
        switch (off) {
        case 0x68: v=0x312; break;
        case 0x64: case 0xe18: case 0xe1c: case 0x614: case 0x644:
        case 0x254: case 0x640: case 0x800: v=0; break;
        case 0x258: v=fault==WrongMux?1:0; break;
        case 0xe24: case 0xe28: v=0x20100000; break;
        case 0x48: v=0x21; break;
        case 0x278: v=(fault==Altered && done?0x302412:0x702818); break;
        case 0x260: case 0x284: v=0x7f8fe; break;
        case 0x264: case 0x288: v=0xffefe; break;
        case 0x40: v=fault==Busy?0x1000:status; break;
        case 0x610:
            if (fault==LateNack && consumed) flags|=0x200;
            v=flags; break;
        case 0x600: v=cmd; break;
        case 0x804: v=fault==Stale?0x80000001:rxStatus; break;
        case 0x80c: v=wm; break;
        case 0x908: v=fault==RtlLow || (fault==EndLow && consumed)?1:3; break;
        case 0x26c: v=len; break;
        case 0x270: v=rxLen; break;
        case 0x780:
            assert(!consumed && activeRead && rxStatus && !status && (flags&1));
            v=rx; rxStatus=fault==TailError?1:0; consumed=true; ++tail;
            break;
        default: assert(false);
        }
        if (off==flip && flip) { v^=1u; ++flips; }
        return true;
    }
    bool write(unsigned off,unsigned data) {
        if (!access()) return false;
        ++writes;
        switch (off) {
        case 0x26c:
            if (!data) { assert(!flags && !status && !wm && !rxStatus); len=0; break; }
            assert(!len && !rxLen && !status && !flags && !rxStatus && !wm && !needHold);
            assert(data==(id<2?2u:1u)); len=data; break;
        case 0x270:
            if (!data) {
                assert(!flags && !status && !wm && !rxStatus && !len);
                if (consumed) ++done;
                consumed=false; activeRead=0; rxLen=0; break;
            }
            assert(data==receiveBytes() && needHold && len && !rxLen && !flags && !status);
            rxLen=data; break;
        case 0x600:
            assert(!flags && !wm && !status && len && !rxStatus && !ctrl);
            cmd=data; ++requests;
            if (!rxLen) {
                assert(data==(0x08000004u|(address()<<9)) && !needHold);
                status=1; activeWrite=1;
            } else {
                assert(data==(0x10000000u|(address()<<9)) && needHold);
                needHold=false; activeRead=1;
                if (fault==StuckRx || fault==CancelTimeout || fault==AbortTimeout) { status=1; break; }
                flags=0x08000001;
                rx=payload();
                rxStatus=0x80000001 | ((rxLen==4 && fault!=FullSize?0:rxLen)<<28);
                if (fault==Surplus) ++rxStatus;
                if (fault==Short) rxStatus=0x80000001|((rxLen==1?2:rxLen-1)<<28);
                if (fault==NoLast) rxStatus&=0x7fffffff;
                if (fault==NoData) rxStatus=0;
                if (fault==FifoError) flags|=1u<<24;
                if (fault==Unknown) flags|=1u<<31;
            }
            break;
        case 0x80c:
            if (data==1) {
                assert(activeWrite && !wm && !flags);
                if (fault!=StuckTx && fault!=StuckClock) flags=1u<<30;
                if (fault==EarlyDone) flags|=1;
                if (fault==OutOfOrder) flags|=1u<<21;
            } else assert(!data);
            wm=data; break;
        case 0x700:
            assert(activeWrite && wm && data==tx() && flags==(1u<<30));
            flags|=1; status=0; activeWrite=0; needHold=true;
            if (fault==Nack) flags|=0x200;
            if (fault==Arb) flags|=0x800;
            break;
        case 0x618:
            assert(data && (flags&data)==data && data!=~0u && !wm);
            flags&=~data; break;
        case 0x604:
            assert(!id && status && !flags && (data==4 || (data==2 && ctrl==4)));
            ctrl=data;
            if (fault!=AbortTimeout && (data==2 || fault!=CancelTimeout)) {
                flags=data==4?16:32;
                status=0;
            }
            break;
        default: assert(false);
        }
        return true;
    }
};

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
    constexpr unsigned flip[]={0x64,0x258,0xe18,0xe1c,0x614,0x644,0x48,0x278,0x254,0x260,0x264,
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
