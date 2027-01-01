// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "nx729j_aux_board.h"
using namespace model;
using namespace nx_dp_aux;
int main() {
    Report r{};
    Scratch data{};
    for (unsigned i=0;i<16;++i) {
        const bool rev=i&1;
        Board hw(rev,i&2,i&4,i&8);
        Board prior=hw;
        assert(Probe<Board>(hw,r).run(target(rev),1,true,{},data));
        const auto snapshot=r.before;
        assert(!r.writes && !hw.writes && r.stage==Report::Qualified);
        assert(Probe<Board>(hw,r).run(target(rev),2,false,snapshot,data));
        assert(r.stage==Report::Complete && r.sink.edid==256 && r.sink.width==1920 &&
               r.writes==hw.writes && r.restored && !r.dirty && hw.equals(prior));
    }
    Board hw(true,true);
    assert(Probe<Board>(hw,r).run(target(true),1,true,{},data));
    const auto prior=r.before;
    Board good=hw;
    assert(Probe<Board>(good,r).run(target(true),2,false,prior,data));
    assert(good.writes>500);
    for (unsigned cut=1;cut<=good.writes;++cut) {
        for (unsigned fn=0;fn<2;++fn) {
            Board b=hw;
            if (fn) b.dropped=cut; else b.lost=cut;
            assert(!Probe<Board>(b,r).run(target(true),2,false,prior,data));
            assert(!r.sink.edid && !r.sink.modes && !r.sink.width && !r.sink.rate);
            if (!fn) assert(b.writes==cut && r.dirty);
        }
    }
    for (unsigned check=1;check<=good.n;++check) {
        Board b=hw;
        b.stale=check;
        assert(!Probe<Board>(b,r).run(target(true),2,false,prior,data));
        assert(!r.sink.edid && !r.sink.width && (!r.writes || r.dirty || b.equals(hw)));
    }
    const unsigned off[]={0x139000,cc+0x9000,cc+0x80a4,0x139008,0x15001c,0x1fd5108,0x1fd5118,0x139060,
        0x139064,0x139068,cc+0x8040,cc+0x8044,cc+0x8048,cc+0x804c,cc+0x8050,cc+0x8054,
        qmp+4,qmp+0x1c,qmp+0x1c00,dp,enable+4,tlmm+11*4096+4};
    const unsigned on[]={cc+0x8000,0x150000,0x150008,cc+0x81bc,qmp+0x1c44,
                         qmp,qmp+0xc,dp+0x10,dp+0x14,dp+0x400,aux+0x30};
    auto reject=[&](Board &b) {
        assert(!Probe<Board>(b,r).run(target(true),2,false,prior,data) && !b.writes);
    };
    for (const auto p:off) {Board b=hw; b.word(p)=0;reject(b);}
    for (const auto p:on) {Board b=hw; b.word(p)=1;reject(b);}
    for (unsigned fault=0;fault<6;++fault) {
        Board b=hw;
        if (!fault) b.frozen=true;
        if (fault==1) b.mismatch=true;
        if (fault==2) b.word(phy+0x10)=1;
        if (fault==3) b.word(phy+0x18)=0x67;
        if (fault==4) b.wire.fault=AuxWire::Nack;
        if (fault==5) b.wire.fault=AuxWire::Changed;
        assert(!Probe<Board>(b,r).run(target(true),2,false,prior,data));
        assert(!r.sink.edid && !r.sink.width && (fault>=4 || !b.wire.commands));
        if (fault>=4) assert(b.equals(hw) && r.restored);
    }
    auto t=target(true);
    for (unsigned f=0;f<5;++f) {
        auto a=t;
        if (!f) a.hpd=false;
        if (f==1) a.irq=true;
        if (f==2) a.lanes=2;
        if (f==3) a.event=0;
        if (f==4) a.generation=0;
        assert(!Probe<Board>(hw,r).run(a,2,false,prior,data) && !hw.writes);
    }
}
