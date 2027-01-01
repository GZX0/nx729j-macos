// SPDX-License-Identifier: BSD-2-Clause-Patent
// Run the production NX729J query with read-only, explicitly bounded MMIO.
#include <cassert>
#include <cstring>
#include "../package/ThermalProbe.h"

static volatile uint32_t native_thermal_info[9];
static bool asleep;
static bool readSleeping() { return asleep; }
static const char *overrideKey, *overrideValue;
static bool PE_parse_boot_arg_str(const char *key, char *dst, int n) {
    const char *v = "0";
    if (!strcmp(key,"buttons") || !strcmp(key,"nx-touch")) v = "2";
    if (!strcmp(key,"nx-panel")) v = "4";
    if (!strcmp(key,"wifi")) v = "5";
    if (!strcmp(key,"nx-dma") || !strcmp(key,"nx-wcn-power") || !strcmp(key,"native-ufs-root")) v = "1";
    if (overrideKey && !strcmp(key,overrideKey)) v = overrideValue;
    if (!v) return false;
    snprintf(dst, unsigned(n), "%s", v);
    return true;
}

enum { kIOMapAnywhere = 1, kIOMapInhibitCache = 2, kIOMapReadOnly = 4 };
static unsigned mapped, live, refs, fail, shortMap;
struct IOMemoryMap {
    uint32_t words[0x330/4];
    unsigned length;
    unsigned getLength() const { return length; }
    uintptr_t getVirtualAddress() const { return reinterpret_cast<uintptr_t>(words); }
    void release() { assert(live); --live; }
};
static IOMemoryMap regs[13];
struct IODeviceMemory {
    unsigned i;
    static IODeviceMemory *withRange(uint64_t pa, unsigned size) {
        static IODeviceMemory mem;
        assert(!refs && live < 3);
        if (pa>=0x17d91000 && pa<=0x17d93000) {
            assert(!(pa&4095) && size==0x330 && !live);
            mem.i=10+unsigned((pa-0x17d91000)/4096);
            ++refs;
            return &mem;
        }
        assert(size==0x100);
        const uint64_t allowed[] = {0xc222000,0xc223000,0xc224000,0xc271000,0xc272000,0xc273000,0xf1ae000,
                                    0xf10b000,0xf15a000,0xf15b000};
        for (unsigned i = 0; i < 10; ++i) if (pa == allowed[i]) {
            ++refs;
            mem.i = i;
            return &mem;
        }
        assert(false);
        return nullptr;
    }
    IOMemoryMap *map(unsigned flags) {
        assert(flags == (kIOMapAnywhere | kIOMapInhibitCache | kIOMapReadOnly));
        mapped |= 1u << i;
        if (fail & (1u << i)) return nullptr;
        regs[i].length = (shortMap & (1u << i)) ? 0x40 : i<10 ? 0x100 : 0x330;
        ++live;
        return &regs[i];
    }
    void release() { assert(refs); --refs; }
};
static void IOSleep(unsigned) { assert(false); }
#include "../package/NxTsens.h"

static uint32_t word(int dC) { return THERMAL_STATUS_VALID | (uint32_t(dC) & 0xfffu); }
static void setup() {
    assert(!live && !refs);
    memset(regs, 0, sizeof regs);
    mapped = fail = shortMap = 0;
    for (unsigned c = 0; c < 3; ++c) {
        regs[c].words[0] = 0x20010000;
        regs[c].words[1] = 1u | (0xffffu << 3);
        for (unsigned i = 0; i < 16; ++i)
            regs[c+3].words[0xa0 / 4+i] = word(300 + 100 * c + i);
    }
}

// Check the exact offsets, retry limit and firmware race handling.
struct CheckedWindow {
    bool control = false;
    static unsigned count, ctrlReads;
    static uint32_t early;
    static bool change;
    bool open(uint64_t pa) {
        assert(pa == 0xc224000 || pa == 0xc273000);
        control = pa == 0xc224000;
        return true;
    }
    uint32_t read(unsigned offset) const {
        if (control) {
            if (!offset) return 0x20000000;
            assert(offset == 4);
            ++ctrlReads;
            return (change && ctrlReads == 2) ? 0 : (1u | (1u << (8 + 3)));
        }
        assert(offset == 0xa0 + 4*8);
        ++count;
        return count == 3 ? word(603) : early;
    }
};
unsigned CheckedWindow::count, CheckedWindow::ctrlReads;
uint32_t CheckedWindow::early=500;
bool CheckedWindow::change;

