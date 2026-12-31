// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercise the production root query with a bounded mock of TLMM GPIO17/85.
#include <assert.h>
#include <string.h>
#include "../package/ThermalProbe.h"

static volatile uint32_t native_thermal_info[9];
static bool asleep, badProfile, online, granted;
static unsigned attempts;
static unsigned badBusArg;
static bool readSleeping() { return asleep; }
static bool PE_parse_boot_arg_str(const char *key, char *dst, int n) {
    if (badProfile && !strcmp(key, "buttons")) return false;
    const char *v = "0";
    if (!strcmp(key,"adsp") || !strcmp(key,"audio")) {
        const bool dsp=!strcmp(key,"adsp");
        if (badBusArg==(dsp?1u:2u)) return false;
        if (badBusArg==(dsp?3u:4u)) v="2";
        if (badBusArg==(dsp?5u:6u)) v="00";
    }
    if (online && !strcmp(key,"nx-co")) v="1";
    if (!strcmp(key,"buttons") || !strcmp(key,"nx-touch")) v = "2";
    if (!strcmp(key,"nx-panel")) v = "4";
    if (!strcmp(key,"wifi")) v = "5";
    if (!strcmp(key,"nx-dma") || !strcmp(key,"nx-wcn-power") || !strcmp(key,"native-ufs-root")) v = "1";
    snprintf(dst, unsigned(n), "%s", v);
    return true;
}

enum { kIOMapAnywhere = 1, kIOMapInhibitCache = 2, kIOMapReadOnly = 4 };
static unsigned live, refs, opened, fail, shortMap, pauses, action;
struct IOMemoryMap {
    uint32_t words[64];
    unsigned length;
    unsigned getLength() const { return length; }
    uintptr_t getVirtualAddress() const { return reinterpret_cast<uintptr_t>(words); }
    void release() { assert(live); --live; }
};
static bool accessories, fan;
static bool buses;
static IOMemoryMap regs[14];
static constexpr uint64_t busPages[] = {
    0xf138000,0xf139000,0xf116000,0xf117000,0xf104000,0xf105000,0xf106000,0xf107000,
    0x117000,0x11e000,0x123000,0x123100,0x123300,0x152000
};
static constexpr uint64_t accessoryAddresses[] = {
    0xf13e000,0xf13f000,0xf109000,0xf13d000,0xf108000,0xf13c000,0xf10e000
};
struct IODeviceMemory {
    unsigned i;
    static IODeviceMemory *withRange(uint64_t pa, unsigned size) {
        static IODeviceMemory mem;
        assert(!refs && opened < (buses ? 14u : accessories ? 7u : 2u) && size == 0x100);
        assert(pa == (fan ? 0xf1ae000 : buses ? busPages[opened] : accessories ? accessoryAddresses[opened] : (opened ? 0xf155000 : 0xf111000)));
        mem.i = opened++;
        ++refs;
        return &mem;
    }
    IOMemoryMap *map(unsigned flags) {
        assert(flags == (kIOMapAnywhere | kIOMapInhibitCache | kIOMapReadOnly));
        if (fail == i+1) return nullptr;
        regs[i].length = shortMap == i+1 ? 4 : 0x100;
        ++live;
        return &regs[i];
    }
    void release() { assert(refs); --refs; }
};

