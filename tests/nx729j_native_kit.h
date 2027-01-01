// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
#include <stddef.h>
#define OSDeclareDefaultStructors(k) public: k(); ~k() override;
#define OSDefineMetaClassAndStructors(k,b) k::k()=default; k::~k()=default;
#define OSDeclareAbstractStructors(k) public: k()=default; ~k() override=default;
using UInt32=uint32_t;
using SInt32=int32_t;
using IOPMPowerFlags=unsigned long;
using IOOptionBits=uint32_t;
using IOReturn=int;
using AbsoluteTime=uint64_t;
using thread_t=void *;
using wait_result_t=int;
struct kmod_info_t {const char *name;};
enum {kIOReturnSuccess,kIOReturnAborted,kIOReturnNoDevice,kIOReturnUnsupported,
      kIOReturnBadArgument,kIOReturnNotReady,kIOReturnNoResources,kIOReturnIOError,
      kIOReturnNoMemory,kIOReturnBusy};
enum {kIOPMPowerOn=1,kIOPMDeviceUsable=2,kMillisecondScale=1000000,KERN_SUCCESS=0,THREAD_UNINT=0};
struct IOLock {int held;};
struct IOPMPowerState {unsigned long fields[12];};
struct IORegistryPlane {};
struct IORegistryEntry {};
void *operator new(size_t,void *) noexcept;
int snprintf(char *,size_t,const char *,...);
IOLock *IOLockAlloc();
void IOLockLock(IOLock *);
void IOLockUnlock(IOLock *);
void IOLockWakeup(IOLock *,void *,bool);
int IOLockSleepDeadline(IOLock *,void *,uint64_t,int);
uint64_t mach_absolute_time();
void absolutetime_to_nanoseconds(uint64_t,uint64_t *);
void clock_interval_to_deadline(unsigned,unsigned,uint64_t *);
void IOSleep(unsigned);
void OSKextLoadKextWithIdentifier(const char *);
int kernel_thread_start(void (*)(void *,int),void *,thread_t *);
void thread_deallocate(thread_t);
void thread_terminate(thread_t);
thread_t current_thread();
class OSSymbol {
public:
    const char *text=nullptr;
    static const OSSymbol *withCString(const char *);
    void release() const;
};
class OSMetaClass {
public:
    unsigned size=0;
    static const OSMetaClass *getMetaClassWithName(const OSSymbol *);
    unsigned getClassSize() const {return size;}
    static void *preModLoad(const char *);
    static int postModLoad(void *);
};
class OSObject {
public:
    unsigned refs=1;
    virtual ~OSObject()=default;
    virtual void free() {}
    void retain(){++refs;}
    void release(){if (!--refs) {free();delete this;}}
};
class OSData : public OSObject {
public: static OSData *withBytes(const void *,size_t);
};
class OSNumber : public OSObject {
public: static OSNumber *withNumber(uint64_t,unsigned);
};
class OSDictionary : public OSObject {
public:
    static OSDictionary *withCapacity(unsigned);
    bool setObject(const char *,OSObject *);
};
class IOWorkLoop : public OSObject {
public:
    using Action=IOReturn (*)(OSObject *,void *,void *,void *,void *);
    IOReturn runAction(Action,OSObject *,void * = nullptr,void * = nullptr,void * = nullptr,void * = nullptr);
};
class IOMemoryDescriptor : public OSObject {
public:
    uint8_t data[1024]{};
    unsigned size=sizeof data;
    uint64_t getLength() const {return size;}
    size_t writeBytes(uint64_t,const void *,size_t);
    size_t readBytes(uint64_t,void *,size_t);
};
class IOService : public OSObject {
public:
    IOWorkLoop *gate=nullptr;
    unsigned addr=0;
    static IOService *getPlatform();
    void setName(const char *);
    void PMinit();
    void joinPMtree(IOService *);
    IOReturn registerPowerDriver(IOService *,IOPMPowerState *,unsigned);
    void makeUsable();
    void changePowerStateTo(unsigned);
    void changePowerStateToPriv(unsigned);
    unsigned getPowerState();
    void detach(IOService *);
    // Additional declarations are emitted from the pinned ABI.
    /* SERVICES */
};
