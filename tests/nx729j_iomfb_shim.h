// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host-only IOKit calls. The generated include retains the real framebuffer
// methods, including the gate, swap validation, SMMU and color conversion.
#pragma once
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "NxDesktop.h"
using IOReturn=int; using OSReturn=int; using IOOptionBits=unsigned;using UInt32=uint32_t;
using IOByteCount=uint64_t;using addr64_t=uint64_t;using io_user_reference_t=uint64_t;
using task_t=void *;using thread_t=void *;using wait_result_t=int;
struct IOUserClient {};
constexpr unsigned kIOReturnSuccess=0,kIOReturnUnsupported=1,kIOReturnBadArgument=2,kIOReturnNotReady=3;
constexpr unsigned kIOMapAnywhere=1,kIOMapReadOnly=2,kIOMapCopybackCache=4,kIOMemoryMapperNone=16,
    kIODirectionInOut=3,kIOPMDeviceUsable=1,kernel_task=0,PAGE_SIZE=16384,kIOUserNotifyOptionCanDrop=4;
constexpr int gIODTPlane=0,kOSReturnSuccess=0,kOSKextReturnStartStopError=-1,KERN_SUCCESS=0;
constexpr unsigned kRequestSurfaces=0,kRequestDims=32,kRequestMasks=40,kRequestOptions=52,
    kRequestRect0=64,kRequestRect1=80,kLegacyVsyncClients=8,kLegacyCurrentSwap=16,kLegacySwapInfoTime=24,
    kLegacySwapInfoHeld=32,kRequestDropReasons=96,kRequestSwapInfoA=104,kRequestSwapInfoB=112,
    kNotifyMask=4,kNotifyLastTime=8,kNotifyAsyncReference=16;
