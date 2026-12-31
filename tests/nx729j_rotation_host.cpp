// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercise the patched driver with a deterministic work loop. All frames
// are fake descriptors, no panel memory or GPU. Assertions check ownership.
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "RotationProtocol.h"
using UInt32=uint32_t;
using IOOptionBits=unsigned;
using IOReturn=int;
using wait_result_t=int;
using task_t=int *;
enum {kIOReturnSuccess=0,kIOReturnNotOpen,kIOReturnUnsupported,kIOReturnBadArgument,kIOReturnNoMemory,
      kIOReturnNotReady,kIOReturnAborted,kIOReturnTimeout,kIOReturnUnderrun,kIOMapAnywhere,
      kIOMapInhibitCache,kIOMapReadOnly,kIODirectionIn,kMillisecondScale,THREAD_ABORTSAFE,
      THREAD_AWAKENED,THREAD_INTERRUPTED,THREAD_TIMED_OUT,kIOClientPrivilegeAdministrator};
#define TASK_NULL nullptr
#define OSDynamicCast(T,x) static_cast<T *>(x)
#define OSDeclareDefaultStructors(x)
#define OSDefineMetaClassAndStructors(x,y)
#define OSSafeReleaseNULL(x) do { if(x)(x)->release(); (x)=nullptr; } while(0)
struct OSDictionary {};
struct OSObject {
    static void *operator new(size_t n){return calloc(1,n);}
    static void operator delete(void *memory){free(memory);}
    unsigned refs=1;
    void retain(){assert(refs);++refs;}
    void release(){assert(refs);--refs;}
};
struct IOLock { bool held=false; } lock;
static void (*onWait)(),(*onMap)();
IOLock *IOLockAlloc(){return &lock;}
void IOLockFree(IOLock *p){assert(!p->held);}
void IOLockLock(IOLock *p){assert(!p->held);p->held=true;}
void IOLockUnlock(IOLock *p){assert(p->held);p->held=false;}
void IOLockWakeup(IOLock *p,void *,bool){assert(p->held);}
int IOLockSleepDeadline(IOLock *p,void *,uint64_t,int) {
    IOLockUnlock(p);
    auto cb=onWait;onWait=nullptr;
    if(cb)cb();
    IOLockLock(p);
    return cb?THREAD_AWAKENED:THREAD_TIMED_OUT;
}
void task_reference(task_t t){++*t;}
void task_deallocate(task_t t){assert(*t);--*t;}
extern "C" int proc_selfpid(){return 1;}
uint64_t mach_absolute_time(){static uint64_t n=10000;return n+=10000;}
void clock_interval_to_deadline(unsigned n,unsigned,uint64_t *v){*v=mach_absolute_time()+n*1000000;}
void absolutetime_to_nanoseconds(uint64_t n,uint64_t *v){*v=n;}
struct PE_Video { uint64_t v_baseAddr=0x400000,v_width=1116,v_height=2480,v_depth=32,v_rowBytes=4480,v_rotate=0; };
int PE_current_console(PE_Video *){return 0;}
bool PE_parse_boot_argn(const char *,void *,size_t){return false;}
struct IOMemoryDescriptor;
struct IOMemoryMap:OSObject {
    IOMemoryDescriptor *memory=nullptr;
    uint64_t addr=0x400000,length=4480*2480;
    uint64_t getPhysicalAddress(){return addr;}
    uint64_t getVirtualAddress(){return addr;}
    uint64_t getLength(){return length;}
    IOMemoryDescriptor *getMemoryDescriptor(){return memory;}
};
struct IOMemoryDescriptor:OSObject {
    IOMemoryMap mapping;
    bool fail=false;
    unsigned imports=0;
    IOMemoryDescriptor(){mapping.memory=this;}
    uint64_t getLength(){return mapping.length;}
    IOMemoryMap *createMappingInTask(task_t,unsigned,unsigned){
        assert(!lock.held);
        ++imports;
        if(onMap)onMap();
        if(fail)return nullptr;
        mapping.retain();return &mapping;
    }
    static IOMemoryDescriptor *withAddressRange(uint64_t,uint64_t,unsigned,task_t){return nullptr;}
    int prepare(unsigned){return 0;}
    int complete(unsigned){return 0;}
    size_t readBytes(unsigned,void *,size_t){assert(false);return 0;}
};
struct IOUserClient;
struct IOService:OSObject {
    IOMemoryDescriptor panel;
    virtual bool start(IOService *){return true;}
    virtual void stop(IOService *){}
    virtual void free(){}
    virtual bool handleOpen(IOService *,IOOptionBits,void *){return true;}
    virtual void handleClose(IOService *,IOOptionBits){}
    virtual bool handleIsOpen(const IOService *) const{return true;}
    virtual IOReturn newUserClient(task_t,void *,UInt32,OSDictionary *,IOUserClient **){return -1;}
    bool open(IOService *c){return handleOpen(c,0,nullptr);}
    void close(IOService *c){handleClose(c,0);}
    void registerService(){}
    bool setProperty(const char *,unsigned long long n,unsigned bits){assert(n==nx_rotation::kABI && bits==32);return true;}
    IOMemoryMap *mapDeviceMemoryWithIndex(unsigned,unsigned){panel.mapping.retain();return &panel.mapping;}
    bool attach(IOService *){return true;}
    void detach(IOService *){}
    bool terminate(){return true;}
};
struct IOExternalMethodArguments {
    void *structureInputDescriptor=nullptr,*structureOutputDescriptor=nullptr;
    const void *structureInput=nullptr;
    void *structureOutput=nullptr;
};
struct IOExternalMethodDispatch {
    IOReturn (*invoke)(OSObject *,void *,IOExternalMethodArguments *);
    unsigned inCount,inBytes,outCount,outBytes;
};
struct IOUserClient:IOService {
    static int clientHasPrivilege(void *p,int){return p?0:-1;}
    virtual bool initWithTask(task_t,void *,UInt32,OSDictionary *){return true;}
    virtual IOReturn clientClose(){return 0;}
    virtual IOReturn clientMemoryForType(UInt32,IOOptionBits *,IOMemoryDescriptor **){return -1;}
    virtual IOReturn externalMethod(uint32_t,IOExternalMethodArguments *a,IOExternalMethodDispatch *d,OSObject *o,void *){
        return d->invoke(o,nullptr,a);
    }
};
#include "Presenter.inc"

