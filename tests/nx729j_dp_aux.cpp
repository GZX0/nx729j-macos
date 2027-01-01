// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "nx729j_aux_wire.h"
using namespace nx_dp_aux;
int main() {
    Sink r{};
    Scratch mem{};
    const uint8_t empty[sizeof(Scratch)]{};
    AuxWire good;
    Transfer<AuxWire> test{good,r,mem};
    assert(test.discover() && good.commands==66 && good.commands==good.irqs &&
           good.caps==2 && good.reads==32 && good.writes==32 && !good.go);
    assert(!r.error && r.width==1920 && r.height==1080 && r.hz==60 && r.rate==810000 &&
           r.lanes==4 && r.edid==256 && !memcmp(&mem,&empty,sizeof mem));
    for (unsigned n=1;n<=good.calls;++n) {
        AuxWire x;
        x.stopAt=n;
        Transfer<AuxWire> t{x,r,mem};
        assert(!t.discover() && r.error && !r.edid && !r.width && !memcmp(&mem,&empty,sizeof mem));
    }
    for (unsigned f=1;f<=AuxWire::DeferredBoth;++f) {
        AuxWire x;
        x.fault=AuxWire::Fault(f);
        x.extended=f==AuxWire::Cable;
        Transfer<AuxWire> t{x,r,mem};
        bool accepted=f==AuxWire::Defer || f==AuxWire::Cable;
        assert(t.discover()==accepted && !memcmp(&mem,&empty,sizeof mem));
        assert(accepted ? !r.error && r.edid==256 : r.error && !r.edid && !r.height && !r.rate);
        if (f==AuxWire::Timeout) assert(r.error==Sink::Timeout && x.elapsed==50000 && !x.go);
        if (f==AuxWire::Index) assert(r.error==Sink::Index);
        if (f==AuxWire::Busy || f==AuxWire::Mask) assert(!x.commands);
        if (f==AuxWire::DeferredBoth) assert(r.error==Sink::Nack && !r.deferred);
        if (f==AuxWire::Defer) assert(r.deferred==1 && r.frames==68 && x.elapsed==500);
        if (f==AuxWire::Repeat) assert(r.deferred==8 && r.frames==17);
        if (f==AuxWire::Cable) assert(x.caps==4 && r.frames==68);
    }
    for (unsigned addr=0;addr<0x10000;++addr) {
        uint8_t b=1;
        using T=Transfer<AuxWire>;
        assert(!T::access(true,false,addr,&b,1,false));
        assert(!T::access(false,false,addr,&b,1,false));
        assert(T::access(false,false,addr,&b,1,true)==(addr==0x30));
        assert(T::access(false,true,addr,&b,16,false)==(addr==0x50));
    }
    return 0;
}
