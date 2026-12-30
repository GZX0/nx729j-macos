// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "NxPmicAlarm.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
uint32_t nx_usb::ObserverGuard::state=0;

namespace {
using namespace nx_alarm;
using R=Reading;
constexpr unsigned count=64; // 22 + 22 + 20, both gen2s with DAC
constexpr unsigned ppids[]={0x101,0x10a,0x701,0x70a,0x70c};
constexpr int id[]={4,55,766,166,767};
struct Bus {
    uint32_t core[0x3000/4]{},cfg[0x4000/4]{};
    br_arbiter arb{core,cfg,0};
    uint8_t bytes[5][256]{};
    unsigned calls=0,stop=count+1,fail=count,change=count,bad=count,flip=count;
    unsigned code=2,mode=0,raw=5;
    uint32_t &map(unsigned k) {return core[BR_APID_MAP/4+id[k]];}
    uint32_t &owner(unsigned k) {return cfg[BR_CNFG_OWNER/4+id[k]];}
    Bus() {
        core[0]=0x70000001;
        core[BR_FEATURES/4]=768;
        for (unsigned k=0;k<5;++k) {
            map(k)=ppids[k]<<8;
            owner(k)=k;
            auto p=bytes[k];
            if (k==0 || k==2) {p[4]=0x51; p[5]=k?0x47:0x49; continue;}
            p[4]=9; p[5]=k==4?0xc0:9;
            p[1]=2; p[0]=1;
            p[0x46]=128;
            p[0x08]=k==1?0x10:0x60;
            p[0x47]=48; p[0x48]=80; p[0x49]=112;
            p[0x10]=1; p[0x50]=4; p[0x51]=8;
            p[0x40]=3;
        }
    }
    int read(int channel,uint8_t reg,uint8_t *out) {
        nx_usb::ObserverGuard other;
        assert(!other.ready() && calls<count);
        unsigned k=0;
        while(k<5 && channel!=id[k]) ++k;
        assert(k<5);
        bool rev=k==0 || k==2,lite=k==4;
        assert(reg==4 || reg==5 || (!rev && (reg==0 || reg==1 || reg==0x46 ||
               ((bytes[k][0x46]&128) && (lite?(reg==16 || reg==0x50 || reg==0x51):
                 (reg==8 || (bytes[k][1]<2?reg==0x40:reg>=0x47 && reg<=0x49)))))));
        const auto n=calls++;
        if (n==fail) return code;
        if (n==change) {
            if (mode==0) map(k)^=0x100;
            if (mode==1) owner(k)^=4;
            if (mode==2) core[0]^=1;
            if (mode==3) core[BR_APID_MAP/4+56]=ppids[k]<<8;
        }
        *out=n==bad ? 255 : bytes[k][reg]^(n==flip);
        return 0;
    }
    Snapshot run(bool capture=true) {
        calls=0;
        auto ready=[&](){return calls<stop;};
        if (!capture) return sample(arb,[&](int k,uint8_t off,uint8_t *v){return read(k,off,v);},ready);
        return sample<true>(arb,[&](int k,uint8_t off,uint8_t *v,uint32_t *failure) {
            assert(failure && !*failure);
            int rc=read(k,off,v);
            if (rc) *failure=0xbaad0000|raw;
            return rc;
        },ready);
    }
};
unsigned indexOf(unsigned n) {return n<22?0:n<44?1:2;}
void checkFailure(const Snapshot &s,unsigned n,unsigned bus,int reason) {
    const unsigned sensor=indexOf(n), span=sensor==2?10:11;
    const unsigned pos=(n-sensor*22)%span, pass=1+(n-sensor*22)/span;
    constexpr unsigned gen2[]={4,5,4,5,1,0,0x46,8,0x47,0x48,0x49};
    constexpr unsigned lite[]={4,5,4,5,1,0,0x46,0x10,0x50,0x51};
    const unsigned reg=sensor==2?lite[pos]:gen2[pos],page=pos<2?(sensor?0x701:0x101):pages[sensor];
    const auto &r=s.sensor[sensor];
    assert(r.state==reason && r.failedPage==page && r.failedReg==reg &&
           r.failedPass==pass && r.bus==bus && !r.major && !r.status && !r.config[0]);
    char line[512],part[96];
    assert(s.format(line,sizeof line,snprintf)>0);
    snprintf(part,sizeof part,"page=%03x st=%d fail=%03x/%02x/%u bus=%02x ",
             pages[sensor],reason,page,reg,pass,bus);
    assert(strstr(line,part) && !strstr(line,"baad"));
    assert(s.format(line,unsigned(strlen(line)),snprintf)==-1 && !*line);
}
void stopped(const Snapshot &s,unsigned n,int reason) {
    const unsigned at=indexOf(n);
    for (unsigned i=0;i<3;++i) {
        const auto &p=s.sensor[i];
        assert(p.state==(i<at?R::Valid:i==at?reason:R::Skipped));
        if (i>=at) assert(!p.major && !p.status && !p.ctl && !p.sub && !p.config[0]);
    }
}
void good() {
    Bus b;
    auto s=b.run();
    assert(b.calls==count);
    for (auto &x:s.sensor) assert(x.state==R::Valid);
    char line[512];
    assert(s.format(line,sizeof line,snprintf)>0);
    assert(!strcmp(line,"PMALARM page=10a st=2 rev=02/01 ctl=80 status=10 stage=1 cfg=30/50/70 trip_mc=110000/130000/150000"
                   " page=70a st=2 rev=02/01 ctl=80 status=60 stage=3 cfg=30/50/70 trip_mc=110000/130000/150000"
                   " page=70c st=2 rev=02/01 ctl=80 status=01 stage=1 cfg=04/08 trip_mc=125000/na/160000 applied=0"));
    for (auto n=strlen(line);n>0;--n) {line[0]='!';assert(s.format(line,unsigned(n),snprintf)<0 && !line[0]);}
    unsigned mc[3]{};
    for (unsigned i=0;i<256;++i) {
        auto a=s.sensor[0],l=s.sensor[2];
        a.status=l.status=uint8_t(i);
        const unsigned stage=(i>>4)&7;
        assert(a.stage()==(stage>=5?3:(stage+1)/2) && l.stage()==(i&1));
        a.config[0]=uint8_t(i);
        assert(a.limits(mc)==(i<64));
        a.config[0]=1;
        a.config[1]=uint8_t(i);
        assert(a.limits(mc)==(i>1 && i<112));
        a.config[1]=80;
        a.config[2]=uint8_t(i);
        assert(a.limits(mc)==(i>80 && i<128));
        for (unsigned j=0;j<4;++j) {
            l.config[0]=uint8_t(i);
            l.config[1]=uint8_t(j<<2);
            constexpr unsigned cut[]={135000,145000,160000,175000};
            const unsigned warn=115000+((i>>2)&3)*10000;
            assert(l.limits(mc)==(warn<cut[j]));
            assert(mc[0]==warn && !mc[1] && mc[2]==cut[j]);
        }
    }
    b.bytes[1][1]=0; b.bytes[3][1]=1;
    s=b.run();
    assert(b.calls==56 && s.sensor[0].limits(mc) && mc[0]==120000 && mc[2]==160000);
    assert(s.sensor[1].limits(mc) && mc[0]==105000 && mc[2]==155000);
    b.bytes[1][0x46]=b.bytes[3][0x46]=b.bytes[4][0x46]=0;
    s=b.run();
    assert(b.calls==42 && s.format(line,sizeof line,snprintf)>0 && !strstr(line,"stage="));
    for (auto &x:s.sensor) assert(x.state==R::Inactive);
    b.bytes[4][0x46]=128;
    b.bytes[4][0x50]=12; b.bytes[4][0x51]=0;
    assert(b.run().format(line,sizeof line,snprintf)>0 && strstr(line,"trip_mc=na"));
}

void faults() {
    { Bus b; nx_usb::ObserverGuard hold; stopped(b.run(),0,R::Busy);assert(!b.calls); }
    { Bus b; b.core[0]=0; stopped(b.run(),0,R::Layout); assert(!b.calls); }
    for(unsigned k=0;k<5;++k) {
        Bus b; b.map(k)=0;
        assert(b.run().sensor[k<2?0:k==4?2:1].state==R::Mapping);
        Bus a; a.owner(k)=UINT32_MAX;
        assert(a.run().sensor[k<2?0:k==4?2:1].state==R::Mapping);
    }
    for(unsigned i=0;i<count;++i) {
        const unsigned k=indexOf(i), slot=(i-k*22)%(k==2?10:11);
        Bus denied; denied.fail=i;
        for (unsigned bus=3;bus<16;bus+=2) {
            denied.raw=bus;
            checkFailure(denied.run(),i,bus,R::Denied);
            assert(denied.calls==i+1+(k==2?0:k==1?20:42));
        }
        Bus invalid; invalid.bad=i;
        assert(invalid.run().sensor[k].state==R::Invalid);
        Bus expired; expired.stop=i;
        auto stoppedAt=expired.run();
        assert(expired.calls==i);
        stopped(stoppedAt,i?i-1:0,R::Busy);
        Bus mismatch; mismatch.flip=i;
        auto r=mismatch.run();
        if (slot<4) assert(r.sensor[k].state==R::Identity);
        else stopped(r,i,R::Changed);
        for (unsigned mode=0;mode<4;++mode) {
            Bus changed; changed.mode=mode;changed.change=i;
            stopped(changed.run(),i,R::Changed);
            if (mode!=3) assert(changed.calls==i+1);
        }
    }
}
void busErrors() {
    Bus b;
    b.fail=50; // Lite, first pass at CTRL.
    char text[512];
    auto old=b.run(false);
    assert(old.format(text,sizeof text,snprintf)>0 && strstr(text,"page=70c st=-4 applied=0"));
    for (unsigned raw=0;raw<16;++raw) {
        if ((raw&1) && raw>1) continue;
        b.raw=raw;
        assert(b.run().format(text,sizeof text,snprintf)>0 && strstr(text,"page=70c st=-4 applied=0"));
    }
    // Exercise br_read8_status itself. All three fail at their REVID
    // TYPE, so a page labelled 70c can in fact have failed on 701.
    uint32_t obs[0x6000/4]{};
    auto channel=[&](unsigned k){return obs+BR_OBS_APID_STRIDE*id[k]/4;};
    channel(0)[BR_STATUS/4]=0xa5000003;
    channel(2)[BR_STATUS/4]=0x5a000009;
    auto mapped=sample<true>(b.arb,[&](int apid,uint8_t reg,uint8_t *v,uint32_t *failure){
        return br_read8_status(obs,&b.arb,apid,reg,v,failure);
    },[](){return true;});
    assert(mapped.format(text,sizeof text,snprintf)>0 &&
           !strcmp(text,"PMALARM page=10a st=-4 fail=101/04/1 bus=03"
                        " page=70a st=-4 fail=701/04/1 bus=09 page=70c st=-4 fail=701/04/1 bus=09 applied=0"));
    for (unsigned k=0;k<5;++k)
        assert(channel(k)[BR_CMD/4]==((k==0 || k==2)?br_cmd(BR_OP_EXT_READL,4,0):0));
}
} // namespace
int main(int argc,char **argv) {
    if (argc==2) {
        Bus b; b.fail=unsigned(atoi(argv[1]));b.code=1;assert(b.fail<count);
        b.raw=(2*b.fail)&15;
        const auto result=b.run();
        stopped(result,b.fail,R::Timeout);
        checkFailure(result,b.fail,b.raw,R::Timeout);
        assert(b.calls==b.fail+1);
        stopped(b.run(),0,R::Busy);
        assert(!b.calls);
    } else {good();faults();busErrors();}
}
