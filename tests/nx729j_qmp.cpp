// SPDX-License-Identifier: BSD-2-Clause-Patent
// Real pinned SM8550 USB3 constants, no physical clocks or MMIO.
#include "NxQmp.h"
#include "QcomQmpUsb3.h"
#include <assert.h>
#include <string.h>

namespace {
using namespace nx_qmp;
constexpr unsigned usb=1u<<21, source=1u<<20, dp=1u<<22, connected=1u<<19;
using Pan=nx_alt::Subscription;
struct Dock {
    nx_alt::Sample a{};
    Pan::View pan{Pan::Listening,Pan::None,2,2,false};
    nx_ucsi::View p{nx_ucsi::View::Ready,73,0x406b0000,0x120,0,101};
    Dock(unsigned mux=3,unsigned flip=1,unsigned pin=4) {
        a.listening=true;
        uint8_t msg[32]={12,128,0,0, 2,0,0,0, 0x16};
        if (mux==2 || mux==3) {
            msg[10]=1; msg[11]=255; msg[20]=uint8_t(pin|64);
        } else p.status&=~dp;
        msg[13]=uint8_t(flip); msg[14]=uint8_t(mux);
        assert(a.observe(msg,sizeof msg,100));
    }
    Route get(unsigned now=103,bool pending=false) const {
        return Route::select(a,pan,p,pending,now);
    }
};

void routes() {
    for (unsigned mux=0;mux<=5;++mux) for (unsigned flip=0;flip<=2;++flip)
    for (unsigned pin=0;pin<8;++pin) for (unsigned peer=0;peer<8;++peer)
    for (unsigned power=0;power<8;++power) for (unsigned flags=0;flags<16;++flags) {
        Dock d(mux,flip,pin);
        d.p.status=(peer<<29)|(power<<16)|(flags<<19);
        const auto r=d.get();
        const bool host=peer==2 || peer==4;
        const bool src=flags&2, data=flags&4;
        const bool dpMode=(mux==2 && (pin==3 || pin==5)) || (mux==3 && (pin==4 || pin==6));
        const bool pure=mux==1 && data && ((host && (src || power==3)) ||
                                         (peer==1 && (!src || power==3)));
        const bool good=flip<2 && (flags&1) && power && power<=5 &&
                        (pure || (dpMode && (flags&8) && power==3 && host));
        assert((r.mode!=Mode::None)==good && r.consistent()==good);
        if (!good) continue;
        assert(r.usb3()==(mux!=2) && r.lanes()==(mux==3?2u:mux==2?4u:0u));
        assert(r.reverse==bool(flip) && r.source==src);
        assert(r.data==(!data?Data::None:host?Data::Host:Data::Device));
    }
    Dock d;
    assert(d.get(4100).usb3() && !d.get(4101).usb3() && !d.get(102,true).usb3());
    assert(!strcmp(d.get().name(),"usb3-dp2") && !strcmp(d.get().role(),"host"));
    d.p.sampled=99; assert(!d.get().usb3());
    d.p.sampled=100; assert(!d.get().usb3());
    d=Dock{}; d.p.status|=1u<<2; assert(!d.get().usb3());
    d=Dock{}; d.p.status|=1u<<12; assert(!d.get().usb3());
    d=Dock{}; d.pan.waiting=true; assert(!d.get().usb3());
    d=Dock{}; d.pan.confirmed=1; assert(!d.get().usb3());
    d=Dock{}; d.a.problem=nx_alt::Sample::Orientation; assert(!d.get().usb3());
    d=Dock{}; d.p.status|=1u<<15; assert(!d.get().usb3());
    d=Dock{}; d.p.version=0x200; assert(!d.get().usb3());
    d=Dock{}; d.p.generation=0; assert(!d.get().usb3());
    d=Dock{}; d.p.status&=~usb; assert(d.get().data==Data::None && d.get().lanes()==2);
    d=Dock{}; d.p.status&=~connected; assert(!d.get().usb3());

    const auto dock=Dock().get();
    for (unsigned v=0;v<256;++v) {
        Contact c{73,dock.status,uint8_t(v),2,0,0x39,true};
        assert(c.matches(dock)==(v==0xab || v==0x2b));
    }
    Dock cable(1,1);
    cable.p.status=(1u<<29)|connected|usb|(5u<<16);
    Contact pc{73,cable.p.status,0xab,2,0,0x39,true};
    assert(pc.matches(cable.get()));
    pc.sink=4; assert(!pc.matches(cable.get()));
    pc.sink=2; pc.sm=0xc0; assert(!pc.matches(cable.get()));
    cable.p.status=(2u<<29)|connected|usb|source|(1u<<16);
    for (unsigned raw=0;raw<256;++raw) {
        Contact c{73,cable.p.status,0xeb,0,uint8_t(raw),0x20,true};
        assert(c.matches(cable.get())==(raw==4 || raw==8 || raw==36 || raw==40));
    }
}

unsigned checks, revoke;
bool lost;
bool valid(const Grant &) {
    assert(!lost);
    lost=++checks==revoke;
    return !lost;
}
struct Bus {
    unsigned writes=0,reads=0,failWrite=0,failRead=0,drop=0,pipeCalls=0,ticks=0;
    bool failClock=false, stuck=false, raced=false;
    uint32_t regs[0x2000/4]{};
    unsigned order[176]{};
    Bus() {
        regs[1]=1; regs[3]=3; regs[0x1c00/4]=1;
        regs[0x1c/4]=0x80000000;
    }
    bool read(unsigned reg,uint32_t &v) {
        assert(!lost && !(reg&3) && reg<0x2000);
        if (++reads==failRead) return false;
        v=regs[reg/4];
        if (reg==0x1c14 && (ticks<2 || stuck)) v=64;
        if (reg==0x10 && raced && writes==175) v^=1;
        return true;
    }
    bool write(unsigned reg,uint32_t v) {
        assert(!lost && !(reg&3) && reg<0x2000 && writes<175);
        order[writes++]=reg;
        if (writes!=drop) regs[reg/4]=v;
        return writes!=failWrite;
    }
    bool pipe() {
        assert(!lost && writes==56 && order[8]==0x1000 && order[55]<0x1200);
        ++pipeCalls;
        return !failClock;
    }
    bool pipeReady() {assert(!lost && ticks==2); return true;}
    void delayUs(unsigned us) {assert(!lost && us==200 && ticks<50); ++ticks;}
    Snapshot run(unsigned mux=3,unsigned reverse=1,unsigned at=0) {
        checks=0; revoke=at; lost=false;
        const Route r=Dock(mux,reverse,mux==2?3:4).get();
        Grant g{r,{73,r.status,uint8_t(0xa9|(reverse<<1)),2,0,0x39,true},valid};
        return start(*this,g,kQmpUsb3Init);
    }
};
void clocks() {
    for(unsigned mux=1;mux<=3;++mux) for(unsigned dir=0;dir<2;++dir) {
        Bus b;
        const auto snap=b.run(mux,dir);
        assert(snap.result==Result::Ready && snap.pipe==(mux!=2) && snap.writes==b.writes);
        assert(b.regs[0]==mux && b.regs[4]==2+dir && b.regs[1]==0 && b.regs[2]==1);
        assert(b.regs[7]==(0x80000000u|(mux==1?3:mux==2?12:0)));
        if (mux==2) {
            assert(!b.pipeCalls && b.writes==8 && !b.regs[0x1c44/4] && !b.ticks);
        } else {
            assert(b.pipeCalls==1 && b.writes==175 && b.ticks==2);
            unsigned i=8;
            for (auto e:kQmpUsb3Init) {
                assert(b.order[i++]==e.offset && b.regs[e.offset/4]==e.value);
            }
            assert(b.regs[0x1c44/4]==3 && !b.regs[0x1c00/4]);
        }
        const unsigned count=checks;
        for (unsigned i=1;i<=count;++i) {
            Bus x;
            assert(x.run(mux,dir,i).result!=Result::Ready && lost);
        }
        for (unsigned i=1;i<=b.reads;++i) {
            Bus x; x.failRead=i;
            assert(x.run(mux,dir).result==Result::Access);
        }
        for (unsigned i=1;i<=b.writes;++i) {
            Bus x; x.failWrite=i;
            assert(x.run(mux,dir).result==Result::Access && x.writes==i);
        }
    }
    Bus x; x.failClock=true; assert(x.run().result==Result::Clock && x.writes==56);
    Bus y; y.stuck=true; assert(y.run().result==Result::Timeout && y.ticks==50);
    Bus z; z.raced=true; assert(z.run().result==Result::Mismatch);
    for (unsigned i=1;i<=8;++i) {
        Bus b; b.drop=i; assert(b.run().result==Result::Mismatch);
    }
}
}
int main(){routes(); clocks();}