static void IOSleep(unsigned ms) {
    assert(ms == 10 && live == 2 && !refs);
    ++pauses;
    if (pauses != 3) return;
    if (action == 1) asleep = true;
    if (action == 2) native_thermal_info[0] = 1;
    if (action == 3) regs[0].words[0] ^= 1;
    if (action == 4) regs[1].words[1] ^= 1;
    if (action == 5) regs[0].words[1] = ~0u;
}
#define NX_BEFORE_CLAIM_TEST 1
#define NX_RUNTIME_PADS_TEST 1
#include "../package/NxTsens.h"
static bool awakeBeforeClaim() { return granted && !asleep && !native_thermal_info[0]; }
static unsigned fanReads;
extern "C" int nx_fan_lpg_observe(nx_fan::Lpg *out,bool (*ready)()) {
    assert(fan && ready() && out);
    ++fanReads;
    *out={nx_fan::Lpg::Mapping,0x101};
    if (action==1) asleep=true;
    return 0;
}
extern "C" int nx_adsp_before_claim(char *text, unsigned size, nx_before_claim::Reader reader) {
    ++attempts;
    if (!awakeBeforeClaim()) return -EBUSY;
    const int n=reader(text,size,awakeBeforeClaim);
    if (!awakeBeforeClaim()) { text[0]=0; return -EBUSY; }
    return n;
}
static bool padLive;
static unsigned padCalls,padChecks,padLoseAt;
static bool runtimeReady() { return padLive && ++padChecks!=padLoseAt; }
extern "C" int nx_adsp_observe_pads(char *s,unsigned n,nx_before_claim::Reader fn) {
    ++padCalls;
    if (!padLive) return -EBUSY;
    return fn(s,n,runtimeReady);
}

static void reset() {
    assert(!refs && !live);
    asleep = badProfile = accessories = buses = fan = false;
    badBusArg=0;
    native_thermal_info[0] = opened = fail = shortMap = pauses = action = 0;
    memset(regs, 0, sizeof regs);
    regs[0].words[0] = regs[1].words[0] = 3;
    regs[1].words[1] = 1;
}

// Reject even a read of an IRQ register or the data of a non-GPIO pin.
struct Pin {
    static unsigned count, corruptAt;
    static uint32_t bad;
    bool first;
    bool open(uint64_t pa) {
        assert(pa == 0xf111000 || pa == 0xf155000);
        first = pa == 0xf111000;
        return true;
    }
    uint32_t read(unsigned off) const {
        const unsigned step = count++ % 10;
        const bool a[] = {true,false,true,false,false,true,false,true,true,false};
        assert(first == a[step] && off == (step % 4 >= 2 ? 4u : 0u));
        if (bad) {
            assert(!off);
            return first ? 3 : bad;
        }
        if (count == corruptAt) return off ? 1u - unsigned(first) : 0x43u;
        return off ? unsigned(first) : 3u;
    }
};
unsigned Pin::count, Pin::corruptAt;
uint32_t Pin::bad;

// A window with no writes and a strict read log. Refuse even an
// IN_OUT read and inject faults in every position of both passes.
struct AccessPin {
    static unsigned mapped, reads, invalidAt, changeAt;
    unsigned index;
    bool open(uint64_t pa) {
        assert(mapped<7 && pa==accessoryAddresses[mapped]);
        index=mapped++;
        return true;
    }
    uint32_t read(unsigned offset) const {
        assert(mapped==7 && !offset && reads<14 && index==(reads<7 ? reads : 13-reads));
        ++reads;
        if (invalidAt==reads) return ~0u;
        return index | (changeAt==reads ? 0x80000000u : 0);
    }
};
unsigned AccessPin::mapped, AccessPin::reads, AccessPin::invalidAt, AccessPin::changeAt;

