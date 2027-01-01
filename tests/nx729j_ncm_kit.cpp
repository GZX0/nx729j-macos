// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include "NxNcmEthernet.cpp"
#include "nx729j_ncm_fixture.h"
using namespace nx_ncm_test;

static unsigned memory=0;
void *operator new(size_t n) {auto *p=malloc(n);assert(p);++memory;return p;}
void operator delete(void *p) noexcept {if (p) {--memory;free(p);}}
void operator delete(void *p,size_t) noexcept {::operator delete(p);}
static Channel ch{};
static Wake wake{};
static bool active=false,stamped=false;
static unsigned attached=0,detached=0,up=0,down=0,seen=0,waits=0,freed=0,packets=0,test=0;
static IOService parent{};
static IOEthernetController *net=nullptr;
static EthernetPort wifi{},wire{3,"en"};
static IONetworkMedium media{};
static void (*entry)(void *,int)=nullptr;
static void *ticket=nullptr;
static IOLock *dataLock=nullptr;
static void idle() {assert(!dataLock || !dataLock->held);}
kmod_info_t g_kernel_kmod_info{"nx-network"};
volatile int sheng_ethernet_state=0;
extern "C" ifnet_t sheng_ethernet_ifnet() {return &wifi;}
IOLock *IOLockAlloc() {auto *p=new IOLock;if (!dataLock) dataLock=p;return p;}
void IOLockFree(IOLock *p){assert(!p->held);delete p;}
void IOLockLock(IOLock *p){assert(!p->held);p->held=true;}
void IOLockUnlock(IOLock *p){assert(p->held);p->held=false;}
void IOLockWakeup(IOLock *p,void *key,bool one){assert(p==dataLock && key==&wake && p->held && !one);}
int kernel_thread_start(void (*fn)(void *,int),void *p,thread_t *t){
    idle();assert(!entry);entry=fn;ticket=p;*t=p;return 0;
}
void thread_deallocate(thread_t t){assert(t==ticket);}
thread_t current_thread(){return &wake;}
void thread_terminate(thread_t t){assert(t==&wake);}
void *OSMetaClass::preModLoad(const char *name){idle();assert(!strcmp(name,"nx-network"));return &ch;}
int OSMetaClass::postModLoad(void *p){assert(p==&ch && stamped);return 0;}
extern "C" void nx_usb_net_init(){idle();assert(!stamped);stamped=true;}
void clock_interval_to_deadline(unsigned ms,unsigned unit,uint64_t *out){*out=ms*unit;}
OSData *OSData::withBytes(const void *p,size_t n){idle();assert(n==6 && !memcmp(p,Device,n));return new OSData;}
OSDictionary *OSDictionary::withCapacity(unsigned n){assert(n==1);return new OSDictionary;}
IOService *IOService::getResourceService(){idle();return &parent;}
bool IOService::setProperty(const char *key,bool value) {
    idle();assert(!strcmp(key,"NX729JUSBNetwork")?value:
        (!strcmp(key,"IOBuiltin") || !strcmp(key,"IOPrimaryInterface")) && !value);
    return true;
}
bool IOService::setProperty(const char *key,OSData *p){assert(!strcmp(key,"IOMACAddress") && p);return true;}
unsigned ifnet_unit(ifnet_t p){idle();return p->unit;}
const char *ifnet_name(ifnet_t p){idle();return p->name;}
IONetworkMedium *IONetworkMedium::medium(IOMediumType kind,uint64_t speed){
    assert(kind==kIOMediumEthernetAuto && speed==480000000);return new IONetworkMedium;
}
bool IONetworkMedium::addMedium(OSDictionary *,IONetworkMedium *){return true;}
const IONetworkMedium *IONetworkMedium::getMediumWithType(OSDictionary *,IOMediumType){return &media;}
bool IOEthernetController::setLinkStatus(UInt32 state,const IONetworkMedium *m,uint64_t rate) {
    idle();active=state==3;
    if (active) {assert(m==&media && rate==480000000);++up;}
    else {assert(state==1 && !m && !rate);++down;}
    return true;
}
bool IOEthernetController::attachInterface(IONetworkInterface **p,bool now) {
    idle();assert(!now && !net && p);net=this;++attached;*p=new IOEthernetInterface;
    IOEthernetAddress mac{};
    assert(!getHardwareAddress(&mac) && !memcmp(mac.bytes,Device,6));
    assert(setPromiscuousMode(true)==kIOReturnUnsupported && !setMulticastMode(true));
    assert(!enable(*p));return true;
}
void IOEthernetController::detachInterface(IONetworkInterface *p) {
    idle();assert(this==net && p && !disable(p));++detached;net=nullptr;
}
ifnet_t IONetworkInterface::getIfnet() const {idle();return test==3?nullptr:&wire;}
mbuf_t IOEthernetController::allocatePacket(unsigned n) {
    idle();assert(n==42);++packets;
    if (test==4 && packets==1) return nullptr;
    return new Mbuf;
}
void IOEthernetController::freePacket(mbuf_t m){idle();++freed;delete m;}
size_t mbuf_pkthdr_len(mbuf_t m){return m->bytes;}
int mbuf_copydata(mbuf_t m,size_t o,size_t n,uint8_t *p) {
    idle();assert(!o && n==m->bytes && n<=1514);memcpy(p,m->p,n);return 0;
}
int mbuf_copyback(mbuf_t m,size_t o,size_t n,const void *p,int wait) {
    idle();assert(!o && n==42 && wait==1);memcpy(m->p,p,n);m->bytes=unsigned(n);
    if (test==4 && packets==2) return 1;
    if (test==5 && packets==1) {ch.netLink(false,0);ch.netLink(true,480000000);}
    return 0;
}
UInt32 IONetworkInterface::inputPacket(mbuf_t m,UInt32 n) {
    idle();assert(active && n==42 && m->bytes==n && scoped(m->p,n,false));++seen;
    // Simulate a reply from BSD. Reenter outputPacket and exercise the
    // actual mbuf path without recursively taking the queue lock.
    echo(m->p,true,42,seen);assert(!net->outputPacket(m,nullptr));
    uint8_t out[60]{};assert(ch.netTxNext(out,60)==60 && scoped(out,60,true) && zero(out+42,18));
    return 1;
}
int IOLockSleepDeadline(IOLock *p,void *id,uint64_t delay,int) {
    assert(p==dataLock && p->held && id==&wake && (delay==50000000 || delay==100000000));
    IOLockUnlock(p);
    ++waits;
    if (test!=3) {
        assert(waits<16 && net && ch.view().ready);
        if (waits<=4) {
            assert(active);
            uint8_t f[42]{};echo(f,false,sizeof f,waits);
            assert(ch.netRxFrame(f,42));ch.netRxDone();
        } else if (waits==5) {
            auto *m=new Mbuf;m->bytes=42;echo(m->p,true,42);m->p[26]=192;
            assert(net->outputPacket(m,nullptr)==ENOBUFS);
            assert(!net->disable(nullptr));
        } else if (waits==6) {
            assert(!active && !ch.current() && !net->enable(nullptr));
        } else {assert(active);ch.stop();}
    }
    IOLockLock(p);return 0;
}
int main(int argc,char **argv) {
    assert(argc==2);test=unsigned(atoi(argv[1]));
    assert(!nx_ncm_available() && !nx_ncm_attach(&ch,&wake));
    sheng_ethernet_state=1;
    wifi.unit=1;assert(!nx_ncm_available());wifi.unit=0;
    assert(nx_ncm_available() && wake.prepare(ch) && !nx_ncm_attach(&ch,&wake));
    ch.netLink(true,480000000);
    assert(nx_ncm_attach(&ch,&wake) && !nx_ncm_attach(&ch,&wake) && entry && !stamped && !attached);
    if (test==1) wire.unit=0;
    if (test==2) wire.name="awdl";
    if (test==6) ch.netLink(false,0);
    entry(ticket,0);
    const auto v=ch.view();
    assert(!net && !active && v.ended && !v.bps && !v.enabled && !v.ready);
    if (test==6) assert(!stamped && !attached && v.reason==1);
    else {
        assert(stamped && attached==1 && detached==1);
        if (test==1 || test==2) assert(v.reason==8 && !waits && !seen);
        else if (test==3) assert(waits==200 && v.reason==7 && !seen);
        else {
            assert(v.unit==3 && !v.reason && waits==7 && up==2 && down==3 && packets==4);
            assert(seen==(test==4?2u:test==5?3u:4u) && v.rx==4 && v.delivered==seen && v.tx==seen && v.blocked==1);
            assert(v.noBuffer==(test==4?2u:0u) && freed==seen+1+unsigned(test==4 || test==5));
        }
    }
    IOLockFree(dataLock);dataLock=nullptr;
    assert(!memory);
}