volatile uint64_t nx_rotation_cpu_frames;
IOService display;
IOMemoryDescriptor surface;
uint64_t ticket,finished;
int last=-1,taskRefs;
bool nx_legacy_rotation_enabled(){return true;}
void native_legacy_gpu_complete(void *,int){assert(false);}
void nx_legacy_rotation_done(void *d,uint64_t seq,int status){
    assert(!lock.held && d==&display && ticket==seq && finished!=seq);
    finished=seq;last=status;
}
void offer(){
    assert(nx_rotation_offer(&display,&surface,9984,2480,1116,NGP_BGRX8888,&ticket));
    assert(ticket && display.refs==2);
}
void abortMapping(){assert(nx_rotation_withdraw(ticket));}
struct Channel {
    NativeGOPPresenter &server;
    NativeGOPClient client;
    NGPWait q{700};
    NGPSwap frame{};
    explicit Channel(NativeGOPPresenter &s):server(s){
        assert(client.initWithTask(&taskRefs,this,nx_rotation::kABI,nullptr) && client.start(&s));
        NGPMode mode{};
        assert(method(0,nullptr,&mode)==0 && nx_rotation::modeOK(mode));
        assert(wait()==kIOReturnNotReady);
        IOOptionBits flags=0;
        IOMemoryDescriptor *mem=nullptr;
        assert(client.clientMemoryForType(0,&flags,&mem)!=0);
        assert(!client.clientMemoryForType(1,&flags,&mem) && mem);
        mem->release();
    }
    ~Channel(){
        client.stop(&server);client.free();
        assert(display.refs==1 && surface.refs==1 && surface.mapping.refs==1 && taskRefs==0 && !nxOpen && !nxReady);
    }
    int method(unsigned id,const void *in,void *out=nullptr) {
        IOExternalMethodArguments args{nullptr,nullptr,in,out};
        return client.externalMethod(id,&args,nullptr,nullptr,nullptr);
    }
    int wait(){return method(2,&q,&frame);}
    bool begin(uint64_t seq){return !method(4,&seq);}
    bool complete(const NGPComplete &r){return !method(3,&r);}
};
int main() {
    using namespace nx_rotation;
    assert(importLength(0x4000,4097,4097,0x4000,16384,16384)==16384);
    assert(!importLength(0x4000,4097,4096,0x4000,16384,16384));
    assert(!importLength(0x4000,4097,4097,0x4000,8192,16384));
    assert(!importLength(0x4001,4096,4096,0x4000,8192,4096));
    assert(!importLength(UINT64_MAX-4095,4096,4096,UINT64_MAX-4095,4096,4096));
    assert(!importLength(0x4000,4096,4096,0x8000,8192,4096));
    surface.mapping.length=9984*1116;
    surface.mapping.addr=0x3000000;
    NativeGOPPresenter presenter;
    IOService provider;
    presenter.setMemorySource(&provider);
    assert(presenter.start(&provider) && nxService);
    assert(!NativeGOPPresenter::handoffMemory());
    IOUserClient *wrong=nullptr;
    assert(presenter.newUserClient(&taskRefs,&display,0,nullptr,&wrong)!=0 && !wrong);
    NativeGOPClient denied;
    assert(!denied.initWithTask(&taskRefs,nullptr,kABI,nullptr));
    assert(!nx_rotation_offer(&display,&surface,9984,2480,1116,1,&ticket));
    {
        Channel link(presenter);
        NativeGOPClient busy;
        assert(busy.initWithTask(&taskRefs,&display,kABI,nullptr) && !busy.start(&presenter));
        busy.free();
        assert(link.wait()==kIOReturnTimeout && !nxReady);
        onWait=offer;
        assert(!link.wait() && frameOK(link.frame));
        auto id=link.frame.reserved;
        assert(!link.begin(ticket+1) && !link.complete({ticket,0,0}));
        Lease<Channel> job{link,ticket};
        assert(!job.finish(0) && job.take(&job) && !job.take(&job));
        assert(!nx_rotation_withdraw(ticket));
        assert(!link.complete({ticket+1,0,0}) && !link.complete({ticket,0,1}));
        assert(job.finish(0) && !job.finish(0) && finished==ticket && last==0);
        assert(!nx_rotation_offer(&display,&surface,9984,1116,2480,1,&ticket));
        assert(!nx_rotation_offer(&display,&surface,9984,2480,1116,3,&ticket));
        assert(!nx_rotation_offer(&display,&surface,9919,2480,1116,1,&ticket));
        offer();
        assert(!link.wait() && link.frame.reserved==id && surface.imports==1);
        assert(!nx_rotation_withdraw(ticket-1) && nx_rotation_withdraw(ticket));
        assert(!link.begin(ticket) && !link.complete({ticket,0,0}));
        assert(link.wait()==kIOReturnNotReady && finished!=ticket);
    }
    {
        Channel link(presenter);
        onWait=offer;surface.fail=true;
        assert(link.wait()==kIOReturnNoMemory && last==kIOReturnNoMemory && finished==ticket);
        surface.fail=false;
    }
    {
        Channel link(presenter);
        onWait=offer;onMap=abortMapping;
        assert(link.wait()==kIOReturnAborted && !link.begin(ticket));
        onMap=nullptr;
    }
    {
        Channel link(presenter);
        onWait=offer;
        assert(!link.wait());
        Lease<Channel> job{link,ticket};
        assert(job.take(&job) && !job.finish(4) && last==4 && finished==ticket && !nxReady);
    }
    {
        Channel link(presenter);
        onWait=offer;
        assert(!link.wait() && link.begin(ticket));
    }
    assert(last==kIOReturnAborted && finished==ticket && native_gop_gpu_abandoned==1);
    presenter.stop(&provider);presenter.free();
    assert(!nxService && !gRotation && provider.panel.mapping.refs==1);
    assert(native_gop_gpu_completions==1 && native_gop_gpu_failures==2 && nxExpired==2);
    char out[448];assert(nx_rotation_text(out,sizeof out)>0);
    puts(out);
}