static void accessoryQuery() {
    reset();
    char text[512];
    accessories=true;
    assert(nx_accessory_status(nullptr,512)==-EINVAL && nx_accessory_status(text,1)==-EINVAL);
    badProfile=true;
    assert(nx_accessory_status(text,512)==-ENOTSUP && !*text && !opened);
    badProfile=false;
    asleep=true;
    assert(nx_accessory_status(text,512)==-EBUSY && !*text && !opened);
    asleep=false;
    native_thermal_info[0]=1;
    assert(nx_accessory_status(text,512)==-EBUSY && !*text && !opened);
    for (unsigned i=1;i<=7;++i) {
        reset(); accessories=true; fail=i;
        assert(nx_accessory_status(text,512)==-EIO && !*text && opened==i && !live && !refs);
        reset(); accessories=true; shortMap=i;
        assert(nx_accessory_status(text,512)==-EIO && !*text && opened==i && !live && !refs);
    }
    reset(); accessories=true;
    for (unsigned i=0;i<7;++i) regs[i].words[0]=0x80001800u+i;
    const int n=nx_accessory_status(text,512);
    assert(n>0 && n==int(strlen(text)) && !refs && !live && !pauses);
    assert(!strcmp(text,"ACCESSORY st=stable gpio62=80001800 gpio63=80001801 gpio9=80001802 "
                        "gpio61=80001803 gpio8=80001804 gpio60=80001805 gpio14=80001806 applied=0"));
    puts(text);
    reset(); accessories=true;
    assert(nx_accessory_status(text,4)==-EOVERFLOW && !*text && !refs && !live);
    auto run=[&](unsigned invalidAt,unsigned changeAt,unsigned busyAt) {
        AccessPin::mapped=AccessPin::reads=0;
        AccessPin::invalidAt=invalidAt; AccessPin::changeAt=changeAt;
        return nx_game::accessoryStatus<AccessPin>(text,512,[&]() {
            return AccessPin::reads==busyAt;
        });
    };
    for (unsigned i=1;i<=14;++i) {
        assert(run(i,0,15)==-EIO && !*text && AccessPin::reads==i);
        assert(run(0,0,i)==-EBUSY && !*text && AccessPin::reads==i);
        if (i>7) {
            assert(run(0,i,15)>0 && AccessPin::reads==i && strstr(text,"st=changed") &&
                   strstr(text,"after=8000000") && !strstr(text,"st=stable"));
            puts(text);
        }
    }
}

static void triggers() {
    using namespace nx_game;
    static_assert(signedQ10(0xffffffff)==-1 && signedQ10(0x80000000)==-2097152 &&
                  signedQ10(0x7fffffff)==2097151);
    for (unsigned side=0;side<2;++side) {
        const Route ref = side ? Route{0x98c000,0x13,63,0} : Route{0x880000,0x12,62,0};
        assert(match(motor[side],side ? Route{0x990000,0x5a,8,60} : Route{0x994000,0x5a,9,61}));
        assert(!match(motor[side],motor[1-side]));
        unsigned calls=0, shortAt=0;
        uint32_t values[]={0x20226205,0x101,0x101,0x1234u<<10,0xfffff800,0x101,0x101,0x20226205};
        auto read = [&](Route dev, const uint8_t *index, uint8_t *out) {
            const unsigned regs[]={0xff00,0x1a00,0x1a18,0x1a80,0x1a84,0x1a18,0x1a00,0xff00};
            assert(calls<8 && match(dev,ref));
            assert(regs[calls]==(unsigned(index[0])<<8|index[1]));
            for (unsigned i=0;i<4;++i) out[i]=uint8_t(values[calls]>>(24-8*i));
            return ++calls==shortAt ? 3 : 4;
        };
        assert(sampleShoulder(2,ref,read).state==Shoulder::Unavailable);
        assert(sampleShoulder(side,shoulder[1-side],read).state==Shoulder::Unavailable);
        assert(sampleShoulder(side,motor[side],read).state==Shoulder::Unavailable && !calls);
        for (unsigned i=0;i<4;++i) {
            calls=0;
            values[2]=values[5]=(i&1)|((i&2)<<7);
            auto result=sampleShoulder(side,ref,read);
            if (i==2) { assert(result.state==Shoulder::Invalid && !result.stage); continue; }
            assert(calls==8 && result.state==Shoulder::Ok && result.stage==(i>=2 ? 2 : i));
            assert(result.baseline==0x1234 && result.diff==-2);
        }
        for (unsigned i=1;i<=8;++i) {
            calls=0; shortAt=i;
            assert(sampleShoulder(side,ref,read).state==Shoulder::Unavailable && calls==i);
        }
        calls=shortAt=0; values[2]=0;
        assert(sampleShoulder(side,ref,read).state==Shoulder::Changed);
        calls=0; values[2]=values[5]=~0u;
        assert(sampleShoulder(side,ref,read).state==Shoulder::Invalid);
        calls=0; values[2]=values[5]=0; values[6]=0xff01;
        assert(sampleShoulder(side,ref,read).state==Shoulder::Changed);
        calls=0; values[1]=0xff01;
        assert(sampleShoulder(side,ref,read).state==Shoulder::Ok);
        for (unsigned i=0;i<256;++i) if (i!=1) {
            calls=0; values[1]=0xff00|i;
            assert(sampleShoulder(side,ref,read).state==Shoulder::Unconfigured && calls==2);
        }
        calls=0; values[1]=~0u;
        assert(sampleShoulder(side,ref,read).state==Shoulder::Invalid && calls==2);
        values[1]=values[6]=0x101;
        const unsigned wrong[]={0,~0u,0x20226203,0x20226208,0x05622220,0x20001f00,0x001f0020};
        for (auto value : wrong) {
            calls=0; values[0]=0x20226205; values[7]=value;
            assert(sampleShoulder(side,ref,read).state==Shoulder::Identity && calls==8);
            calls=0; values[0]=value;
            assert(sampleShoulder(side,ref,read).state==Shoulder::Identity && calls==1);
        }
    }
}