struct SwitchWindow {
    unsigned i=0, n=0, sample=0;
    static unsigned flip;
    bool open(uint64_t addr) {
        i=unsigned((addr-0xf100000)/4096);
        assert(i==11 || i==90 || i==91);
        return true;
    }
    uint32_t read(unsigned off) {
        assert(off==0 || off==4);
        if (!off) {
            ++n;
            if (flip==1 && i==11 && n==2) return 1;
            if (flip==2 && i==91 && n==3) return 0x201;
            return i==11 ? 0 : 0x200;
        }
        ++sample;
        return flip==3 && i==90 && sample==2 ? 2u : 0u;
    }
};
unsigned SwitchWindow::flip;

static void dpSwitch() {
    char text[512];
    setup();
    overrideKey="dp"; overrideValue="1";
    assert(nx_dp_switch_status(text,512)==-ENOTSUP && !mapped);
    overrideKey="audio";
    assert(nx_dp_switch_status(text,512)==-ENOTSUP && !mapped);
    asleep=true; overrideKey=nullptr;
    assert(nx_dp_switch_status(text,512)==-EBUSY && !mapped);
    asleep=false;
    overrideKey="dp"; overrideValue=nullptr;
    regs[7].words[1]=1; regs[8].words[0]=0x200; regs[8].words[1]=2;
    regs[9].words[0]=0x1a03; regs[9].words[1]=1;
    assert(nx_dp_switch_status(text,512)>0 && mapped==0x380 && !refs && !live);
    assert(!strcmp(text,"DPSW st=stable cfg11=00000000 cfg90=00000200 cfg91=00001a03 in11=1 en_latch=1 mode_latch=0 aux_latch=isolated applied=0"));
    puts(text);
    regs[8].words[1]=0;
    assert(nx_dp_switch_status(text,512)>0 && strstr(text,"aux_latch=normal"));
    puts(text);
    regs[9].words[1]=2; regs[7].words[0]=4;
    assert(nx_dp_switch_status(text,512)>0 && strstr(text,"in11=na") && strstr(text,"aux_latch=reverse"));
    puts(text);
    assert(nx_dp_switch_status(text,8)==-EOVERFLOW && !*text && !live);
    regs[7].words[0]=4; regs[8].words[0]=0xa00; regs[9].words[0]=0x2201;
    for (unsigned i=7;i<10;++i) regs[i].words[1]=~0u;
    assert(nx_dp_switch_status(text,512)>0 && strstr(text,"st=partial") &&
           strstr(text,"in11=na en_latch=na mode_latch=na aux_latch=unknown"));
    puts(text);
    regs[7].words[0]=0;
    assert(nx_dp_switch_status(text,512)==-EIO && !*text && !refs && !live);
    regs[7].words[1]=0;
    shortMap=1u<<9;
    assert(nx_dp_switch_status(text,512)==-EIO && !*text && !refs && !live);
    for (unsigned i=1;i<=3;++i) {
        SwitchWindow::flip=i;
        assert(nx_dp_switch::snapshot<SwitchWindow>(text,512,[](){return false;})>0);
        assert(!strcmp(text,"DPSW st=changed applied=0"));
        puts(text);
    }
    overrideKey=nullptr;
}

