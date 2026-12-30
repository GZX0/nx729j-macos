// SPDX-License-Identifier: BSD-2-Clause-Patent
// Memory-backed UART14, not a transport to a phone. The fixture recognizes
// exactly one H4 operation. No path to power controls, clocks or SMMU.
#include "NxBtFifo.h"

namespace fifo_test {
using nx_bt::VersionProbe;
using Lease=nx_bt::VersionLease;
using R=nx_bt::VersionResult;
Lease allowed() {
    Lease g{};
    g.generation=977; g.base=0x898000; g.wrapperVersion=0x300a0000; g.interrupt=493;
    g.fifoExclusive=g.irqReservedMasked=g.dmaDetached=g.radioReady=true;
    g.pinsHeld=g.clockHeld=g.wlanHeld=true;
    for (unsigned i=0;i<4;++i) g.pins[i]=uartPinConfig(76+i,true);
    g.pins[4]=0x3c0;
    g.clock.state=nx_bt::UartClock::Stable;
    g.clock.votes=0x40f; g.clock.cfg=0x2601; g.clock.source=7372800; g.clock.pllVote=true;
    assert(g.valid());
    return g;
}

struct Port {
    uint32_t words[0xe30/4]{};
    uint8_t bytes[24]={4,14,18,1,0,0xfc,0,0x19,12, 0x19,0,0,0, 0x34,0x12,0,2, 0,2,0x17,0x40};
    unsigned incoming=21, cut=0, available=0, offset=0;
    unsigned checks=0, accesses=0, writes=0, holdsUntil=0, fail=0, fences=0, ticks=0;
    unsigned commands=0, chunks=0, txSent=0, mStop=0, sStop=0;
    bool revoked=false, broken=false, txStuck=false, busyCancel=false, noS=false, noM=false;
    bool stale=false, backwards=false, doubleStop=false, skipReceipt=false;
    uint32_t injectS=0, injectM=0, overrideCount=0;
    uint64_t us=1;
    uint32_t &reg(unsigned n) { assert(!(n&3) && n<sizeof words); return words[n/4]; }
    Port() {
        reg(0x68)=0x220;
        reg(0x48)=reg(0x4c)=0x41;
        reg(0xe24)=reg(0xe28)=(32<<24)|(16<<16);
        reg(0x260)=reg(0x284)=0x4380e;
        reg(0x264)=reg(0x288)=0xc3e0e;
        reg(0x268)=reg(0x28c)=8;
        reg(0x294)=160;
        reg(0x810)=2;
        reg(0x814)=14;
        reg(0x908)=1;
    }
    bool holds(uint64_t key) {
        assert(!revoked && !broken && key==977);
        ++checks;
        revoked=holdsUntil && checks>=holdsUntil;
        return !revoked;
    }
    void fence() { assert(!broken && !revoked); ++fences; }
    uint64_t nowUs() const { return us; }
    bool access() {
        assert(!revoked && !broken);
        broken=++accesses==fail;
        return !broken;
    }
    bool read(unsigned r,uint32_t &out) {
        if (!access()) return false;
        assert(r==0x40 || r==0x48 || r==0x4c || r==0x64 || r==0x68 || r==0x7c ||
               r==0x22c || (r>=0x254 && r<=0x270) || (r>=0x280 && r<=0x28c) ||
               r==0x294 || r==0x2a4 || r==0x2a8 || r==0x2ac ||
               r==0x610 || r==0x614 || r==0x640 || r==0x644 || r==0x780 ||
               r==0x800 || r==0x804 || r==0x810 || r==0x814 || r==0x908 ||
               r==0xe18 || r==0xe1c || r==0xe24 || r==0xe28);
        out=reg(r);
        if (r==0x780) {
            assert(available>offset && available<=sizeof bytes);
            out=0;
            for (unsigned i=0;i<4 && offset<available;++i) out|=uint32_t(bytes[offset++])<<(8*i);
            if (offset==available) reg(0x804)=0;
        }
        return true;
    }
    bool write(unsigned r,uint32_t v) {
        if (!access()) return false;
        ++writes;
        switch (r) {
        case 0x630:
            assert(!commands++ && !reg(0x40) && v==0x08000000 && !txSent);
            if (!noS) reg(0x40)=4096;
            break;
        case 0x270:
            assert((v==5 && !reg(r) && reg(0x40)==4096) ||
                   (!v && reg(r)==5 && !reg(0x40) && sStop==1));
            reg(r)=v; break;
        case 0x600:
            assert(v==0x08000000 && reg(0x270)==5 && reg(0x40)==4096 && !txSent);
            if (!noM) reg(0x40)|=1;
            break;
        case 0x700:
            assert(reg(0x40)==4097 && reg(0x270)==5 && txSent<2);
            assert(v==(txSent?0x19u:0x01fc0001u));
            if (++txSent==2 && !txStuck) {
                reg(0x40)=4096;
                reg(0x610)=1|injectM;
                reg(0x640)=injectS;
            }
            break;
        case 0x604:
            assert(!mStop++ && v==4 && (reg(0x40)&1));
            reg(0x40)&=~1u; reg(0x610)|=16; break;
        case 0x634:
            assert(!sStop++ && v==4 && (reg(0x40)&4096));
            if (!busyCancel) reg(0x40)&=~4096u;
            if (!skipReceipt) reg(0x640)|=16u;
            if (doubleStop) reg(0x804)=1;
            break;
        case 0x648: case 0x618:
            assert(v && (v&reg(r-8))==v && !(v&~(r==0x648?0x0c000010u:0x4c000011u)));
            reg(r-8)&=~v;
            if (r==0x648 && !reg(0x640)) reg(0x610)&=~0x80000000u;
            break;
        default: assert(false);
        }
        return true;
    }
    void waitOneMs() {
        assert(!revoked && !broken && ++ticks<=265);
        if (!stale) us+=1000;
        if (backwards && ticks==3) us=0;
        if (txSent!=2 || txStuck || sStop || available>offset || incoming==offset) return;
        if (overrideCount) { reg(0x804)=overrideCount; return; }
        const unsigned n=(!chunks && cut)?cut:incoming-offset;
        assert(n && n+offset<=sizeof bytes);
        ++chunks;
        available=offset+n;
        // No LAST on an intermediate complete word. Full final words
        // may use either zero or four for the last byte count.
        const bool tail=available==incoming || n%4;
        const unsigned last=n%4?n%4:tail && cut%2?4:0;
        reg(0x804)=((n+3)/4)|(tail?0x80000000u:0)|(last<<28);
        reg(0x640)|=1u<<(tail?27:26);
        reg(0x610)|=0x80000000u;
    }
};
R trial(Port &p,Lease g=allowed()) {
    VersionProbe<Port> run(p);
    const unsigned before=opens; // no reads of patch or board data
    const auto r=run.run(g);
    assert(opens==before && p.commands<=1 && p.txSent<=2 && p.sStop<=1 && p.mStop<=1);
    const unsigned count=p.accesses;
    assert(run.run(g).error==r.error && p.accesses==count);
    if (!r.matched()) assert(!r.version.soc && !r.version.rom && !r.version.product && !r.version.patch);
    if (r.retired) {
        assert(!p.reg(0x40) && !p.reg(0x610) && !p.reg(0x640) && !p.reg(0x800) &&
               !p.reg(0x804) && !p.reg(0x270) && p.sStop==1);
    }
    return r;
}
void rejected() {
    for (unsigned j=0;j<28;++j) {
        Port p;
        auto g=allowed();
        switch (j) {
        case 0: g.generation=0; break;
        case 1: g.base=0x880000; break;
        case 2: g.interrupt=461; break;
        case 3: g.wrapperVersion=0x2004ffff; break;
        case 4: g.wrapperVersion=0xffffffff; break;
        case 5: g.fifoExclusive=false; break;
        case 6: g.irqReservedMasked=false; break;
        case 7: g.dmaDetached=false; break;
        case 8: g.pinsHeld=false; break;
        case 9: g.radioReady=false; break;
        case 10: g.wlanHeld=false; break;
        case 11: g.clockHeld=false; break;
        case 12: g.clock.pllVote=false; break;
        case 13: g.clock.source=51200000; break;
        case 14: g.clock.updating=true; break;
        case 15: g.clock.dfs=true; break;
        case 16: g.clock.state=nx_bt::UartClock::Changed; break;
        case 17: g.clock.off=0x400; break;
        case 18: g.clock.votes&=~2u; break;
        case 19: g.pins[0]=0x804; break;
        case 20: g.pins[2]=7|0x1000; break;
        case 26: g.clock.cfg=1; break;
        case 27: g.clock.cfg=1; g.clock.source=19200000; break;
        default: g.pins[j-21]^=1; break;
        }
        assert(trial(p,g).error==R::Denied && !p.accesses && !p.checks && !p.writes);
    }
    const unsigned dirty[]={0x40,0x48,0x4c,0x64,0x68,0x7c,0x22c,0x254,0x258,0x25c,
        0x260,0x264,0x268,0x26c,0x270,0x280,0x284,0x288,0x28c,0x294,0x2a4,0x2a8,0x2ac,
        0x610,0x614,0x640,0x644,0x800,0x804,0x810,0x814,0x908,0xe18,0xe1c,0xe24,0xe28};
    for (unsigned reg:dirty) for (unsigned n=0;n<2;++n) {
        Port p;
        p.reg(reg)=n?UINT32_MAX:p.reg(reg)^(reg==0x68?256u:reg>=0xe24?1u<<24:1u);
        auto r=trial(p);
        assert(r.error && !r.changed && !r.needsOwner() && !p.writes);
    }
    Port cts; cts.reg(0x908)=3;
    assert(trial(cts).error==R::Busy && !cts.writes);
    for (unsigned i=0;i<2;++i) {
        Port p; p.reg(i?0xe28:0xe24)=32u<<24|((i?7u:1u)<<16);
        assert(trial(p).error==R::Unsupported && !p.writes);
    }
}
void replyTests() {
    for (unsigned cut=0;cut<=20;++cut) {
        Port p;
        p.cut=cut;
        auto g=allowed();
        if (cut&1) g.wrapperVersion=0x20050000;
        if (cut&2) for (auto &v:g.pins) v|=0x1800;
        if (cut==20) {
            p.reg(0xe28)=p.reg(0xe24)=32u<<24|64u<<16;
            p.reg(0x814)=62;
        }
        const auto r=trial(p,g);
        assert(r.matched() && !r.needsOwner() && r.version.product==25 &&
               r.version.soc==0x40170200 && r.version.rom==512 && r.version.patch==0x1234);
        assert(p.txSent==2 && p.offset==21 && p.chunks==(cut?2u:1u) && !p.mStop && p.ticks<10);
    }
    for (unsigned i=0;i<21;++i) {
        Port p;
        p.bytes[i]^=1;
        auto r=trial(p);
        assert(r.retired && !r.needsOwner());
        // A changed ROM patch level and reserved byte do not determine
        // the SoC family. All fields from the identity tuple do.
        if (i==8 || i==13 || i==14) assert(r.matched());
        else if (i<8) assert(r.error==R::BadReply);
        else assert(r.error==R::UnknownChip);
    }
    for (unsigned n=0;n<=24;++n) {
        if (n==21) continue;
        Port p;
        p.incoming=n;
        auto r=trial(p);
        if (n<21) assert(r.error==R::Timeout && r.retired && p.offset==n);
        else assert(r.needsOwner() && !p.offset); // no speculative tail reads
    }
    const unsigned badCounts[]={0xf0000001,0x90000000,0x20000001,0x80000011,0x02000001};
    for (auto v:badCounts) {
        Port p; p.overrideCount=v;
        auto r=trial(p);
        assert(r.needsOwner() && !p.offset && p.sStop==1);
    }
}
void lifecycle() {
    Port ok;
    assert(trial(ok).matched());
    for (unsigned i=1;i<=ok.checks;++i) {
        Port p; p.holdsUntil=i;
        auto r=trial(p);
        assert(r.error==R::Revoked && !r.retired && p.revoked);
    }
    for (unsigned i=1;i<=ok.accesses;++i) {
        Port p; p.fail=i;
        auto r=trial(p);
        assert(r.error==R::Bus && !r.retired && p.broken);
    }
    for (unsigned f=0;f<15;++f) {
        Port p;
        if (f==0) p.txStuck=true;
        if (f==1) p.noS=true;
        if (f==2) p.noM=true;
        if (f==3) p.busyCancel=true;
        if (f==4) p.skipReceipt=true;
        if (f==5) p.doubleStop=true;
        if (f==6) p.backwards=true;
        if (f==7) p.stale=p.txStuck=true;
        if (f==8) p.injectS=1u<<11;
        if (f==9) p.injectM=1u<<29;
        if (f==10) p.injectM=2;
        if (f==11) p.injectS=1u<<24;
        if (f==12) p.injectM=1u<<5;
        if (f==13) p.injectS=1u<<5;
        if (f==14) p.injectS=1u<<9;
        auto r=trial(p);
        assert(!r.matched() && r.changed);
        if (f==0 || f==7) assert(r.error==R::Timeout && r.retired && p.mStop && p.sStop);
        else assert(r.needsOwner() && r.error==R::Unresolved);
        if (f>=8) assert(!p.offset && p.sStop && (p.reg(0x640)&p.injectS)==p.injectS &&
                         (p.reg(0x610)&p.injectM)==p.injectM);
    }
}
} // namespace fifo_test
static void fifoTests() {
    fifo_test::rejected();
    fifo_test::replyTests();
    fifo_test::lifecycle();
}
