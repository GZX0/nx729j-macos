// SPDX-License-Identifier: BSD-2-Clause-Patent
// Run the actual XNU worker with byte-exact I/O windows. The GENI echo
// sequencer itself has a separate model with fault injection.
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include "NxQupDevices.h"
using namespace nx_qup;
using thread_t=int *;
using wait_result_t=int;
constexpr int KERN_SUCCESS=0;
static int here;
static void (*task)(void *,int);
static bool failThread=false,healthy=true,wifi=true;
static int heat;
static unsigned terminations,probes,allocs,releaseCount,descriptors,opened;
static unsigned failAt,badLength,irqId,commands;
static uint32_t resets[4][2],pins[5][2],gccWords[0x53000/4],seWords[0x2008/4],wrapperWords[2];
static const Port *selected;
static unsigned selectedRead,railReads,packReads;
static thread_t current_thread() { return &here; }
static void thread_set_thread_name(thread_t t,const char *s) { assert(t==&here && !strcmp(s,"nx729j-qup")); }
static void thread_deallocate(thread_t t) { assert(t==&here); }
static void thread_terminate(thread_t t) {
    assert(t==&here && opened==releaseCount && !descriptors); ++terminations;
}
static int kernel_thread_start(void (*fn)(void *,int),void *arg,thread_t *t) {
    assert(!arg && !task);
    if (failThread) return -1;
    task=fn; *t=&here;
    return KERN_SUCCESS;
}
static void dispatch() { auto fn=task; assert(fn); task=nullptr; fn(nullptr,0); }
static uint64_t mach_continuous_time() { return 0; }
static void absolutetime_to_nanoseconds(uint64_t t,uint64_t *ns) { *ns=t; }
static void IODelay(unsigned) { assert(false); }
enum { kIOMapAnywhere=1,kIOMapInhibitCache=2,kIOMapReadOnly=4 };
struct IOMemoryMap {
    unsigned *va,bytes;
    void release() { assert(va); ++releaseCount; va=nullptr; }
    uintptr_t getVirtualAddress() const { return reinterpret_cast<uintptr_t>(va); }
    unsigned getLength() const { return bytes; }
};
static IOMemoryMap regions[12];
struct IODeviceMemory {
    unsigned base,size;
    static IODeviceMemory *withRange(uint64_t pa,unsigned bytes) {
        assert(!descriptors && !(pa&3) && !(bytes&3));
        if (++allocs==failAt) return nullptr;
        static IODeviceMemory desc{};
        desc={unsigned(pa),bytes};
        ++descriptors;
        return &desc;
    }
    void release() { assert(descriptors==1); --descriptors; }
    IOMemoryMap *map(unsigned flags) {
        assert(opened<12 && descriptors && selected);
        const auto &p=*selected;
        bool writable=false;
        unsigned *ptr=nullptr;
        if (base>=0xf100000) {
            const unsigned g=(base-0xf100000)/0x1000;
            assert(g!=80 && g!=82 && size==((g==81 || g==60 || g==61 || g==121 || g==123)?8u:4u));
            for (unsigned i=0;i<4;++i) if (g==resetPins[i]) {
                assert(readsDevice(selectedRead) && (resetMask(whichTarget(selectedRead))&(1u<<i)));
                ptr=resets[i];
            }
            for (unsigned i=0;i<p.count;++i) if (g==p.gpio(i)) ptr=pins[i];
        } else if (base==p.engine) {
            assert(size==(p.hub()?0xe20:0x2008) && irqId==p.id && !(gccWords[p.halt/4]>>31));
            ptr=seWords;
            writable=readsDevice(selectedRead);
        } else if (base==p.wrapper()) {
            assert(size==8 && irqId==p.id && !(gccWords[p.halt/4]>>31));
            ptr=wrapperWords;
        } else {
            assert((base==0x152000 && size==0x1c) || (base==0x123000 && size==0x3d8) ||
                   (p.hub()?(base==0x117000 && size==0xa0):(base==0x11e000 && size==0x778)));
            writable=base==0x152000;
            ptr=gccWords+(base-0x100000)/4;
        }
        assert(ptr && flags==(writable?3u:7u));
        regions[opened]={ptr,size-(allocs==badLength?4u:0u)};
        return regions+opened++;
    }
};
#define NX_QUP_TEST 1
#include "NxQupStart.cpp"
extern "C" bool nx_adsp_qup_live(bool) { return healthy; }
extern "C" bool nx_bt_qup_ready() { ++probes; return wifi; }
extern "C" int nx_usb_thermals() { return heat; }
extern "C" int nx_trigger_rail(nx_trigger::Rail *r,bool (*awake)()) {
    assert(awake() && r && irqId && selectedRead>=7 && selectedRead<=8);
    *r={nx_trigger::Rail::Ready,179,0x87,128,2960,2960}; ++railReads;
    return 0;
}
extern "C" uint64_t nx_battery_copy(nx_battery::Reading *out) {
    assert(out && irqId && readsDevice(selectedRead));
    *out={2,78,1,1,8200000,1024000,300,900,980}; ++packReads;
    return 1000;
}
extern "C" int armcpu_nx_qup_poll(uint32_t id,uint32_t op,uint64_t *key) {
    assert(id==selected->id && healthy);
    if (op==1) { assert(!irqId && !*key); irqId=id; *key=99; }
    else {
        assert(irqId==id && *key==99);
        if (op==3) { irqId=0; *key=0; }
        else assert(op==2);
    }
    return 0;
}
extern "C" bool sm8550_gcc_update32(volatile uint32_t *reg,uint32_t clear,uint32_t set) {
    const auto &p=*selected;
    assert(irqId==p.id && reg==gccWords+p.vote()/4 && healthy);
    assert((set || clear) && !(set && clear) && !((set|clear)&~(p.shared()|p.bit)));
    *reg=(*reg&~clear)|set; ++commands;
    gccWords[p.halt/4]=(*reg&p.bit)?0:0x80000000u;
    return true;
}
static void boot() {
    assert(!task && !descriptors && !busy && !running);
    attempted=request=surveyed=selectedRead=packReads=railReads=0; latest={};
    irqId=allocs=opened=releaseCount=commands=failAt=badLength=0;
    memset(gccWords,0,sizeof gccWords);
    memset(seWords,0,sizeof seWords);
    memset(pins,0,sizeof pins);
    for (unsigned i=0;i<4;++i) {resets[i][0]=0x203;resets[i][1]=i<2?2:0;}
    const auto &p=*selected;
    for (unsigned i=0;i<p.count;++i) pins[i][0]=p.uart()?(i==2?3:1):7;
    gccWords[p.halt/4]=0x80000000u;
    gccWords[p.vote()/4]=0x80000000u;
    wrapperWords[1]=0x300a0000;
    seWords[0x68/4]=p.uart()?0x247:0x328;
    seWords[0xe24/4]=seWords[0xe28/4]=p.hub()?0:0x20100000;
    if (p.hub()) seWords[0x64/4]=UINT32_MAX;
}
int main() {
    char out[512];
    assert(nx_qup_snapshot(nullptr,0)==-EINVAL);
    assert(nx_qup_snapshot(out,2)==-EOVERFLOW && !out[0]);
    assert(nx_qup_snapshot(out,sizeof out)>0 && !strcmp(out,"qup=idle") && !probes && !allocs);
    assert(nx_qup_submit(0)==-EINVAL && nx_qup_submit(7)==-EINVAL && nx_qup_submit(loop)==-EINVAL);
    healthy=false;
    assert(nx_qup_submit(2)==-EBUSY && !probes);
    healthy=true; wifi=false;
    assert(nx_qup_submit(1)==-EBUSY && probes==1);
    selected=ports+1;
    failThread=true;
    assert(nx_qup_submit(2)==-EAGAIN && !task && !running && !request);
    failThread=false;
    heat=1;
    assert(!nx_qup_submit(2)); dispatch();
    assert(!attempted && !allocs && !irqId && !commands && !latest.ok());
    heat=0; wifi=true;
    for (unsigned n=1;n<=count;++n) {
        selected=&ports[n-1];
        boot();
        assert(!nx_qup_submit(n) && task && !opened && nx_qup_submit(3)==-EBUSY);
        assert(nx_qup_snapshot(out,sizeof out)>0 && strstr(out,"qup=running") && !opened);
        dispatch();
        assert(nx_qup_snapshot(out,sizeof out)>0 && strstr(out,"qup=done") && strstr(out,"retained=0"));
        if (n>=3) assert(strstr(out," tx=16 rx=0 dma=00 "));
        assert(latest.ok() && !irqId && commands==4 && opened==selected->count+5 && releaseCount==opened);
        assert(nx_qup_submit(n)==-EALREADY && gccWords[selected->vote()/4]==0x80000000u);
        if (n==1) {
            assert(!nx_qup_submit(loop));
            wifi=false; dispatch(); wifi=true;
            assert(!latest.ok() && latest.error==Report::Denied && !latest.changed);
        }
        const unsigned max=allocs;
        for (unsigned i=1;i<=max;++i) for (unsigned fault=0;fault<2;++fault) {
            boot();
            if (fault) badLength=i; else failAt=i;
            assert(!nx_qup_submit(n)); dispatch();
            assert(!latest.ok() && latest.error==Report::Mapping && opened==releaseCount);
            assert(latest.retained==(i>max-2) && bool(irqId)==latest.retained);
            if (latest.retained) assert(nx_qup_submit(3)==-EBUSY);
        }
    }
    assert(terminations==1+1+5+2*(10+4*7));
    for (unsigned q=loop;q<=lastRead;++q) {
        const auto n=prerequisite(q);
        selected=ports+n-1;
        boot();
        gccWords[selected->root/4+1]=0x100000;
        assert(!nx_qup_submit(n)); dispatch();
        assert(latest.ok() && commands==4 && !irqId && opened==releaseCount && !surveyed);
        assert(nx_qup_snapshot(out,sizeof out)>0 && strstr(out,"cfg=100000 hz=19200000 "));
        gccWords[selected->root/4+1]=1;
        assert(nx_qup_submit(q)==-EINVAL && !task && !packReads && !railReads);
    }
    assert(nx_qup_submit(12)==-EINVAL);
    for (unsigned q=firstRead;q<=lastRead;++q) {
        const auto prior=prerequisite(q);
        selected=ports+prior-1;
        boot();
        assert(nx_qup_submit(q)==-EINVAL && !opened && !task);
        assert(!nx_qup_submit(prior)); dispatch();
        assert(latest.ok() && !railReads && !packReads);
        selectedRead=q;
        commands=opened=releaseCount=0;
        assert(!nx_qup_submit(q) && running);
        dispatch();
        // The bus is deliberately low. Reset, rail, clock and GPIO checks
        // must all complete, but no write to the engine may be issued.
        assert(!latest.ok() && latest.step==Report::Wiring && latest.error==Report::Busy);
        assert(!latest.retained && !latest.device.touched && !latest.device.chip && !irqId);
        assert(commands==4 && latest.writes==4 && opened==releaseCount);
        assert(railReads==(q<=8?1u:0u) && packReads==1);
        const int n=nx_qup_snapshot(out,sizeof out);
        assert(n>0 && strstr(out,"qup=stopped") && strstr(out," lines=0 ") &&
               strstr(out," touched=0 retired=0 chip=00000000 state=0"));
        for (int i=2;i<=n;++i) assert(nx_qup_snapshot(out,i)==-EOVERFLOW && !out[0]);
        assert(nx_qup_submit(q)==-EALREADY);
    }
}