struct Pad {
    static unsigned windows,reads,invalidAt,changeAt,irrelevant;
    uint64_t pa=0;
    bool open(uint64_t p) {
        assert(windows<14 && p==busPages[windows++]); pa=p; return true;
    }
    uint32_t read(unsigned off) {
        static const uint64_t order[]={0x152010,0x152008,0x1233d4,0x1233d0,0x1233cc,0x123004,
            0x11e004,0x123140,0x123144,0x117058,0x117074,0x117090};
        const unsigned k=reads<20?reads:39-reads;
        assert(windows==14 && reads<40 && pa+off==(k<8?busPages[k]:order[k-8]));
        ++reads;
        if (invalidAt==reads) return UINT32_MAX;
        if (changeAt==reads) return k<8?0x800u:k==8?8u:k==9?128u:0x80000000u;
        if (irrelevant==reads && k>=8) return k==8?0x400u:k==9?0x1000u:2u;
        return 0;
    }
};
unsigned Pad::windows,Pad::reads,Pad::invalidAt,Pad::changeAt,Pad::irrelevant;

static void busQuery() {
    char text[512];
    reset(); buses=true;
    assert(nx_buses_status(nullptr,512)==-EINVAL && nx_buses_status(text,1)==-EINVAL);
    badProfile=true;
    assert(nx_buses_status(text,512)==-ENOTSUP && !*text && !opened);
    badProfile=false;
    for (badBusArg=1;badBusArg<=6;++badBusArg)
        assert(nx_buses_status(text,512)==-ENOTSUP && !*text && !opened);
    for (unsigned i=1;i<=14;++i) {
        reset(); buses=true; fail=i;
        assert(nx_buses_status(text,512)==-EIO && !*text && opened==i && !live && !refs);
        reset(); buses=true; shortMap=i;
        assert(nx_buses_status(text,512)==-EIO && !*text && opened==i && !live && !refs);
    }
    reset(); buses=true;
    assert(nx_buses_status(text,4)==-EOVERFLOW && !*text && !live && !refs);
    for (unsigned i=0;i<=10;++i) {
        reset(); buses=true;
        for (unsigned k=0;k<8;++k) regs[k].words[0]=7;
        regs[13].words[4]=0x41f;
        regs[13].words[2]=0xf180;
        constexpr unsigned page[]={12,12,12,10,9,11,11,8,8,8};
        constexpr unsigned offset[]={0xd4,0xd0,0xcc,4,4,0x40,0x44,0x58,0x74,0x90};
        if (i<10) regs[page[i]].words[offset[i]/4]=0x80000002u;
        int n=nx_buses_status(text,512);
        assert(n>0 && n==int(strlen(text)) && !live && !refs && !pauses && opened==14);
        char expected[64];
        const unsigned mask=i<5?14:i<7?1:i<10?15^(1u<<(i-6)):15;
        snprintf(expected,sizeof expected,"votes=3ff off=%03x mux=f gates=%x applied=0",i<10?1u<<i:0,mask);
        assert(strstr(text,expected)); puts(text);
    }
    for (unsigned v=0;v<65536;++v)
        assert(nx_pads::matchesPad(v)==(v==7 || v==0x1807 || v==0x2007 || v==0x3807));
    auto run=[&](unsigned invalid,unsigned change,unsigned busy,unsigned irrelevant=0) {
        Pad::windows=Pad::reads=0; Pad::invalidAt=invalid; Pad::changeAt=change; Pad::irrelevant=irrelevant;
        unsigned checks=0;
        return nx_pads::snapshot<Pad>(text,512,[&](){ return ++checks==busy; });
    };
    for (unsigned k=1;k<=55;++k) {
        assert(run(0,0,k)==-EBUSY && !*text && Pad::reads==(k<=14?0:k-15));
        if (k<=40) {
            assert(run(k,0,0)==-EIO && !*text && Pad::reads==k);
            assert(run(0,k,0)==-EBUSY && !*text);
            assert(run(0,0,0,k)>0 && Pad::reads==40 && strstr(text,"votes=000 off=000 mux=0 gates=0"));
        }
    }
}

