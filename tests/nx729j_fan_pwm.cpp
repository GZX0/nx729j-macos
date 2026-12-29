// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <string.h>
#include "NxFanSense.h"

namespace {
using namespace nx_fan;
using C=Controller;

struct Rail {
    C::Supply state=C::Supply::Dedicated3312;
    bool request=true,release=true,confirmed=true,on=false;
    unsigned takes=0,drops=0,wait=0;
    C::Supply line() const {return state;}
    bool at(unsigned uv) const {
        assert(uv==3312000 && wait==10);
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
        v=r[reg];
        return true;
    }
    bool write(unsigned reg,uint8_t v) {
        assert(reg==0x41 || reg==0x42 || reg==0x43 || reg==0x46 || reg==0x47);
        assert(reg!=0x47 || v==1);
        assert(rail.wait==10 && (rail.on || reg==0x46 || reg==0x47));
        if (!accessible()) return false;
        seq[writes++]=reg;
        if (writes!=drop) r[reg]=v;
        return true;
    }
    bool pair(unsigned reg,uint16_t val) {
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
void faults() {
    Rail rp; Registers ref(rp); C ok{};
    assert(ok.apply(3,ref,rp)==C::Set);
    assert(ok.apply(5,ref,rp)==C::Set);
    assert(ok.apply(0,ref,rp)==C::Off);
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
int main() {thermal();periods(0x130b);periods(0x130c);transitions(11);transitions(12);faults();}