static void zones() {
    char text[512];
    for (unsigned c=0;c<3;++c) {
        for (unsigned s=0;s<(c==2?9u:16u);++s) {
            // Each enabled channel independently, including banks with
            // only AOSS/CPUSS and no CPU core or GPU available.
            setup();
            for (unsigned i=0;i<3;++i) regs[i].words[1]=1;
            regs[c].words[1]|=1u<<(s+3);
            regs[c+3].words[40+s]=word(700+c*100+s)|(1u<<18);
            assert(nx_tsens_status(text,512)>0 && !live && !refs && strstr(text,"st=partial"));
            puts(text);
        }
    }
    for (int t=-400;t<=1500;t+=1900) {
        setup();
        for (unsigned c=0;c<3;++c) for (unsigned s=0;s<16;++s)
            regs[3+c].words[40+s]=word(t)|(1u<<20);
        const int n=nx_tsens_status(text,sizeof text);
        assert(n>0 && n<512 && int(strlen(text))==n && strstr(text,"alarm=ffff/ffff/1ff"));
        puts(text);
        assert(nx_tsens_status(text,unsigned(n))==-EOVERFLOW && !*text && !live && !refs);
        assert(nx_tsens_status(text,unsigned(n+1))==n);
    }
    setup();
    regs[0].words[1]=regs[1].words[1]=1u;
    regs[2].words[1]=1u|(0xfe00u<<3);
    assert(nx_tsens_status(text,sizeof text)==-EIO && !*text && mapped==7 && !refs && !live);
}

