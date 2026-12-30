// SPDX-License-Identifier: BSD-2-Clause-Patent
// Compile the actual charge observer against the SCPQ read allowlist.
// A pre-claim sample cannot clear, update or notify the AC source cache.
#define main scpqStandalone
#include "nx729j_scpq.cpp"
#undef main
#include "NxAdc.h"
#include "NxBcl.h"
#include "NxPmicAlarm.h"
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
static int mockRead(volatile uint32_t *va,const br_arbiter *arb,int id,uint8_t reg,uint8_t *out) {
    assert(va==obs && arb->core==bus.core && arb->cnfg==bus.cfg && !arb->ee && maps==3);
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
}