static void adcQuery() {
    char text[512]{};
    reset();
    auto observer=[](char *s,unsigned cap,bool (*ready)()) {
        assert(ready() && cap==512);
        ++opened;
        if (action==1) asleep=true;
        if (action==2) native_thermal_info[0]=1;
        assert(ready()==(action==0));
        return snprintf(s,cap,"ADC");
    };
    auto run=[&]() { return nx_tsens::monitorStatus(text,sizeof text,observer); };
    assert(nx_bcl_status(nullptr,512)==-EINVAL && nx_bcl_status(text,1)==-EINVAL);
    assert(nx_bcl_status(text,sizeof text)==-ENOTSUP && !opened && !*text);
    assert(nx_supply_status(nullptr,512)==-EINVAL && nx_supply_status(text,1)==-EINVAL);
    assert(nx_supply_status(text,sizeof text)==-ENOTSUP && !opened && !*text);
    assert(nx_adc_status(nullptr,512)==-EINVAL && nx_adc_status(text,1)==-EINVAL);
    assert(nx_adc_status(text,sizeof text)==-ENOTSUP && !opened && !*text);
    badProfile=true;
    assert(run()==-ENOTSUP && !*text && !opened);
    for (unsigned i=1;i<=6;++i) {
        reset(); badBusArg=i;
        assert(run()==-ENOTSUP && !*text && !opened);
    }
    for (unsigned i=1;i<=2;++i) {
        reset(); action=i;
        assert(run()==-EBUSY && !*text && opened==1);
        assert(run()==-EBUSY && !*text && opened==1);
    }
    reset();
    assert(run()==3 && !strcmp(text,"ADC") && opened==1);
    reset();
    // Merely finding adsp=2 must not authorize an observer. The exact
    // profile and a lease from the ADSP owner are separate requirements.
    badBusArg=3;
    assert(run()==-ENOTSUP && !attempts && !opened);
    online=true;
    assert(run()==-EBUSY && attempts==1 && !opened);
    granted=true;
    assert(run()==3 && !strcmp(text,"ADC") && attempts==2 && opened==1);
    assert(!nx_ac_profile());
    action=1;
    assert(run()==-EBUSY && !*text && attempts==3 && opened==2);
    reset(); badBusArg=3; buses=true;
    assert(nx_buses_status(text,sizeof text)>0 && attempts==4 && opened==14 && !live && !refs);
    reset(); badBusArg=3; buses=true; granted=false;
    assert(nx_buses_status(text,sizeof text)==-EBUSY && !*text && !opened && attempts==5);
    padLive=true; padCalls=0;
    assert(run()==-EBUSY && !*text && !opened && !padCalls); // No ADC access.
    assert(nx_buses_status(text,sizeof text)>0 && opened==14 && padCalls==1 && !refs && !live);
    for (padLoseAt=1;padLoseAt<=55;++padLoseAt) {
        reset(); badBusArg=3; buses=true; padChecks=0;
        assert(nx_buses_status(text,sizeof text)==-EBUSY && !*text && !live && !refs);
        assert(padChecks==padLoseAt && opened==(padLoseAt<=14 ? padLoseAt-1 : 14));
    }
    padLive=false;
    online=false;
    reset();
}

