// SPDX-License-Identifier: BSD-2-Clause-Patent
// The only direction exercised is a parked device releasing USB-only
// high-speed lanes. A failed operation is never allowed to start xHC.
#include <assert.h>
#include <stdio.h>
#include "nx729j_aux_board.h"
#include "NxPipePark.h"

namespace test {
using namespace nx_pipe;
using namespace nx_pipe::park;
struct Wire : model::Board {
    unsigned reads=0,stores=0,drop=0,applied=0,revoke=0,remove=0,corrupt=0,noRead=0;
    unsigned clockEdge=0;
    bool switched=false,gated=false,wrongGate=false;
    unsigned written[16]{};
    Wire(bool reverse=false,bool independent=false,bool held=true):Board(reverse) {
        word(0x139000)=0;
        word(branch)=1;
        word(0x139030)=0x105;
        word(base)=1;
        word(base+8)=1;
        word(hold)=held?3:0;
        word(pcs)=0x10;
        word(pcs+0x40)=5;
        word(pcs+0x44)=7;
        word(global+0x120)=0x33313130;
        word(global+0x140)=0x4020400a;
        word(global+0x110)=0x102001;
        word(global+0x118)=0x7e800000;
        word(global+0x704)=0xf00000;
        word(global+0x70c)=0xd24a74;
        word(global+0x200)=0x140;
        word(global+0x1a0)=0x3138302a;
        word(global+0x14c)=0x10420086;
        word(scratch)=independent?13:4;
        word(scratch+8)=0x10000000;
        switched=independent;
    }
    bool parkOwned() const {return !revoke || stores<revoke;}
    bool parkLive() {return parkOwned() && (!remove || stores<remove);}
    bool parkRead(unsigned pa,unsigned &v) {
        if (!parkOwned()) return false;
        if (pa>=global && pa<global+0x800) assert(!(word(scratch)&256));
        v=word(pa);
        return ++reads!=noRead;
    }
    bool parkStore(unsigned pa,unsigned before,unsigned after) {
        assert((pa==scratch || parkLive()) && parkOwned() && word(pa)==before);
        assert(permitted(pa,before,after) && stores<16);
        assert(!permitted(pa,before,after^0x80000000u));
        assert(!permitted(pa+1,before,after));
        assert(!permitted(pa,before^0x80000000u,after));
        written[stores++]=pa;
        if (stores==drop) return false;
        if (pa==scratch) {
            assert(!gated && word(branch)==1);
            if (before&256) assert(since-clockEdge>=5);
            clockEdge=since;
            switched=after==13;
        } else if (pa==branch) {
            assert(switched && !gated && word(scratch)==13 && before==1 && !after);
            gated=true;
            if (!wrongGate) after=stopped;
        } else {
            assert(switched && gated && word(branch)==stopped && word(scratch)==13);
            assert(word(0xaf08040)==stopped && word(0xaf08054)==stopped);
        }
        word(pa)=after;
        if (stores==corrupt) word(pa)^=pa==branch?2u:1u;
        return stores!=applied;
    }
};
using Report=nx_pipe::park::Result;
void run(bool reverse,bool independent,bool held) {
    Wire first(reverse,independent,held);
    Report check{};
    const unsigned choice=independent?7:0;
    Park<Wire> inspect(first,check);
    assert(inspect.inspect(choice,reverse) && !check.writes && !first.stores && check.step==Report::Ready);
    assert(!inspect.inspect(choice,reverse));
    const auto &stamp=check.snapshot;
    const unsigned count=independent?7:10;
    Wire w(reverse,independent,held);
    Report live{};
    Park<Wire> arm(w,live);
    assert(!arm.apply(stamp) && arm.inspect(choice,reverse) && arm.apply(stamp) && !arm.apply(stamp));
    assert(!live.dirty && !live.pa && live.step==Report::Isolated && live.writes==count && w.stores==count);
    assert(w.word(branch)==stopped && w.word(scratch)==13 && w.word(mux)==0);
    assert(!w.word(base) && w.word(hold)==15 && w.word(base+4)==1 && w.word(base+8)==1);
    assert(w.word(pcs)==0x11 && w.word(pcs+0x44)==4 && w.word(pcs+0x40)==4);
    assert(w.word(global+0x110)==0x102001 && w.word(scratch+8)==0x10000000 && !w.word(scratch+0x28));
    assert(w.written[count-7]==branch);
    for (unsigned i=0;i<nc;++i) assert(w.written[count-6+i]==changed[i]);
    for (unsigned i=1;i<=first.reads;++i) {
        Wire m(reverse,independent,held);
        Report p{};
        m.noRead=i;
        assert(!Park<Wire>(m,p).inspect(choice,reverse) && !p.writes && !m.stores);
    }
    // A failed read must block even when the selector or the branch has
    // already changed. It may release CLK_DIS, but cannot continue to DP.
    for (unsigned i=first.reads+1;i<=w.reads;++i) {
        Wire m(reverse,independent,held);
        Report p{};
        Park<Wire> candidate(m,p);
        m.noRead=i;
        assert(candidate.inspect(choice,reverse));
        assert(!candidate.apply(stamp) && p.step!=Report::Isolated && p.pa);
        assert(p.dirty==bool(p.writes) && !(m.word(scratch)&256));
    }
    for (unsigned n=1;n<=count;++n) {
        for (unsigned fail=0;fail<5;fail++) {
            Wire m(reverse,independent,held);
            Report p{};
            Park<Wire> candidate(m,p);
            assert(candidate.inspect(choice,reverse));
            if (fail==0) m.drop=n;
            if (fail==1) m.applied=n;
            if (fail==2) m.revoke=n;
            if (fail==3) m.remove=n;
            if (fail==4) m.corrupt=n;
            assert(!candidate.apply(stamp) && p.dirty && p.step!=Report::Isolated);
            if ((fail==0 || fail==1) && !independent && n<=3) assert(!(m.word(scratch)&256));
            if (fail==2) assert(m.stores==n);
            if (fail==3) assert(m.stores==((!independent && n<3)?3:n));
            const auto attempts=m.stores;
            assert(!candidate.apply(stamp) && m.stores==attempts);
        }
    }
    for (unsigned j=0;j<nr+nc+2;++j) {
        Wire m(reverse,independent,held);
        Report p{};
        Park<Wire> candidate(m,p);
        Stamp other=stamp;
        if (j<nr) other.fixed[j]^=1;
        else if (j<nr+nc) other.control[j-nr]^=1;
        else if (j==nr+nc) other.chosen^=7;
        else other.flip^=1;
        assert(candidate.inspect(choice,reverse) && !candidate.apply(other) && !p.writes && !m.stores);
    }
    Wire stalled(reverse,independent,held);
    Report stop{};
    Park<Wire> pending(stalled,stop);
    stalled.wrongGate=true;
    assert(pending.inspect(choice,reverse) && !pending.apply(stamp) && stop.pa==branch &&
           stop.step==Report::Gating && stop.dirty && stalled.word(base)==1);
}
void faults() {
    const unsigned bad[][2]={
        {0x139008,0},{0x15001c,0},{0x112000,1},{0x139044,1},{0x13905c,2},
        {0x13906c,2},{0x139030,0},{0x139068,3},{0x139070,1},{0x139048,2},
        {0x1fd5108,0},{0xaf08058,1},{0xaf08050,1},{0xaf08054,1},{0xaf09000,0},
        {0xae90000,0},{0xae90010,1},{0xae90230,3},{0xae90238,0x200},{0xae90400,1},
        {0xf10b004,1},{0xf15a000,0x201},{0xf15a004,0},{0xf15b004,4},
        {global+0x120,0},{global+0x140,0},{global+0x110,0x1000},{global+0x118,1},
        {global+0x704,0x80000000},{global+0x70c,0x20000},{global+0x40c,8},
        {global+0x200,0x80000000},{global+0x2c0,0x20000},{global+0x14c,0},
        {scratch,0x104},{scratch+8,1<<20},{scratch+0x28,1<<24},
        {base,2},{base,3},{base+4,1},{base+8,0},{base+0x10,3},{hold,12},
        {base+0x2a18,0x7d},{pcs,1},{pcs+0x44,1},{pcs+0x14,64},{pcs+0x40,0}};
    for (const auto &fault:bad) {
        for (unsigned stage=0;stage<2;++stage) {
            Wire m;
            Report p{};
            Park<Wire> candidate(m,p);
            if (stage) assert(candidate.inspect(0,0));
            m.word(fault[0])=fault[1];
            if (stage) assert(!candidate.apply(p.snapshot));
            else assert(!candidate.inspect(0,0));
            assert(!p.writes && !m.stores);
        }
    }
    assert(!permitted(base+0x10,2,3) && !permitted(base+0x2a18,2,0x7d) &&
           !permitted(scratch,4,13) && !permitted(branch,0,1) && !permitted(mux,2,0));
}
} // namespace test
int main() {
    for (unsigned i=0;i<8;++i) test::run(i&1,i&2,i&4);
    test::faults();
    puts("NX729J USB-only release: eight clock/CC/reset profiles, 340 interrupted writes");
}