static void epss() {
    setup();
    char text[416];
    assert(nx_epss_status(nullptr,sizeof text)==-EINVAL && nx_epss_status(text,1)==-EINVAL);
    const char *keys[]={"cpufreq","cpufreq-boost","thermal","platform-sleep"};
    for (const char *key : keys) {
        overrideKey=key; overrideValue="1";
        assert(nx_epss_status(text,sizeof text)==-ENOTSUP && !mapped);
    }
    overrideKey=nullptr; asleep=true;
    assert(nx_epss_status(text,sizeof text)==-EBUSY && !mapped);
    asleep=false;
    for (unsigned d=0;d<3;++d) {
        auto r=regs[10+d].words;
        r[0]=1; r[0x20/4]=50+d; r[0xb0/4]=d!=0;
        r[0x100/4]=0;
        for (unsigned j=1;j<4;++j) r[0x100/4+j]=0x40030000u+20*j;
        r[0x110/4]=r[0x10c/4];
        r[0x320/4]=2; r[0x324/4]=3; r[0x328/4]=1; r[0x32c/4]=0;
    }
    const int n=nx_epss_status(text,sizeof text);
    assert(n>0 && unsigned(n)==strlen(text) && mapped==0x1c3f && !live && !refs);
    assert(strstr(text,"epss=complete cpu_dc=403/312/315 alarm=0/0/0 writes=0"));
    assert(strstr(text,"d0=ok levels=4 top_khz=1152000 voters=1 req_khz=768000/768000 lmh_khz=960000/960000"));
    assert(strstr(text,"d1=ok levels=4 top_khz=1152000 voters=4 req_khz=300000/1152000 lmh_khz=979200/979200"));
    assert(strstr(text,"d2=ok levels=4 top_khz=1152000 voters=1 req_khz=768000/768000 lmh_khz=998400/998400"));
    assert(nx_epss_status(text,n)==-EOVERFLOW && !*text && !live && !refs);
    assert(nx_epss_status(text,n+1)==n);
    regs[10].words[0]=0;
    shortMap=1u<<11;
    assert(nx_epss_status(text,sizeof text)>0 && strstr(text,"epss=partial") && strstr(text,"d0=off") &&
        strstr(text,"d1=na") && strstr(text,"d2=ok"));
    fail=7u<<10;
    assert(nx_epss_status(text,sizeof text)==-EIO && !*text && !live && !refs);
    mapped=fail=shortMap=0;
    regs[5].words[40]=0;
    assert(nx_epss_status(text,sizeof text)==-EIO && !*text && !(mapped&~63u));
    assert(!live && !refs);
    // Verify every read, including the last row and the four per-core
    // requests. Failures must not be hidden by another load.
    for (unsigned fault=0;fault<11;++fault) {
        unsigned calls=0, first=0, enabled=0, vote=0, state=0;
        const auto run=[&](unsigned failAt) {
            calls=first=enabled=vote=state=0;
            return nx_epss::inspect(1,[&](unsigned off,uint32_t &v) {
                if (++calls==failAt) return false;
                if (off==0) v=++enabled==2 && fault==1 ? 0 : 1;
                else if (off==0xb0) v=fault==8 ? ~0u : 1;
                else if (off==0x20) v=56+(++state);
                else if (off>=0x320 && off<=0x32c) v=++vote==5 && fault==2 ? 1 :
                    fault==3 ? 40 : fault==7 ? 39 : 2;
                else {
                    assert(off>=0x100 && off<=0x19c && !(off&3));
                    const auto j=(off-0x100)/4;
                    v=0x40030000u+20+j*3;
                    if (!j && ++first==2 && fault==4) v^=0x10000u;
                    if (j==7 && fault==5) v=0x40030014u;
                    if (j==7 && fault==6) v=0x40030000u;
                    if (j==39 && fault==7) v-=3;
                    if (j==39 && fault==9) v=0x400300fe;
                    if (fault==10) v=0;
                }
                return true;
            });
        };
        const auto r=run(0);
        if (!fault) {
            assert(r.status==nx_epss::Ready && r.levels==40 && r.first!=r.last && r.lo==r.hi);
            const unsigned total=calls;
            for (unsigned j=1;j<=total;++j)
                assert(run(j).status==nx_epss::Missing && calls==j);
        } else if (fault==2) assert(r.status==nx_epss::Changed && !r.lo && !r.hi);
        else assert(r.status==nx_epss::Missing);
    }
}
static void portThermals() {
    setup();
    asleep=true;
    assert(nx_usb_thermals()==-EBUSY && !mapped);
    asleep=false;
    overrideKey="thermal"; overrideValue="1";
    assert(nx_usb_thermals()==-ENOTSUP && !mapped);
    overrideKey=nullptr;
    assert(!nx_usb_thermals() && mapped==63 && !refs && !live);
    for (unsigned i=0;i<6;++i) {
        setup(); fail=1u<<i;
        assert(nx_usb_thermals()==-EIO && !refs && !live);
        fail=0; shortMap=1u<<i;
        assert(nx_usb_thermals()==-EIO && !refs && !live);
    }
    for (unsigned c=0;c<3;++c) for (unsigned n=0;n<nx_tsens::slots[c];++n) {
        setup();
        auto &slot=regs[c+3].words[40+n];
        slot=word(849);
        assert(!nx_usb_thermals());
        slot=word(850);
        assert(nx_usb_thermals()==1);
        for (unsigned shift=18;shift<=20;++shift) {
            slot=word(550)|(1u<<shift); assert(nx_usb_thermals()==1);
        }
        slot=~0u;
        assert(nx_usb_thermals()==-EIO && !live && !refs);
        slot=0;
        assert(nx_usb_thermals()==-EIO);
    }
    setup();
    regs[4].words[40]=word(900); fail=1;
    assert(nx_usb_thermals()==1 && !live && !refs);
}
int main() {
    epss();
    portThermals();
    dpSwitch();
    zones();
    char text[512];
    setup();
    assert(nx_tsens_status(nullptr,512) == -EINVAL);
    assert(nx_tsens_status(text,1) == -EINVAL);
    const char *keys[] = {"buttons","nx-touch","nx-panel","wifi","nx-dma","nx-wcn-power","native-ufs-root",
        "thermal","thermal-level","cpufreq","cpufreq-boost","board-clock","platform-sleep","dpu-scanout",
        "memory-outside","usb","cam"};
    for (auto key : keys) {
        overrideKey = key;
        const char *bad[] = {nullptr, "9", "00", "0x0", "", "4294967296"};
        for (auto value : bad) {
            overrideValue = value;
            assert(nx_tsens_status(text,512) == -ENOTSUP && !*text);
            assert(nx_fan_status(text,512) == -ENOTSUP && !*text);
        }
    }
    overrideKey = nullptr;
    asleep = true;
    assert(nx_tsens_status(text,512) == -EBUSY);
    assert(nx_fan_status(text,512) == -EBUSY);
    asleep = false;
    native_thermal_info[0] = 2;
    assert(nx_tsens_status(text,512) == -EBUSY);
    native_thermal_info[0] = 0;
    assert(!mapped);
    regs[6].words[0]=0x1c3;
    regs[6].words[1]=1;
    assert(nx_fan_status(text,512)>0 && mapped==64 && !refs && !live);
    assert(strstr(text,"level=1") && strstr(text,"rpm=na"));
    shortMap=64;
    assert(nx_fan_status(text,512)<0 && !refs && !live);
    setup();
    regs[3].words[40+12] |= 1u << 19;
    const int n = nx_tsens_status(text,512);
    assert(n > 0 && n == int(strlen(text)) && n < 512 && mapped == 63);
    assert(strstr(text,"TSENS st=ok units=dC cpu=403 gpu=508 cpu0_2=403 cpu3_6=312 cpu7=315 ddr=409"));
    assert(strstr(text,"mapped=7 ready=7 valid=ffff/ffff/1ff enabled=ffff/ffff/1ff alarm=1000/0/0"));
    assert(strstr(text,"cpu0=401 fan_curve=0/0 applied=0"));
    puts(text);
    // A warmer CPU1 must not promote the CPU0 fan curve.
    regs[4].words[40+2] = word(901);
    regs[4].words[40+1] = word(551);
    assert(nx_tsens_status(text,512)>0 && strstr(text,"cpu0=551 fan_curve=1/2 applied=0") &&
           strstr(text,"cpu0_2=901"));
    regs[4].words[40+1] = ~0u;
    assert(nx_tsens_status(text,512)>0 && strstr(text,"cpu0=na fan_curve=na applied=0"));
    assert(nx_tsens_status(text,4) == -EOVERFLOW);
    setup();
    regs[0].words[0] = ~0u;
    regs[1].words[1] &= ~1u;
    assert(nx_tsens_status(text,512) > 0 && mapped == 39);
    assert(strstr(text,"st=partial units=dC cpu=na gpu=508") && strstr(text,"mapped=7 ready=4 valid=0/0/1ff"));
    puts(text);
    setup();
    regs[3].words[40+15] = ~0u;
    regs[3].words[40+14] = word(-401);
    regs[3].words[40+13] = word(1501);
    regs[4].words[40+9] = word(-10);
    regs[1].words[1] &= ~(1u << 6);
    for (unsigned i = 1; i <= 8; ++i) regs[5].words[40+i] = 524;
    assert(nx_tsens_status(text,512) > 0);
    assert(strstr(text,"cpu=402 gpu=na") && strstr(text,"cpu7=na ddr=-10") && strstr(text,"valid=1fff/fff7/1"));
    puts(text);
    setup();
    fail = 1u << 0;
    shortMap = 1u << 4;
    assert(nx_tsens_status(text,512) > 0 && strstr(text,"mapped=6 ready=4"));
    fail = 7;
    assert(nx_tsens_status(text,512) == -EIO && !*text && !live && !refs);
    for (unsigned k = 0; k < 2; ++k) {
        nx_tsens::Snapshot snap;
        CheckedWindow::count = CheckedWindow::ctrlReads = 0;
        CheckedWindow::change = k != 0;
        snap.sample<CheckedWindow>(2);
        assert(CheckedWindow::count == 3 && CheckedWindow::ctrlReads == 2);
        assert(snap.valid[2] == (k ? 0u : 0x100u));
        assert(snap.hottest[THERMAL_GROUP_GPU] == (k ? THERMAL_NONE : 603));
    }
    // A bad transaction or a VALID out-of-range result is not the same
    // as a pending conversion. Never retry it into a lower "ok" value.
    const uint32_t faults[]={~0u,word(-401),word(1501),word(1501)|(1u<<19)};
    for (uint32_t bad:faults) {
        nx_tsens::Snapshot snap;
        CheckedWindow::count=CheckedWindow::ctrlReads=0;
        CheckedWindow::change=false;
        CheckedWindow::early=bad;
        snap.sample<CheckedWindow>(2);
        assert(CheckedWindow::count==1 && CheckedWindow::ctrlReads==2);
        assert(!snap.valid[2] && snap.hottest[THERMAL_GROUP_GPU]==THERMAL_NONE);
    }
}
