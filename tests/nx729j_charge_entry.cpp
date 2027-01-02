// SPDX-License-Identifier: BSD-2-Clause-Patent
// Compile the actual charge observer against the SCPQ read allowlist.
// A pre-claim sample cannot clear, update or notify the AC source cache.
#define main scpqStandalone
#include "nx729j_scpq.cpp"
#undef main
#include "NxAdc.h"
#include "NxBcl.h"
#include "NxPmicAlarm.h"
#define NX729J_WCN 1
#include "NxFanSense.h"
#include <errno.h>
static unsigned profile=1, grants, maps, opened, drop, nxWcnStackStarted=1;
static bool awake=true, dma=true, touch=true, grant=true;
static Bus bus;
static uint32_t obs[0x6000/4];
static bool nx_touch_supply_ready() {return touch;}
namespace nx_wcn_dma {static bool ready() {return dma;}}
static bool PE_parse_boot_argn(const char *k,unsigned *v,unsigned size) {
    assert(size==sizeof *v && is(k,"nx-co"));
    *v=profile!=0;
    return true;
}
static bool PE_parse_boot_arg_str(const char *k,char *v,unsigned n) {
    assert(n==3);
    if (profile==2 && is(k,"audio")) return false;
    if (profile==3 && is(k,"adsp")) {strcpy(v,"20"); return true;}
    if (profile==4 && is(k,"nx-panel")) {strcpy(v,"3"); return true;}
    v[1]=0;
    *v=is(k,"wifi")?'5':is(k,"nx-panel")?'4':is(k,"nx-touch")?'2':
        is(k,"nx-co")?'1':is(k,"adsp")?(profile?'2':'0'):
        is(k,"nx-dma")||is(k,"nx-wcn-power")||is(k,"native-ufs-root")?'1':'0';
    return true;
}
#include "NxAdspOnline.h"
#define NX_BEFORE_CLAIM_TEST 1
#include "NxBeforeClaim.h"
static bool readyForLease() {return awake;}
extern "C" int nx_adsp_before_claim(char *p,unsigned n,nx_before_claim::Reader fn) {
    ++grants;
    if (!grant) return -EBUSY;
    return fn(p,n,readyForLease);
}
using IOOptionBits=unsigned;
constexpr unsigned kIOMapReadOnly=1,kIOMapInhibitCache=2;
constexpr unsigned kSpmiCore=1,kSpmiCnfg=2,kSpmiObs=3;
struct Map {unsigned bytes; unsigned getLength() const {return bytes;}} regions[3];
struct Window {Map *map; volatile uint32_t *va;};
static bool mapWindow(Window &w,uint64_t base,unsigned length,unsigned flags) {
    unsigned sizes[]={0x3000,0x4000,0x6000};
    uint32_t *dest[]={bus.core,bus.cfg,obs};
    assert(maps<3 && opened==maps && base==maps+1 && length==sizes[maps]);
    assert(flags==(maps==2?2u:3u) && awake && touch && dma && nxWcnStackStarted);
    regions[maps].bytes=length;
    w={&regions[maps],dest[maps]};
    ++opened; ++maps;
    return true;
}
static void release(Window &w) {
    if (w.map) {assert(maps && w.map==&regions[maps-1]); --maps;}
    w={};
}
static bool fan, railChange;
static unsigned timeOut=0;
static int fanRead(int id,uint8_t reg,uint8_t *out) {
    // LPG3, PMGPIO9 and L16B in order, with independent identities.
    constexpr uint8_t lpg[]={0x51,0x49,0x13,0x0c,0xa4,3,0x20,128,0,0xa4};
    constexpr uint8_t cfg[]={0x51,0x49,0x10,0x12,1,0,5,0,0x82,1,0x80};
    constexpr uint8_t rail[]={0x51,0x49,4,0x91,0x80,0x80,0xf0,0x0a,0x80,0x80};
    constexpr uint8_t a[]={4,5,4,5,0x46,0x41,0x42,0x44,0x45,0x46};
    constexpr uint8_t b[]={4,5,4,5,0x40,0x41,0x42,0x43,0x44,0x45,0x46};
    constexpr uint8_t c[]={4,5,4,5,8,0x46,0x40,0x41,0x46,8};
    const unsigned i=bus.calls++, j=i<20?i%10:i<42?(i-20)%11:(i-42)%10;
    assert(awake && i<62 && id==(j<2?0:i<20?767:i<42?22:398));
    assert(reg==(i<20?a:i<42?b:c)[j]);
    *out=(i<20?lpg:i<42?cfg:rail)[j];
    if (drop==bus.calls) awake=false;
    return timeOut==bus.calls ? 1 : 0;
}
static int mockRead(volatile uint32_t *va,const br_arbiter *arb,int id,uint8_t reg,uint8_t *out) {
    assert(va==obs && arb->core==bus.core && arb->cnfg==bus.cfg && !arb->ee && maps==3);
    if (railChange) {
        constexpr uint8_t offsets[]={4,5,8,0x46,0x40,0x41,0x42,0x43,8};
        constexpr uint8_t values[]={0x1c,0x11,0x87,0x80,0x44,7,0x40,7,0x8f};
        assert(id==30 && bus.calls<sizeof offsets && offsets[bus.calls]==reg);
        *out=values[bus.calls++];
        return 0;
    }
    if (fan) return fanRead(id,reg,out);
    assert(awake && bus.calls<total);
    const auto &r=pass[bus.calls++%count];
    assert(id==ids[r.page] && reg==r.reg);
    *out=r.value;
    if (drop==bus.calls) awake=false;
    return 0;
}
#define br_read8 mockRead
#include "NxAdcBridge.inc"
static nx_scpq::InputCache nxInputCache{};
static uint64_t pBootNs() {assert(!profile);return 1000000000;}
#include "nx_charge_impl.inc"
#undef br_read8

