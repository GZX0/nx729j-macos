// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "nx729j_aux_wire.h"
#include "NxDpTraining.h"
using namespace nx_dp_aux;
struct SourceModel {
    unsigned code=0, drives=0, waves=0, starts=0, stops=0, shows=0;
    bool start(bool enhanced) {assert(enhanced && !starts++);return code!=1;}
    bool levels(unsigned v,unsigned p) {assert(v+p<=3 && starts);++drives;return code!=2;}
    bool pattern(unsigned n) {assert(n<=4 && starts && !stops);++waves;return code!=3;}
    bool stop() {assert(starts && !stops++);return code!=4;}
};
struct Session {
    AuxWire a{};
    Scratch data{};
    Sink sink{};
    SourceModel source{};
    LinkResult link{};
    Session() {a.allowLink=true;}
    bool run() {
        Transfer<AuxWire> aux{a,sink,data};
        Training<AuxWire,SourceModel> t(aux,source,link);
        const bool ok=aux.discover([&](const ShengDpStatusSnapshot &s,const uint8_t *p) {
            return t.run(s,p,[&](const ShengDpTiming &m) {
                assert(m.h_active==1920 && m.v_active==1080 && m.refresh_hz==60);
                assert(!a.laneCtrl[2] && link.stable && !source.stops);
                ++source.shows;
                return source.code!=5;
            });
        });
        uint8_t empty[sizeof(Scratch)]{};
        assert(!memcmp(&data,&empty,sizeof data));
        assert(source.starts==source.stops && a.commands<=240);
        if (!ok) assert(!sink.count && !sink.edid && !sink.width && link.stage!=LinkResult::Done);
        return ok;
    }
};
int main() {
    uint8_t reserved[16]{};
    using T=Transfer<AuxWire>;
    for (unsigned a=0x100;a<=0x109;++a)
        for (unsigned n=1;n<=16;++n) {
            assert(!T::access(true,false,a,reserved,n,false));
            assert(!T::access(true,true,a,reserved,n,false));
        }
    assert(!T::access(true,false,0x600,reserved,1,false));
    Session base;
    assert(base.run() && base.source.waves==3 && base.source.shows==1);
    assert(base.link.pattern==4 && base.link.stage==LinkResult::Done && base.link.khz==162000);
    assert(base.link.cr==1 && base.link.eq==1 && base.link.aligned && base.link.stable &&
           base.link.receiverRestored && base.link.sourceRestored && !memcmp(base.a.laneCtrl,reserved,9));
    for (unsigned rev=0x10;rev<=0x14;++rev) for (unsigned pattern=0;pattern<4;++pattern) {
        Session s;
        s.a.version=uint8_t(rev);s.a.types=uint8_t(pattern);
        s.a.interval=2;
        s.a.channel=AuxWire::Weak;
        uint8_t old[]={10,0x82,0,0,1,2,7,16,1};
        memcpy(s.a.laneCtrl,old,9);
        assert(s.run() && s.source.drives==3 && s.link.cr==2 && s.link.eq==2 && s.link.swing==2 && s.link.pre==1);
        assert(s.link.pattern==(rev>=0x14 && (pattern&2) ? 4u : rev>=0x12 && (pattern&1) ? 3u : 2u));
        assert(s.a.elapsed==(rev>=0x14 ? 24200u : 40000u) && !memcmp(s.a.laneCtrl,old,9));
    }
    for (unsigned i=1;i<=7;++i) {
        if (i==AuxWire::Weak) continue;
        Session s;
        s.a.channel=AuxWire::Channel(i);
        assert(!s.run() && !s.source.shows && s.link.sourceRestored && !s.sink.error);
        assert(s.link.cr<=4 && s.link.eq<=6);
        if (i==AuxWire::Concurrent) assert(!s.link.receiverRestored && s.a.laneCtrl[6]==1);
        else assert(s.link.receiverRestored && !memcmp(s.a.laneCtrl,reserved,9));
    }
    for (unsigned i=0;i<12;++i) {
        Session s;
        if (i==0) s.a.laneCtrl[0]=7;
        if (i==1) s.a.laneCtrl[1]=3;
        if (i==2) s.a.laneCtrl[2]=7;
        if (i==3) s.a.laneCtrl[5]=0x1b;
        if (i==4) s.a.laneCtrl[7]=1;
        if (i==5) s.a.laneCtrl[8]=2;
        if (i==6) s.a.lanes=2;
        if (i==7) s.a.power=2;
        if (i==8) s.a.mst=1;
        if (i==9) s.a.interval=5;
        if (i==10) s.a.assr=1;
        if (i==11) s.a.fault=AuxWire::Changed;
        assert(!s.run() && !s.source.starts && !s.a.linkWrites);
    }
    for (unsigned i=1;i<=5;++i) {
        Session s;
        s.source.code=i;
        assert(!s.run() && s.source.stops==1 && s.link.receiverRestored && !memcmp(s.a.laneCtrl,reserved,9));
    }
    for (unsigned i=1;i<=base.a.commands;++i) for (unsigned f=0;f<2;++f) {
        Session s;
        if (f) s.a.nackAt=i;
        else s.a.changeAt=i;
        assert(!s.run() && s.a.commands==i && s.sink.error);
    }
}