struct OriginalLegacySwapRequest { uint8_t data[128]; };
struct OriginalLegacyStateRequest {unsigned a,b,c,d,e,f[2];};
struct IOPMPowerState {unsigned version,capabilityFlags;};
static struct {
    unsigned maps,clears,clearedSlot,shown,ready,complete,vsync,plug,disconnect,clean,flush,geometry;
    unsigned submitted,retired,failTimer,failUnmap,failMap;
    uint64_t address[8],now;
    bool failPrepare,failProps;
} model;
static nx_desk::Portal portal;
extern "C" nx_desk::Portal *nx_desktop_portal() {return &portal;}
uint64_t mach_absolute_time() {return model.now;}
uint64_t mach_continuous_time() {return model.now;}
void absolutetime_to_nanoseconds(uint64_t v,uint64_t *n) {*n=v;}
void nanoseconds_to_absolutetime(uint64_t v,uint64_t *n) {*n=v;}
void flush_dcache64(uint64_t addr,unsigned n,int) {assert(addr && n);++model.flush;}
void IOLog(const char *,...) {}
[[noreturn]] void panic(const char *,...) {abort();}
void *IOMallocData(unsigned n){return calloc(1,n);}
void IOFreeData(void *p,unsigned){free(p);}
#define bzero(p,n) memset(p,0,n)
#define strlcpy(d,s,n) snprintf(d,n,"%s",s)
void PE_parse_boot_argn(const char *,unsigned *,unsigned){}
struct IOLock {bool held;};
static IOLock bell;
IOLock *IOLockAlloc() {return &bell;}
void IOLockLock(IOLock *l) {assert(l && !l->held);l->held=true;}
void IOLockUnlock(IOLock *l) {assert(l->held);l->held=false;}
void IOLockFree(IOLock *l) {assert(!l->held);}
struct OSObject {
    static void *operator new(size_t n) {return calloc(1,n);}
    unsigned refs=1;
    uint64_t clients=1;
    uint8_t reserved[40]{};
    void retain() {assert(refs);++refs;}
    void release() {assert(refs);--refs;}
    bool metaCast(const char *) {return true;}
};
#define OSSafeReleaseNULL(p) do{if(p){(p)->release();(p)=nullptr;}}while(0)
#define OSDynamicCast(T,p) static_cast<T *>(p)
#define OSDeclareDefaultStructors(T) public:
#define OSDefineMetaClassAndStructors(T,B)
#define NATIVE_LEGACY_LEAVES(F)
static OSObject boolean;
static auto kOSBooleanTrue=&boolean,kOSBooleanFalse=&boolean;
struct Value:OSObject {
    static Value *one() {static Value pool[512];static unsigned n;assert(n<512);return &pool[n++];}
    static Value *withCapacity(unsigned) {return one();}
    static Value *withNumber(uint64_t,unsigned) {return one();}
    static Value *withCString(const char *) {return one();}
    static Value *withBytes(const void *,unsigned n) {assert(n>=128);return one();}
    bool setObject(const char *,OSObject *) {return true;}
    bool setObject(OSObject *) {return true;}
    unsigned getLength(){return 128;}
    const void *getBytesNoCopy(){return reserved;}
};
using OSData=Value;using OSDictionary=Value;using OSArray=Value;using OSNumber=Value;using OSString=Value;
struct IOMemoryMap:OSObject {
    void *base=nullptr;
    uint64_t len=0;
    uintptr_t getVirtualAddress(){return uintptr_t(base);}
    uint64_t getLength(){return len;}
};
struct IOMemoryDescriptor:OSObject {
    uint64_t len=0,physical=0x80000000;
    unsigned pins=0;
    IOMemoryMap view{};
    uint64_t getLength(){return len;}
    int prepare(){if(model.failPrepare)return 1;++pins;return 0;}
    void complete(){assert(pins);--pins;}
    uint64_t getPhysicalSegment(uint64_t off,uint64_t *n,unsigned){*n=len-off;return physical+off;}
    IOMemoryMap *map(unsigned){view.retain();return &view;}
};
struct IOBufferMemoryDescriptor:IOMemoryDescriptor {
    static IOBufferMemoryDescriptor *inTaskWithOptions(unsigned,unsigned,unsigned size,unsigned);
    void *getBytesNoCopy(){return view.base;}
};
static IOBufferMemoryDescriptor copies[2];
static unsigned buffers;
IOBufferMemoryDescriptor *IOBufferMemoryDescriptor::inTaskWithOptions(unsigned,unsigned,unsigned size,unsigned) {
    assert(buffers<2);
    auto *p=copies+buffers++;
    p->len=size;
    p->physical=0x10000000+buffers*0x4000000;
    p->view.base=calloc(1,size);
    return p;
}
struct IOTimerEventSource:OSObject {
    using Fn=void (*)(OSObject *,IOTimerEventSource *);
    OSObject *owner=nullptr;
    Fn action=nullptr;
    bool scheduled=false;
    static IOTimerEventSource *timerEventSource(OSObject *p,Fn cb);
    int setTimeoutUS(unsigned n){assert(n && refs);scheduled=true;return 0;}
    void cancelTimeout(){scheduled=false;}
    void fire(){assert(scheduled && !bell.held && refs);scheduled=false;action(owner,this);}
};
static IOTimerEventSource timers[2];
static unsigned installed;
IOTimerEventSource *IOTimerEventSource::timerEventSource(OSObject *p,Fn cb) {
    assert(installed<2);
    auto *t=timers+installed++;t->owner=p;t->action=cb;return t;
}
struct IOWorkLoop {
    unsigned sources=0;
    int addEventSource(IOTimerEventSource *t){if(t+1==timers+model.failTimer)return 1;++sources;return 0;}
    void removeEventSource(IOTimerEventSource *){assert(sources);--sources;}
    template<class F> void runAction(F f,OSObject *o,void *a){f(o,a,nullptr,nullptr,nullptr);}
};
static IOWorkLoop loop;
struct IOService:OSObject {
    static IOService *fromPath(const char *,int){return nullptr;}
    OSObject *getProperty(const char *){return nullptr;}
    template<class T> bool setProperty(const char *,T,unsigned=0){return !model.failProps;}
    bool init(){return true;}
    void setName(const char *){}
    bool attach(IOService *){return true;}
    void registerService(unsigned){}
    void joinPMtree(IOService *){}
};
using IORegistryEntry=IOService;
struct IOMobileFramebufferLegacy:IOService {
    const OriginalLegacySwapRequest *pending=nullptr;
    unsigned width=0,height=0;
    bool initialized=false;
    bool start(IOService *){return true;}
    void stop(IOService *){}
    void free(){}
    void PMinit(){initialized=true;}
    void PMstop(){initialized=false;}
    IOWorkLoop *getWorkLoop(){return &loop;}
    int registerPowerDriver(IOService *,IOPMPowerState *,unsigned){return 0;}
    void changePowerStateToPriv(unsigned){}
    void installBootDimensions(unsigned w,unsigned h){width=w;height=h;}
    bool installDefaultSurface(unsigned,unsigned){return true;}
    void applyStateRequest(OriginalLegacyStateRequest *,bool){}
    int setPowerState(unsigned long,IOService *){return 0;}
    bool getRefreshAttributes(uint64_t *,bool){return true;}
    void getDisplayDimensions(unsigned *w,unsigned *h){*w=width;*h=height;}
    int newUserClient(task_t,void *,unsigned,IOUserClient **){return 0;}
    auto pendingSwapRequest(){return pending;}
    bool activateOnlyPendingSwap(const OriginalLegacySwapRequest *p){return p && pending==p;}
    void completeCurrentSwap(){assert(pending);pending=nullptr;++model.complete;}
};
struct OSMetaClass {static OSObject *allocClassWithName(const char *){return nullptr;}};
int OSKextLoadKextWithIdentifier(const char *){return 1;}
int kernel_thread_start(void (*)(void *,int),void *,void **){return 1;}
void thread_deallocate(void *){}
unsigned current_thread(){return 0;}
void thread_terminate(unsigned){}
struct Surface:OSObject {
    IOMemoryDescriptor desc{};
    uint64_t width=1920,height=1080,stride=7680,alloc=7680*1080;
    uint32_t format=0x42475241u,planes=0;
};
IOMemoryDescriptor *native_legacy_surface_descriptor(OSObject *o){return &static_cast<Surface *>(o)->desc;}
#define ATTR(f,name) auto native_legacy_surface_##f(OSObject *o){return static_cast<Surface *>(o)->name;}
ATTR(width,width) ATTR(height,height) ATTR(stride,stride) ATTR(allocation,alloc)
ATTR(format,format) ATTR(planes,planes)
#undef ATTR
OSObject *native_legacy_ioav_color(unsigned,unsigned depth,unsigned,unsigned,unsigned,unsigned c,bool,
                                  void *,void *,void *,void *){assert(depth==8 && c==1);return Value::one();}
