// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "NxBcl.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint32_t nx_usb::ObserverGuard::state=0;
namespace {
using S=nx_bcl::Snapshot;
constexpr unsigned pages[]={0x701,0x747};
constexpr int ids[]={4,767};
constexpr unsigned count=20;
constexpr uint8_t off[count]={4,5,4,5,1,0,0x46,0x0e,0x76,0x86,0x86,0x76,0x0e,0x46,0,1,4,5,4,5};
// On an unknown peripheral only TYPE and SUBTYPE may be accessed.
constexpr unsigned rejected[]={0,1,2,3,17,16,18,19};
constexpr unsigned shortCount=sizeof rejected / sizeof *rejected;
// Only the exact 7736e9d signature may continue after the first 18 reads.
constexpr unsigned metaCount=18;
constexpr uint8_t metaOff[]={4,5,4,5,5,4,1,0,14,15,15,14,0,1,4,5,4,5,
                             0x46,0x46,15,14,0,1,4,5,4,5};
constexpr unsigned qualifiedCount=sizeof metaOff;
constexpr char on[]="BCL st=2 rev=04/02 ctl=80 cap=01 v=50/50 i=fa/fa mon_mv=3986 mon_ma=-562 applied=0";
struct Bus {
    uint32_t core[0x3000/4]{},cfg[0x4000/4]{};
    br_arbiter arb{core,cfg,0};
    uint8_t data[count]={0x51,0x47,0x0d,0x12,4,2,0x80,1,80,250,250,80,1,0x80,2,4,0x0d,0x12,0x51,0x47};
    unsigned calls=0, fail=qualifiedCount, stop=qualifiedCount+1, change=qualifiedCount, mode=0, target=0;
    unsigned readsV=0, readsI=0, readsEn=0;
    int code=2;
    bool mismatch=false;
    bool metadata=false;
    bool monitor=false;
    uint8_t meta[qualifiedCount]={0x51,0x47,9,2,2,9,4,1,5,0,0,5,1,4,9,2,0x51,0x47};
    void qualified(uint8_t control=0x80) {
        metadata=monitor=true;
        meta[7]=meta[12]=2;
        meta[8]=meta[11]=0x47;
        meta[18]=meta[19]=control;
        memcpy(meta+20,meta+10,8);
    }
    void reject(uint8_t type=0x21,uint8_t subtype=0x42) {
        data[2]=data[16]=type;
        data[3]=data[17]=subtype;
        mismatch=true;
    }
    uint32_t &map(unsigned n) { return core[BR_APID_MAP/4+ids[n]]; }
    uint32_t &owner(unsigned n) { return cfg[BR_CNFG_OWNER/4+ids[n]]; }
    Bus() {
        core[0]=0x70000001;
        core[BR_FEATURES/4]=768;
        map(0)=0x70100; map(1)=0x74700; owner(1)=2;
    }
    // The arbiter holds pointers to this object's arrays.
    Bus(const Bus &)=delete;
    Bus &operator=(const Bus &)=delete;
    explicit Bus(unsigned rev) : Bus() {
        metadata=true;
        meta[6]=meta[13]=uint8_t(rev);
    }
    int read(int id,uint8_t reg,uint8_t *dst) {
        nx_usb::ObserverGuard guard;
        assert(!guard.ready() && dst && calls<(monitor?qualifiedCount:count));
        unsigned n=calls++;
        if (metadata) {
            if (meta[6]<4 && n>=8) n+=4;
            assert(n<(monitor?qualifiedCount:metaCount) && reg==metaOff[n]);
            assert(id==ids[n<2 || n==16 || n==17 || n>=26 ? 0 : 1]);
        } else if (mismatch) { assert(n<shortCount); n=rejected[n]; }
        else if (!(data[6]&128) && n>=7) n+=6;
        else if ((data[6]&128) && (data[4]>=4?!(data[7]&1):!data[7])) {
            if (n>=8) ++n;
            if (n>=11) ++n;
        }
        if (!metadata) {
            assert(n<count && id==ids[n<2 || n>=18?0:1]);
            assert(reg==(off[n]==14 && data[4]<4 ? 0x72 : off[n]));
        }
        readsV+=reg==0x76; readsI+=reg==0x86; readsEn+=reg==0x46;
        if (calls-1==fail) return code;
        *dst=metadata?meta[n]:data[n];
        if (calls-1==change) {
            if (mode==0) map(target)^=0x100;
            if (mode==1) owner(target)^=1;
            if (mode==2) core[0]^=1;
            if (mode==3) core[BR_APID_MAP/4+5]=pages[target]<<8;
        }
        return 0;
    }
    S run() {
        calls=readsV=readsI=readsEn=0;
        return nx_bcl::sample(arb,[&](int id,uint8_t reg,uint8_t *dst){return read(id,reg,dst);},
                              [&](){return calls<stop;});
    }
};
void bad(S s,int expected,unsigned observed=0) {
    assert(s.state==expected && !s.validI() && !s.validV());
    assert(s.monitorEn==-1);
    assert(!s.major && !s.minor && !s.ctl && !s.cap && !s.i[0] && !s.i[1] && !s.v[0] && !s.v[1]);
    if (observed!=0x0902) assert(!s.idMajor && !s.idMinor && !s.param1 && !s.param2);
    char out[128];
    assert(s.format(out,sizeof out,snprintf)>0 && !strstr(out,"mon_") && strstr(out,"applied=0"));
    assert(!strstr(out,"monitor_en="));
    assert(s.observed==observed && (strstr(out,"observed=")!=nullptr)==(observed!=0));
}
void good() {
    Bus b;
    char out[256];
    S s=b.run();
    assert(s.state==S::On && s.validV() && s.validI() && b.calls==count && b.readsV==2 && b.readsI==2);
    assert(s.format(out,sizeof out,snprintf)==int(strlen(on)) && !strcmp(out,on));
    assert(s.format(nullptr,5,snprintf)<0 && s.format(out,strlen(on),snprintf)<0 && !*out);
    for (unsigned major=3;major<=4;++major) {
        b.data[4]=b.data[15]=uint8_t(major);
        for (unsigned x=0;x<256;++x) {
            b.data[8]=b.data[11]=b.data[9]=b.data[10]=uint8_t(x);
            s=b.run();
            assert(s.validV()==(x>0 && x<127) && s.validI()==(x>0 && x!=255));
            assert(nx_bcl::voltageMv(uint8_t(x))==int(49827*x/1000));
            int signedCode=int(x)-(x>=128?256:0);
            assert(nx_bcl::currentMa(uint8_t(major),uint8_t(x))==
                   signedCode*(major==3?78127:93753)*10/10000);
            assert(s.format(out,sizeof out,snprintf)>0);
            assert((strstr(out,"mon_ma=na")!=nullptr)==!s.validI());
            assert((strstr(out,"mon_mv=na")!=nullptr)==!s.validV());
        }
        b.data[7]=b.data[12]=0;
        s=b.run();
        assert(s.state==S::On && !s.validV() && b.calls==18 && !b.readsV && b.readsI==2);
        b.data[7]=b.data[12]=2;
        s=b.run();
        assert(s.hasVoltage()==(major==3) && b.readsV==(major==3?2u:0u));
        b.data[7]=b.data[12]=1;
    }
    Bus disabled;
    disabled.data[6]=disabled.data[13]=0;
    s=disabled.run();
    assert(s.state==S::Off && !s.validV() && !s.validI() && disabled.calls==14);
    assert(!disabled.readsV && !disabled.readsI && s.format(out,sizeof out,snprintf)>0);
    assert(!strcmp(out,"BCL st=1 rev=04/02 ctl=00 applied=0"));
    for (unsigned n=8;n<=11;++n) {
        Bus changing; ++changing.data[n];
        s=changing.run();
        assert(s.state==S::On && s.validV()==(n==9||n==10) && s.validI()!=s.validV());
    }
}
void faults() {
    Bus busy;
    { nx_usb::ObserverGuard g; assert(g.ready()); bad(busy.run(),S::Busy); assert(!busy.calls); }
    busy.arb.ee=1; bad(busy.run(),S::Layout); assert(!busy.calls);
    for (unsigned k=0;k<2;++k) {
        Bus b; b.map(k)=0;
        bad(b.run(),S::Mapping); assert(!b.calls);
        Bus c; c.owner(k)=UINT32_MAX;
        bad(c.run(),S::Mapping); assert(!c.calls);
    }
    for (unsigned n=0;n<count;++n) {
        Bus b; b.fail=n;
        bad(b.run(),S::Denied); assert(b.calls==n+1);
        Bus x; x.stop=n;
        bad(x.run(),S::Busy); assert(x.calls==n);
        if (n<2 || n>=16) {
            Bus c; ++c.data[n];
            bad(c.run(),S::Identity); assert(c.calls==n+1);
        } else if ((n>=4 && n<8) || n>11) {
            Bus c; c.data[n]=255;
            bad(c.run(),S::Invalid); assert(c.calls==n+1);
            if (n>11) { Bus d; d.data[n]^=2; bad(d.run(),S::Changed); }
        }
        for (unsigned m=0;m<4;++m) for (unsigned j=0;j<2;++j) {
            Bus d; d.change=n; d.mode=m; d.target=j;
            bad(d.run(),S::Changed);
            if (m!=3) assert(d.calls==n+1);
        }
    }
    Bus x; x.stop=count; bad(x.run(),S::Busy);
    Bus y; y.data[4]=0; bad(y.run(),S::Invalid); assert(y.calls==5);
}
void board() {
    for (unsigned rev=3; rev<=4; ++rev) {
        Bus b(rev);
        const unsigned total=rev<4?metaCount-4:metaCount;
        const auto s=b.run();
        bad(s,S::Identity,0x0902);
        assert(b.calls==total && !b.readsV && !b.readsI && s.idMajor==rev && s.idMinor==1);
        assert(s.param1==(rev<4?0:5) && !s.param2 && !s.hasVoltage());
        char out[128];
        assert(s.format(out,sizeof out,snprintf)>0);
        assert(!strcmp(out, rev<4 ?
            "BCL st=-5 page=747 reg=04 observed=0902 rev=03/01 param=na applied=0" :
            "BCL st=-5 page=747 reg=04 observed=0902 rev=04/01 param=05/00 applied=0"));
        assert(s.format(out,strlen(out),snprintf)<0 && !*out);
        for (unsigned n=0;n<total;++n) {
            Bus d(rev); d.fail=n; bad(d.run(),S::Denied); assert(d.calls==n+1);
            Bus x(rev); x.stop=n; bad(x.run(),S::Busy); assert(x.calls==n);
            for (unsigned m=0;m<4;++m) for (unsigned j=0;j<2;++j) {
                Bus y(rev); y.change=n; y.mode=m; y.target=j;
                bad(y.run(),S::Changed);
                if (m!=3) assert(y.calls==n+1);
            }
        }
        b.stop=total; bad(b.run(),S::Busy);
    }
    for (unsigned n=4;n<metaCount;++n) {
        if (n>=6 && n<=13) {
            Bus b; b.metadata=true; b.meta[n]=255;
            bad(b.run(),S::Invalid); assert(b.calls==n+1);
        }
        if (n<6 || n>=10) {
            Bus b; b.metadata=true; b.meta[n]^=1;
            bad(b.run(),n>=16?S::Identity:S::Changed); assert(b.calls==n+1);
        }
    }
    Bus z; z.metadata=true; z.meta[6]=0; bad(z.run(),S::Invalid); assert(z.calls==7);
    constexpr uint8_t otherSubtypes[]={1,3,8,9,0xc0};
    for (uint8_t subtype : otherSubtypes) {
        Bus b; b.reject(9,subtype); bad(b.run(),S::Identity,0x900+subtype);
        assert(b.calls==shortCount);
    }
}
void monitorEnable() {
    for (unsigned ctl=0;ctl<255;++ctl) {
        Bus b; b.qualified(uint8_t(ctl));
        auto s=b.run();
        assert(s.boardSignature() && s.state==S::Identity && s.monitorEn==int(ctl>>7));
        assert(!s.validV() && !s.validI() && !s.hasVoltage() && !s.ctl && !s.cap);
        assert(b.calls==qualifiedCount && b.readsEn==2 && !b.readsV && !b.readsI);
        char out[128];
        assert(s.format(out,sizeof out,snprintf)>0);
        assert(!strcmp(out,ctl&0x80 ?
            "BCL st=-5 page=747 reg=04 observed=0902 rev=04/02 param=47/00 monitor_en=1 applied=0" :
            "BCL st=-5 page=747 reg=04 observed=0902 rev=04/02 param=47/00 monitor_en=0 applied=0"));
        assert(s.format(out,strlen(out),snprintf)<0 && !*out);
        s.param2=1;
        assert(s.format(out,sizeof out,snprintf)>0 && !strstr(out,"monitor_en="));
    }
    // Vary exactly one identification field, with matching reverse reads.
    for (unsigned k=6;k<=9;++k) {
        Bus b; b.qualified(); b.monitor=false;
        b.meta[k]^=1; b.meta[19-k]=b.meta[k];
        bad(b.run(),S::Identity,0x0902);
        assert(b.calls==metaCount && !b.readsEn);
    }
    for (unsigned n=0;n<qualifiedCount;++n) {
        Bus d; d.qualified(); d.fail=n; bad(d.run(),S::Denied); assert(d.calls==n+1);
        Bus x; x.qualified(); x.stop=n; bad(x.run(),S::Busy); assert(x.calls==n);
        for (unsigned m=0;m<4;++m) for (unsigned j=0;j<2;++j) {
            Bus y; y.qualified(); y.change=n; y.mode=m; y.target=j;
            bad(y.run(),S::Changed);
            if (m!=3) assert(y.calls==n+1);
            assert(y.readsEn==(n<18?0u:n==18?1u:2u));
        }
        if (n>=10 && n!=18) {
            Bus b; b.qualified(); b.meta[n]^=1;
            bad(b.run(),n==16 || n==17 || n>=26 ? S::Identity : S::Changed);
            assert(b.calls==n+1);
        }
    }
    Bus end; end.qualified(); end.stop=qualifiedCount; bad(end.run(),S::Busy);
    for (unsigned n=18;n<=19;++n) {
        Bus b; b.qualified(); b.meta[n]=255; bad(b.run(),S::Invalid); assert(b.calls==n+1);
    }
    Bus changed; changed.qualified(); changed.meta[19]=0; bad(changed.run(),S::Changed);
    assert(changed.calls==20);
}
void unknown() {
    for (unsigned i=0;i<2;++i) {
        Bus b; b.reject(i?0x0d:0x21);
        S s=b.run();
        bad(s,S::Identity,i?0x0d42:0x2142);
        assert(b.calls==shortCount && !b.readsI && !b.readsV && s.at==pages[1] && s.reg==4+i);
        char out[128];
        assert(s.format(out,sizeof out,snprintf)>0);
        assert(!strcmp(out,i?"BCL st=-5 page=747 reg=05 observed=0d42 applied=0":
                             "BCL st=-5 page=747 reg=04 observed=2142 applied=0"));
        assert(s.format(out,strlen(out),snprintf)<0 && !*out);
        const uint8_t invalid=i?255:0;
        Bus x; x.reject(invalid,0x12); bad(x.run(),S::Identity); assert(x.calls==3);
        Bus y; y.reject(0x0d,invalid); bad(y.run(),S::Identity); assert(y.calls==4);
        Bus z; z.reject(0x21,invalid); bad(z.run(),S::Identity); assert(z.calls==4);
    }
    for (unsigned n=0;n<shortCount;++n) {
        Bus b; b.reject(); b.fail=n;
        bad(b.run(),S::Denied); assert(b.calls==n+1);
        Bus x; x.reject(); x.stop=n;
        bad(x.run(),S::Busy); assert(x.calls==n);
        if (n>=4) {
            Bus y; y.reject(); y.data[rejected[n]]^=1;
            bad(y.run(),n<6?S::Changed:S::Identity); assert(y.calls==n+1);
        }
        for (unsigned m=0;m<4;++m) for (unsigned j=0;j<2;++j) {
            Bus d; d.reject(); d.change=n; d.mode=m; d.target=j;
            bad(d.run(),S::Changed);
            if (m!=3) assert(d.calls==n+1);
        }
    }
    Bus b; b.reject(); b.stop=shortCount; bad(b.run(),S::Busy);
}
} // namespace
int main(int argc,char **argv) {
    if (argc==2) {
        Bus b; b.fail=unsigned(atoi(argv[1])); b.code=1;
        if (b.fail>=count+shortCount+metaCount) { b.fail-=count+shortCount+metaCount; b.qualified(); }
        else if (b.fail>=count+shortCount) { b.fail-=count+shortCount; assert(b.fail<metaCount); b.metadata=true; }
        else if (b.fail>=count) { b.fail-=count; assert(b.fail<shortCount); b.reject(); }
        assert(b.fail<(b.monitor?qualifiedCount:count)); bad(b.run(),S::Timeout); assert(b.calls==b.fail+1);
        bad(b.run(),S::Busy); assert(!b.calls);
        nx_usb::ObserverGuard g; assert(!g.ready());
    } else { good(); faults(); unknown(); board(); monitorEnable(); }
}
