// SPDX-License-Identifier: BSD-2-Clause-Patent
// Only public calls made by NxNcmEthernet. The real collection still has
// to pass its own size and arm64e vtable checks during the kernel build.
#pragma once
#include <stdint.h>
#include <stddef.h>
#ifdef NX_NET_ARM
extern "C" void *memcpy(void *,const void *,size_t);
#else
#include <string.h>
#endif
using UInt32=uint32_t;
using IOReturn=int;
using IOMediumType=UInt32;
using wait_result_t=int;
using thread_t=void *;
enum {kIOReturnSuccess,kIOReturnUnsupported,kIOReturnBadArgument,kIOReturnNoDevice,
      kIONetworkLinkValid=1,kIONetworkLinkActive=2,kIONetworkFeatureNoBSDWait=4,
      kIOMediumEthernetAuto=32,MBUF_DONTWAIT=1,KERN_SUCCESS=0,THREAD_UNINT=0,kMillisecondScale=1000000};
#ifndef EINVAL
#define EINVAL 22
#endif
#ifndef ENXIO
#define ENXIO 6
#endif
#ifndef ENOBUFS
#define ENOBUFS 55
#endif
struct IOLock {bool held=false;};
IOLock *IOLockAlloc();
void IOLockFree(IOLock *);
void IOLockLock(IOLock *);
void IOLockUnlock(IOLock *);
void IOLockWakeup(IOLock *,void *,bool);
int IOLockSleepDeadline(IOLock *,void *,uint64_t,int);
void clock_interval_to_deadline(unsigned,unsigned,uint64_t *);
int kernel_thread_start(void (*)(void *,int),void *,thread_t *);
void thread_deallocate(thread_t);
void thread_terminate(thread_t);
thread_t current_thread();
struct kmod_info_t {const char *name;};
struct OSMetaClass {static void *preModLoad(const char *);static int postModLoad(void *);};
struct OSObject {
    unsigned refs=1;
    virtual ~OSObject()=default;
    virtual void free() {}
    void release() {if (!--refs) {free();delete this;}}
    void retain() {++refs;}
};
struct OSData:OSObject {static OSData *withBytes(const void *,size_t);};
struct OSDictionary:OSObject {static OSDictionary *withCapacity(unsigned);};
struct IOService:OSObject {
    static IOService *getResourceService();
    virtual bool start(IOService *) {return true;}
    virtual void stop(IOService *) {}
    bool init(void *) {return true;}
    bool attach(IOService *) {return true;}
    void detach(IOService *) {}
    bool setProperty(const char *,bool);
    bool setProperty(const char *,OSData *);
    void registerService() {}
    bool terminate() {stop(nullptr);return true;}
};
struct EthernetPort {unsigned unit=0;const char *name="en";};
using ifnet_t=EthernetPort *;
unsigned ifnet_unit(ifnet_t);
const char *ifnet_name(ifnet_t);
struct Mbuf {uint8_t p[1514]{};unsigned bytes=0;};
using mbuf_t=Mbuf *;
size_t mbuf_pkthdr_len(mbuf_t);
int mbuf_copydata(mbuf_t,size_t,size_t,uint8_t *);
int mbuf_copyback(mbuf_t,size_t,size_t,const void *,int);
struct IOEthernetAddress {uint8_t bytes[6];};
struct IONetworkMedium:OSObject {
    static IONetworkMedium *medium(IOMediumType,uint64_t);
    static bool addMedium(OSDictionary *,IONetworkMedium *);
    static const IONetworkMedium *getMediumWithType(OSDictionary *,IOMediumType);
    IOMediumType getType() {return kIOMediumEthernetAuto;}
};
struct IONetworkInterface:IOService {
    virtual ifnet_t getIfnet() const;
    virtual UInt32 inputPacket(mbuf_t,UInt32);
};
struct IOEthernetInterface:IONetworkInterface {};
struct IOEthernetController:IOService {
    virtual UInt32 getFeatures() const=0;
    virtual IOReturn getHardwareAddress(IOEthernetAddress *)=0;
    virtual IOReturn getChecksumSupport(UInt32 *,UInt32,bool)=0;
    virtual IOReturn enable(IONetworkInterface *)=0;
    virtual IOReturn disable(IONetworkInterface *)=0;
    virtual IOReturn setMulticastMode(bool)=0;
    virtual IOReturn setMulticastList(IOEthernetAddress *,UInt32)=0;
    virtual IOReturn setPromiscuousMode(bool)=0;
    virtual UInt32 outputPacket(mbuf_t,void *)=0;
    bool setLinkStatus(UInt32,const IONetworkMedium *,uint64_t=0);
    bool publishMediumDictionary(OSDictionary *) {return true;}
    OSDictionary *getMediumDictionary() {return nullptr;}
    bool setSelectedMedium(const IONetworkMedium *) {return true;}
    bool attachInterface(IONetworkInterface **,bool);
    void detachInterface(IONetworkInterface *);
    mbuf_t allocatePacket(unsigned);
    void freePacket(mbuf_t);
};
#define OSDeclareDefaultStructors(C)
#define OSDefineMetaClassAndStructors(C,B)
#define OSTypeAlloc(T) new T
#define SHENG_ETHERNET_CONTROLLER_SIZE sizeof(IOEthernetController)
#define SHENG_ETHERNET_INTERFACE_SIZE sizeof(IOEthernetInterface)