int main() {
    char line[512];
    auto sample=[&](unsigned n=sizeof line) {
        opened=grants=bus.calls=0;
        line[0]='!';
        const uint64_t before=nxInputCache.value;
        const int rc=nx_charge_status(line,n);
        assert(!maps && (!profile || before==nxInputCache.value));
        assert(rc>0?rc==int(strlen(line)):!*line);
        return rc;
    };
    nxInputCache.value=4001;
    grant=false;
    assert(nx_usb_rails_status(line,sizeof line)==-EBUSY && !opened && !bus.calls);
    grant=true;
    assert(nx_usb_rails_status(line,sizeof line)>0 && !maps && !bus.calls);
    assert(strstr(line,"rails=preclaim st=-") && strstr(line," applied=0") && nxInputCache.value==4001);
    railChange=true;
    bus.core[BR_APID_MAP/4+30]=0x6aa00;
    bus.core[BR_APID_MAP/4+31]=0x1cf00;
    const char expected[]="rails=preclaim st=-7 page=6aa l15b=0000/00/00/0/0 s6g=1c11/8f/80/0/0 "
                          "applied=0 change=status previous=87";
    for (unsigned capacity=sizeof expected-1;capacity<=sizeof expected;++capacity) {
        opened=bus.calls=0;
        const int rc=nx_usb_rails_status(line,capacity);
        if (capacity==sizeof expected) assert(rc==int(strlen(expected)) && !strcmp(line,expected));
        else assert(rc==-EOVERFLOW && !line[0]);
        assert(bus.calls==9 && !maps && nxInputCache.value==4001);
    }
    railChange=false;
    bus.calls=0;
    bus.core[BR_APID_MAP/4+30]=bus.core[BR_APID_MAP/4+31]=0;
    opened=0;
    assert(nx_usb_rails_status(line,8)==-EOVERFLOW && !line[0] && !maps);
    profile=0;
    assert(nx_usb_rails_status(line,sizeof line)==-ENOTSUP && !line[0]);
    profile=1;
    assert(sample()>0 && strstr(line,"SCPQ st=2") && bus.calls==total && grants==1);
    assert(sample(8)==-EOVERFLOW && bus.calls==total);
    for (unsigned i=0;i<5;++i) {
        grant=i!=0; touch=i!=1; dma=i!=2; awake=i!=3; nxWcnStackStarted=i!=4;
        assert(sample()==-EBUSY && grants==1 && !opened && !bus.calls);
    }
    nxWcnStackStarted=1;
    for (drop=1;drop<=total;++drop) {
        awake=true;
        assert(sample()==-EBUSY && grants==1 && bus.calls==drop && opened==3);
    }
    drop=0;awake=true;
    for (profile=2;profile<=4;++profile)
        assert(sample()==-ENOTSUP && !opened && !grants && !bus.calls);
    profile=0;
    assert(sample()>0 && bus.calls==total && !grants && nxInputCache.value!=4001);
    assert(nx_charge_status(nullptr,sizeof line)==-EINVAL && !nxInputCache.value);
    fan=true;
    memset(bus.core+BR_APID_MAP/4,0,768*sizeof(uint32_t));
    bus.core[BR_APID_MAP/4]=0x10100;
    bus.core[BR_APID_MAP/4+767]=0x1eb00;
    bus.core[BR_APID_MAP/4+22]=0x19000;
    bus.core[BR_APID_MAP/4+398]=0x1d000;
    using L=nx_fan::Lpg;
    L result{};
    assert(nx_fan_lpg_observe(nullptr,readyForLease)==-EINVAL);
    assert(nx_fan_lpg_observe(&result,nullptr)==-EINVAL);
    const auto readFan=[&](unsigned lose) {
        awake=true; opened=bus.calls=0; drop=lose;
        const int rc=nx_fan_lpg_observe(&result,readyForLease);
        assert(!maps && opened==3 && !nxInputCache.value);
        return rc;
    };
    assert(!readFan(0) && bus.calls==62 && result.state==L::Ok &&
           result.route.state==L::Ok && result.rail.state==L::Ok && result.rail.requestMv==2800);
    for (unsigned n=1;n<=62;++n) {
        assert(readFan(n)==-EBUSY && bus.calls==n && result.state==L::Busy);
        assert(result.rail.state==L::Absent && !result.rail.requestMv && !result.kind);
    }
    timeOut=12;
    assert(readFan(12)==-EBUSY && bus.calls==12);
    assert(!readFan(0) && !bus.calls && result.state==L::Busy);
}