OSObject *native_legacy_ioav_timing(const void *p,unsigned,unsigned){
    memcpy(&model.geometry,static_cast<const uint8_t *>(p)+8,4);return Value::one();
}
void native_legacy_ioav_timing_colors(OSObject *,OSArray *){}
void native_legacy_hotplug_notify(void *,unsigned state){if(state)++model.plug;else++model.disconnect;}
void native_legacy_vsync_notify(void *,uint64_t,uint64_t,uint64_t){++model.vsync;}
bool native_legacy_set_refresh_properties(void *){return true;}
void native_legacy_relbufinfo_notify_dispatch(void *,unsigned,uint64_t,uint64_t){}
void native_legacy_swap_info_dispatch(void *,void *){}
int shengExtSendAsyncResult(uint64_t *,int,uint64_t *,unsigned,unsigned){return 0;}
static uint32_t sleeping=0,providerState=0x80000001,native_external_display_active;
static auto sleepPtr=&sleeping,statePtr=&providerState;
static auto awakePtr=+[](){return !sleeping;};
static auto fencePtr=+[](unsigned *s,unsigned *r){*s=model.submitted;*r=model.retired;return true;};
static auto mapPtr=+[](unsigned slot,const uint64_t *pages,unsigned n)->uint32_t{
    assert(slot>=4 && slot<=6 && n<=8192 && bool(pages)==bool(n));
    assert(model.shown!=slot && model.ready!=slot);
    if(n) {
        assert(!model.address[slot]);++model.maps;model.address[slot]=pages[0];
        if(model.failMap)return 0;
    } else {
        ++model.clears;model.clearedSlot=slot;
        if(model.failUnmap)return 0;
        model.address[slot]=0;
    }
    return nx_dp_mode::window(slot);
};
#define native_ufs_dpu_map (*mapPtr)
#define native_ufs_dpu_state (*statePtr)
#define sheng_display_standby_wait_awake (*awakePtr)
#define sheng_system_sleeping (*sleepPtr)
#define native_adreno_fences (*fencePtr)
