// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <string.h>
#include "NxFanFeedback.h"

namespace {
using namespace nx_fan;
using C=Controller;

struct Rail {
    C::Supply state=C::Supply::Dedicated3312;
    bool request=true,release=true,confirmed=true,on=false;
    unsigned takes=0,drops=0,wait=0;
    unsigned polls=0,lose=0,powerChecks=0,cut=0;
    C::Supply line() {
        if (++polls==lose) state=C::Supply::Shared;
        return state;
    }
    bool at(unsigned uv) {
        assert(uv==3312000 && wait==10);
        if (++powerChecks==cut) confirmed=false;
        return confirmed && on;
    }
    bool take(unsigned uv) {
        assert(uv==3312000 && !on && state==C::Supply::Dedicated3312);
        ++takes;
        wait=0;
        return on=request;
    }
    void waitMs(unsigned ms) {
        assert(!wait && ms==10 && on);
        wait=ms;
    }
    bool drop() {
        assert(on);
        ++drops;
        if(release) on=false;
        return release;
    }
};
struct Registers {
    uint8_t r[256]{};
    unsigned ops=0,writes=0,fail=0,checks=0,revoke=0,drop=0;
    unsigned changedDuringWait=0;
    unsigned seq[128]{};
    bool dead=false;
    Rail &rail;
    Registers(Rail &power,unsigned subtype=12):rail(power) {
        r[4]=0x13; r[5]=uint8_t(subtype); r[0x46]=0x24;
    }
    bool current() {
        assert(!dead);
        dead=(++checks==revoke);
        return !dead;
    }
    bool accessible() {
        assert(!dead);
        dead=(++ops==fail);
        return !dead;
    }
    bool read(unsigned reg,uint8_t &v) {
        assert(reg==4 || reg==5 || (reg>=0x41 && reg<=0x46));
        if (!accessible()) return false;
        if (changedDuringWait && rail.wait && rail.on) {
            r[changedDuringWait]^=1;
            changedDuringWait=0;
        }
        v=r[reg];
        return true;
    }
    bool write(unsigned reg,uint8_t v) {
        assert(rail.state==C::Supply::Dedicated3312 && (!rail.on || rail.confirmed));
        assert(reg==0x41 || reg==0x42 || reg==0x43 || reg==0x46 || reg==0x47);
        assert(reg!=0x47 || v==1);
        assert(rail.wait==10 && (rail.on || reg==0x46 || reg==0x47 ||
                               (reg==0x43 && !(r[0x46]&0x80) && v==0x20)));
        if (!accessible()) return false;
        seq[writes++]=reg;
        if (writes!=drop) r[reg]=v;
        return true;
    }
    bool pair(unsigned reg,uint16_t val) {
        assert(rail.state==C::Supply::Dedicated3312 && rail.confirmed);
        assert(rail.wait==10 && rail.on && reg==0x44 && val<=1023);
        if (!accessible()) return false;
        seq[writes++]=reg;
        if (writes!=drop) {r[reg]=uint8_t(val); r[reg+1]=uint8_t(val>>8);}
        return true;
    }
};

// Recompute the best supported period independently from the programmed
// constants. Linux orders equal candidates by pre-divisor before exponent.
void periods(unsigned kind) {
    unsigned best=0,idx=0,pre=0,maximum=0;
    uint64_t speed=0,scale=0;
    constexpr unsigned hz[]={0,1024,32768,19200000,76800000},div[]={1,3,5,6};
    const bool high=kind==0x130c;
    for(unsigned i=0;i<(high?8u:2u);++i) for(unsigned c=1;c<=(high?4u:3u);++c)
    for(unsigned j=0;j<4;++j) for(unsigned e=0;e<8;++e) {
        unsigned limit=(1u<<(high ? i+8 : (i?9:6)))-1;
        uint64_t d=1000000000ull*div[j]*(1u<<e);
        uint64_t t=(d*limit+hz[c]-1)/hz[c];
        if(t>40000 || t<=best) continue;
        best=unsigned(t); idx=(i<<(high?4:2))|c; pre=(j<<5)|e; speed=hz[c];scale=d;maximum=limit;
    }
    for(unsigned l=0;l<=5;++l) {
        auto p=program(kind,l);
        assert(p && p.periodNs==best && p.clock==idx && p.divider==pre);
        uint64_t value=(speed*8000*l)/scale;
        if (value>maximum) value=maximum;
        assert(p.ticks==value);
        Lpg read{};read.kind=kind;
        assert(read.timing(idx,pre,unsigned(value)) && read.periodNs==p.periodNs && read.match==int(l));
        assert(!read.timing(idx,pre,maximum+1) && read.match==-1 && !read.periodNs);
        read.state=Lpg::Ok;
        read.control={true,0x1eb,0x46,0xa4,0xa4};
        assert(read.timing(idx,pre,unsigned(value)));
        Snapshot s=decode(0x801,0,0x801);
        char text[512]{},match[24]{};
        snprintf(match,sizeof match,"timer_match=%u",l);
        assert(s.report(text,sizeof text,{},read)>0 && strstr(text,match) && strstr(text,"rpm=na"));
    }
    assert(!program(kind,6));
}

void transitions(unsigned sub) {
    Rail p; Registers io(p,sub); C c{};
    assert(c.apply(0,io,p)==C::Off && !io.ops && !p.takes);
    for(unsigned i=1;i<=5;++i) {
        assert(c.apply(i,io,p)==C::Set && c.grade==i && c.powered && p.on);
        assert(p.wait==10 && p.takes==1 && p.drops==0 && io.r[0x46]==0xa4);
        const auto t=program(0x1300|sub,i);
        assert(io.r[0x41]==t.clock && io.r[0x42]==t.divider &&
               unsigned(io.r[0x44]+(io.r[0x45]<<8))==t.ticks);
        unsigned n=io.writes;
        assert(c.apply(i,io,p)==C::Set && io.writes==n);
        assert(io.seq[n-4]==0x46 && io.seq[n-3]==0x44 && io.seq[n-2]==0x47 && io.seq[n-1]==0x43);
    }
    assert(c.apply(6,io,p)==C::Unsupported && c.grade==5 && p.on);
    assert(c.apply(0,io,p)==C::Off && !c.powered && p.drops==1 && !p.on && io.r[0x46]==0x24);
    assert(c.apply(1,io,p)==C::Set && p.takes==2 && p.on);
    io.r[0x44]^=1;
    assert(c.apply(3,io,p)==C::Verify && !p.on && c.retired);
}
void idleStates(unsigned sub) {
    // The real 9def95e snapshot was subtype 0x0b with enable=00.
    // Test the four accepted idle controls and both idle type settings
    // with a separate synthetic dedicated rail. No route is claimed.
    constexpr unsigned idle[]={0,4,0x20,0x24};
    for (auto en:idle) for (unsigned mode=0;mode<=0x20;mode+=0x20) {
        Rail p; Registers io(p,sub); C c{};
        io.r[0x46]=uint8_t(en);
        io.r[0x43]=uint8_t(mode);
        assert(c.apply(2,io,p)==C::Set);
        assert(io.r[0x46]==0xa4 && io.r[0x43]==0 && p.takes==1);
        assert(c.apply(5,io,p)==C::Set);
        assert(io.r[0x46]==0xa4 && io.r[0x43]==0 && p.takes==1);
        assert(c.apply(0,io,p)==C::Off);
        assert(io.r[0x46]==en && io.r[0x43]==mode && p.drops==1 && !p.on);
    }
    constexpr unsigned changed[]={4,5,0x43,0x46};
    for (auto reg:changed) {
        Rail p; Registers io(p,sub); C c{};
        io.changedDuringWait=reg;
        assert(c.apply(1,io,p)==C::Changed);
        assert(!io.writes && c.retired && p.takes==1 && p.drops==1 && !p.on);
    }
    Rail p; Registers io(p,sub); C c{};
    io.r[0x46]=0;
    io.drop=1; // Acknowledged but lost glitch-control write
    assert(c.apply(4,io,p)==C::Verify && c.retired && !p.on);
    assert(io.writes==1 && io.r[0x46]==0 && p.drops==1);
    Rail q; Registers lost(q,sub); C stop{};
    lost.r[0x43]=0x20;
    assert(stop.apply(3,lost,q)==C::Set);
    lost.drop=lost.writes+3; // Acknowledged but lost type restore
    assert(stop.apply(0,lost,q)==C::Verify && stop.retired && !q.on);
    assert(q.drops==1 && lost.r[0x46]==0x24 && lost.r[0x43]==0);
}
void faults() {
    Rail rp; Registers ref(rp); C ok{};
    assert(ok.apply(3,ref,rp)==C::Set);
    assert(ok.apply(5,ref,rp)==C::Set);
    assert(ok.apply(0,ref,rp)==C::Off);
    for(unsigned type=0;type<2;++type) for(unsigned i=1;i<=(type?rp.polls:rp.powerChecks);++i) {
        Rail p; Registers io(p); C c{};
        (type?p.lose:p.cut)=i;
        auto r=c.apply(3,io,p);
        if (r==C::Set) r=c.apply(5,io,p);
        if (r==C::Set) r=c.apply(0,io,p);
        assert(r!=C::Set && r!=C::Off && !p.on && p.takes==p.drops);
        assert(!c.powered && (c.retired || !p.takes));
    }
    for(unsigned type=0;type<2;++type) for(unsigned i=1;i<=(type?ref.ops:ref.checks);++i) {
        Rail p; Registers io(p); C c{};
        (type?io.fail:io.revoke)=i;
        auto r=c.apply(3,io,p);
        if (r==C::Set) r=c.apply(5,io,p);
        if (r==C::Set) r=c.apply(0,io,p);
        assert(r!=C::Set && r!=C::Off && io.dead && !p.on && p.takes==p.drops);
        if (c.retired) assert(c.apply(1,io,p)==C::Retired);
    }
    for(unsigned s=0;s<256;++s) {
        if(s==11 || s==12) continue;
        Rail p; Registers io(p,s); C c{};
        assert(c.apply(1,io,p)==C::Unsupported && !io.writes && !p.takes);
    }
    for(unsigned state=0;state<2;++state) {
        Rail p; Registers io(p); C c{};
        p.state=C::Supply(state);
        assert(c.apply(1,io,p)==C::Rail && !io.ops && !io.writes && !p.takes);
    }
    for(unsigned i=0;i<256;++i) {
        if(!(i&~0x24)) continue;
        Rail p; Registers io(p); C c{};
        io.r[0x46]=uint8_t(i);
        assert(c.apply(1,io,p)==C::Busy && !io.writes && !p.takes);
    }
    for(unsigned i=0;i<5;++i) {
        Rail p; Registers io(p); C c{};
        if(i==0) p.request=false;
        if(i==1) p.confirmed=false;
        if(i==2) io.drop=2;
        if(i==3) io.drop=3;
        if(i==4) io.drop=5;
        assert(c.apply(3,io,p)==(i<2 ? C::Rail : C::Verify) && !p.on && c.retired);
    }
    Rail p; Registers io(p); C c{};
    assert(c.apply(3,io,p)==C::Set);
    p.release=false;
    assert(c.apply(0,io,p)==C::Rail && c.retired && p.on && c.powered && io.writes==8);
}
}
static void thermal() {
    using nx_fan::Curve;
    const int trips[] = {480,580,680,780,850};
    for (int t=-400;t<=1500;++t) {
        const auto range=Curve::preview(t);
        assert(range.low>=0 && range.high<=5 && range.high-range.low>=0 && range.high-range.low<=1);
        for (int initial=0;initial<=5;++initial) {
            int expect=0;
            for (int i=0;i<5;++i) expect+=t>=trips[i]-(i<initial ? 30 : 0);
            const int next=Curve::next(t,initial);
            assert(next==expect && next>=range.low && next<=range.high);
            assert(Curve::next(t,next)==next);
        }
    }
    for(int i=0;i<5;++i) {
        const int t=trips[i];
        assert(Curve::next(t,i)==i+1 && Curve::next(t-1,i)==i);
        assert(Curve::next(t-30,i+1)==i+1 && Curve::next(t-31,i+1)==i);
    }
    assert(Curve::next(-401,1)<0 && Curve::next(1501,1)<0 && Curve::next(INT32_MIN,1)<0);
    assert(Curve::next(480,6)<0 && Curve::next(480,-1)<0);
}
static void feedback(unsigned ppr,uint32_t cfg) {
    using F=Cooling;
    const Counter a{9,1000,42,cfg,true};
    Counter b=a; b.timeUs+=500000; b.edges+=100*ppr;
    Counter c=b; c.timeUs+=750000; c.edges+=200*ppr;
    Reference x{{a,b},11998,12002},y{{b,c},15998,16002};
    constexpr unsigned limit=24000;
    const auto spec=Calibration::confirm(x,y,limit);
    assert(spec.pulses()==ppr && spec.matches(c));
    TachWindow partial{true,cfg,ppr-1,500000,ppr,120*(ppr-1)/ppr};
    assert(partial.withinLimit(cfg) && partial.rpm(cfg)<0);
    --partial.maxRpm;
    assert(!partial.withinLimit(cfg) && partial.rpm(cfg)<0);
    assert(!spec.matches(a) && !spec.matches(b));
    assert(!x.sample.raw().calibratedPpr && x.sample.raw().rpm(cfg)==-1);
    assert(!Calibration::confirm(x,x,limit).pulses());
    assert(!Calibration::confirm(y,x,limit).pulses());
    assert(!Calibration::confirm(x,y,15999).pulses());
    assert(!Calibration::confirm(x,y,~0u).pulses());
    for (unsigned j=0;j<15;++j) {
        auto t=y;
        auto &first=t.sample.first, &end=t.sample.last;
        switch (j) {
            case 0:first.clean=false;break;
            case 1:end.clean=false;break;
            case 2:first.owner++;break;
            case 3:first.cfg=end.cfg=0x801;break;
            case 4:end.edges=first.edges-1;break;
            case 5:end.edges=first.edges+UINT32_MAX;break;
            case 6:t.lowerRpm=7000;t.upperRpm=24000;break;
            case 7:end.edges=first.edges+200*(5-ppr);break;
            case 8:first.timeUs--;break;
            case 9:first.edges++;break;
            case 10:first.owner=end.owner=0;break;
            case 11:first.cfg=end.cfg=(cfg==0x1c3?0x19c3:0x1c3);break;
            case 12:end.timeUs=first.timeUs+499999;break;
            case 13:end.timeUs=first.timeUs+1000001;break;
            case 14:t.lowerRpm=0;break;
        }
        assert(!Calibration::confirm(x,t,limit).pulses());
    }
    for (unsigned k=0;k<=1000;++k) {
        Counter d=c; d.edges+=k; d.timeUs+=1000000;
        auto t=spec.measure({c,d});
        assert(t.complete && t.fallingEdges==k);
        assert(t.rpm(cfg)==(k>=ppr && 60*k<=limit*ppr?int(60*k/ppr):-1));
    }
    Rail p; Registers io(p);
    F unready({});
    assert(unready.tick(c,480,c.timeUs,io,p)==F::Uncalibrated && !p.takes && !io.ops);
    F f(spec);
    Counter d=c;
    auto tick=[&](unsigned pulses,int t) {
        d.timeUs+=500000; d.edges+=pulses;
        return f.tick(d,t,d.timeUs,io,p);
    };
    assert(tick(0,480)==F::Waiting && !p.takes);
    assert(tick(0,479)==F::Off && !p.takes);
    assert(tick(0,480)==F::Running && f.grade()==1 && f.measuredRpm()<0);
    assert(tick(75*ppr,850)==F::Running && f.grade()==5 && f.measuredRpm()==9000);
    assert(tick(150*ppr,820)==F::Running && f.grade()==5 && f.measuredRpm()==18000);
    assert(tick(150*ppr,819)==F::Running && f.grade()==4);
    assert(tick(120*ppr,440)==F::Off && !f.grade() && !p.on && io.r[0x46]==0x24);
    assert(tick(2*ppr,600)==F::Waiting && !p.on);
    const auto ops=io.ops;
    for (unsigned k=ppr-1;k>0;--k) {
        assert(tick(k,600)==F::Waiting && !p.on && !f.retired() && f.measuredRpm()<0);
        assert(!f.grade() && p.takes==1 && io.ops==ops);
    }
    assert(tick(0,600)==F::Running && f.grade()==2 && p.takes==2);
    assert(tick(0,600)==F::Stopped && !p.on && f.retired());
    assert(tick(0,600)==F::Retired && p.takes==p.drops);

    for(unsigned j=0;j<5;++j) {
        Rail power; Registers regs(power); F run(spec);
        auto count=c;
        assert(run.tick(count,550,count.timeUs,regs,power)==F::Waiting);
        count.timeUs+=500000;
        assert(run.tick(count,550,count.timeUs,regs,power)==F::Running);
        const unsigned before=regs.writes;
        if (j==1) count.owner++;
        if (j==2) power.release=false;
        if (j==3) regs.revoke=regs.checks+1;
        if (j==4) ++count.edges; // Same timestamp, conflicting counter
        assert(run.close(count,regs,power)==(j==0?F::Off:(j==1||j==4)?F::Lost:j==2?F::Outstanding:F::Driver));
        assert(run.retired() && power.drops==1 && power.on==(j==2));
        if (!j) assert(regs.r[0x46]==0x24);
        else assert(regs.writes==before);
        assert(run.close(count,regs,power)==(j==2?F::Outstanding:F::Retired));
        assert(power.drops==1);
    }

    for (unsigned j=0;j<15;++j) {
        Rail power; Registers regs(power); F monitor(spec);
        auto frame=c;
        assert(monitor.tick(frame,680,frame.timeUs,regs,power)==F::Waiting);
        frame.timeUs+=500000;
        assert(monitor.tick(frame,680,frame.timeUs,regs,power)==F::Running);
        frame.timeUs+=500000; frame.edges+=ppr*100;
        auto stamp=frame.timeUs; int cpu0=640;
        F::Status why=F::Lost;
        switch (j) {
            case 0:frame.owner++;break;
            case 1:frame.clean=false;break;
            case 2:frame.cfg=0x801;break;
            case 3:frame.timeUs++;stamp+=2;why=F::Temperature;break;
            case 4:stamp-=500000;why=F::Temperature;break;
            case 5:frame.edges+=ppr*100+1;why=F::Speed;break;
            case 6:frame.edges=c.edges+1;why=F::Speed;break;
            case 7:frame.timeUs++;frame.timeUs+=500000;break;
            case 8:cpu0=INT32_MIN;why=F::Temperature;break;
            case 9:power.release=false;frame.clean=false;why=F::Outstanding;break;
            case 10:regs.fail=regs.ops+1;why=F::Driver;break;
            case 11:power.state=C::Supply::Shared;why=F::Driver;break;
            case 12:frame.edges=0;break;
            case 13:frame.timeUs--;break;
            case 14:frame.timeUs-=500001;break;
        }
        auto n=regs.writes;
        assert(monitor.tick(frame,cpu0,stamp,regs,power)==why);
        assert(monitor.retired() && regs.writes==n && power.drops==1 && power.on==(j==9));
        assert(monitor.tick(frame,650,stamp,regs,power)==(j==9?F::Outstanding:F::Retired));
        assert(power.drops==1 && regs.writes==n);
    }
}
int main() {
    thermal();periods(0x130b);periods(0x130c);transitions(11);transitions(12);faults();
    idleStates(11);idleStates(12);
    feedback(2,0x1c3);feedback(3,0x1c3);feedback(2,0x19c3);feedback(3,0x19c3);
}