static void fanQuery() {
    for (unsigned i=0;i<4;++i) {
        reset(); online=fan=true;badBusArg=3;
        granted=i!=0; action=i==2;fanReads=0;
        regs[0].words[0]=i==3 ? ~0u : 0x801;
        char text[512];
        const int n=nx_fan_status(text,sizeof text);
        assert(!live && !refs && opened==1 && fanReads==unsigned(i==1 || i==2));
        if (i==2) assert(n==-EBUSY && !*text);
        else if (i==3) assert(n==-EIO && !*text);
        else {
            assert(n>0 && strstr(text,"FAN st=egpio") && strstr(text,"level=na") && strstr(text,"rpm=na"));
            assert(bool(strstr(text,"lpg=-2 page=101"))==(i==1));
        }
    }
    reset(); online=granted=false;
}
static unsigned emitted;
static bool badHid;
static int sendEdge(unsigned edge) {
    assert(edge==1 || edge==2);
    // Reentrant disable cannot unmap a pad in the middle of an edge.
    assert(nx_game_enable(0)==-EBUSY);
    emitted=10*emitted+edge;
    return badHid ? -EIO : 0;
}
static void gameBinding() {
    reset();
    assert(!nx_game_enable(-1) && nx_game_enable(2)==-EINVAL);
    nx_game_tick(100,true,sendEdge);
    assert(!opened && !emitted);
    for (unsigned i=1;i<=2;++i) {
        reset();fail=i;
        assert(nx_game_enable(1)==-EIO && !live && !refs);
        reset();shortMap=i;
        assert(nx_game_enable(1)==-EIO && !live && !refs);
    }
    reset();badProfile=true;
    assert(nx_game_enable(1)==-ENOTSUP && !opened);
    reset();asleep=true;
    assert(nx_game_enable(1)==-EBUSY && !opened);
    reset();regs[1].words[1]=0;
    assert(nx_game_enable(1)==-EBUSY && !live);
    reset();regs[0].words[0]=0x801;
    assert(nx_game_enable(1)==-EBUSY && !live);
    reset();
    assert(!nx_game_enable(1) && !nx_game_enable(1) && live==2 && opened==2);
    assert(nx_game_enable(-1)==1 && !emitted);
    uint64_t ms=0;
    auto hold=[&](unsigned dir,unsigned n,bool allowed=true) {
        regs[0].words[1]=dir==2;
        regs[1].words[1]=dir==1;
        for (unsigned i=0;i<n;++i) nx_game_tick(ms+=10,allowed,sendEdge);
    };
    hold(1,100);hold(2,5);hold(1,1);hold(0,2);hold(2,5);
    assert(!emitted && !pauses && live==2);
    hold(2,1);assert(emitted==2);
    hold(2,100);hold(0,4);hold(1,10);hold(1,50);assert(emitted==21);
    hold(2,4);hold(2,1,false);hold(2,8);assert(emitted==21);
    asleep=true;hold(1,15);asleep=false;hold(1,10);assert(emitted==21);
    ms+=100;hold(2,6);ms=10;hold(1,10);assert(emitted==21);
    hold(0,26);hold(2,6);assert(emitted==21);
    hold(1,6);assert(emitted==211);
    regs[1].words[0]=0x43;
    hold(1,1);
    assert(!nx_game_enable(-1) && !live && !refs);
    reset();
    assert(!nx_game_enable(1));
    badHid=true;
    hold(1,10);hold(2,20);hold(1,12);
    assert(!nx_game_enable(-1) && !live && emitted==2112);
    badHid=false;
    reset();assert(!nx_game_enable(1));hold(2,9);
    assert(!nx_game_enable(0) && !live && !refs);
    hold(1,40);assert(emitted==2112);
}
int main() {
    gameBinding();
    adcQuery();
    fanQuery();
    accessoryQuery();
    busQuery();
    triggers();
    char text[128];
    reset();
    assert(nx_game_status(nullptr,128) == -EINVAL && nx_game_status(text,1) == -EINVAL);
    badProfile = true;
    assert(nx_game_status(text,128) == -ENOTSUP && !*text);
    badProfile = false;
    asleep = true;
    assert(nx_game_status(text,128) == -EBUSY && !*text);
    asleep = false;
    native_thermal_info[0] = 1;
    assert(nx_game_status(text,128) == -EBUSY && !*text && !opened);
    for (unsigned k = 1; k <= 2; ++k) {
        reset();
        fail = k;
        assert(nx_game_status(text,128) == -EIO && !*text && !pauses);
        reset();
        shortMap = k;
        assert(nx_game_status(text,128) == -EIO && !*text && !pauses);
    }
    for (unsigned a = 0; a < 4; ++a) for (unsigned b = 0; b < 4; ++b) {
        reset();
        regs[0].words[1] = a;
        regs[1].words[1] = b;
        const int n = nx_game_status(text,128);
        assert(n > 0 && n == int(strlen(text)) && pauses == 5 && opened == 2);
        const char *expected = !((a ^ b) & 1) ? "GAME st=equal pos=unknown" :
            a & 1 ? "GAME st=ok pos=down gpio17=1 gpio85=0" : "GAME st=ok pos=up gpio17=0 gpio85=1";
        assert(strstr(text, expected) == text && strstr(text," cfg17=003 cfg85=003"));
    }
    for (unsigned k = 1; k <= 5; ++k) {
        reset();
        action = k;
        const int n = nx_game_status(text,128);
        assert(pauses == 3);
        if (k <= 2) assert(n == -EBUSY && !*text);
        else assert(n > 0 && strstr(text, "pos=unknown gpio17=na gpio85=na") &&
                    strstr(text, k == 5 ? "st=invalid" : "st=changed"));
    }
    reset();
    assert(nx_game_status(text,4) == -EOVERFLOW && !*text && !refs && !live);
    for (unsigned cfg = 0; cfg < 65536; ++cfg) {
        const bool tlmm = ((cfg>>11)&3)==0 || ((cfg>>11)&3)==3;
        const bool pull = !(cfg&8192) || (cfg&3)==3;
        assert(nx_game::input(cfg) == (!(cfg & 0xc63cu) && tlmm && pull));
    }
    reset();
    regs[0].words[0]=0x1803; regs[1].words[0]=0x39c3;
    assert(nx_game_status(text,128)>0 && strstr(text,"st=ok pos=up") && strstr(text,"cfg17=1803 cfg85=39c3"));
    auto pause = [](unsigned ms) { assert(ms == 10); return true; };
    const unsigned bad[]={7,0x803,0x1003,0x2001,0x1a03,0x80000003};
    for (unsigned cfg : bad) {
        Pin::count=0; Pin::bad=cfg;
        assert(nx_game::sample<Pin>(pause).state == nx_game::State::Config && Pin::count == 2);
    }
    Pin::bad=0;
    for (unsigned k = 0; k <= 60; ++k) {
        Pin::count = 0;
        Pin::corruptAt = k;
        const auto result = nx_game::sample<Pin>(pause);
        assert(result.state == (k ? nx_game::State::Changed : nx_game::State::Ok));
        if (!k) assert(Pin::count == 60);
    }
    return 0;
}
