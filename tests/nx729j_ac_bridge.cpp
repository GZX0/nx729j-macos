// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercise both production entry points, including translation to the
// XNU root-domain event. Only IOKit, boot readiness and wire bytes are fake.
#define main scpq_test_main
#include "nx729j_scpq.cpp"
#undef main

using UInt32=uint32_t;
constexpr UInt32 kIOPMSetACAdaptorConnected=8, kIOPMSetValue=16;
constexpr int kIOReturnSuccess=0;
static int pm=-1, owner=0;
static unsigned events=0, samples=0, nxWcnStackStarted=1;
static bool daily=true, awake=true, touch=true, dma=true, connected=true;
static bool mapped=false, reject=false, vanish=false;
static uint64_t nowMs=0;
static uint64_t pBootNs() { return nowMs*1000000; }
static auto nx_ac_profile=+[](){return daily;};
static auto nx_ac_awake=+[](){return awake;};
static bool nx_touch_supply_ready() {return touch;}
namespace nx_wcn_dma { static bool ready(){return dma;} }
static auto nx_battery_request=+[](int v){assert(!v);return owner;};
static void sheng_power_policy_set_ac(int v) {pm=v;}
static nx_scpq::InputCache nxInputCache{};
static int (*nx_battery_ac_cached)();
static int fakeBatteryInput=-1;
static unsigned cachedCalls=0;
static nx_ac::Sync nxAc{};
struct IOPMrootDomain {
    int receivePowerNotification(UInt32 mask) {
        assert(!mapped && awake && !owner && daily && touch && dma && nxWcnStackStarted);
        nx_usb::ObserverGuard guard;
        assert(guard.ready());
        assert(mask==(connected ? 24u : 8u));
        if (reject) return -1;
        ++events;
        return kIOReturnSuccess;
    }
} domain;
namespace IOService {
static IOPMrootDomain *getPMRootDomain() {return vanish ? nullptr : &domain;}
}
template<class Sample>
static int nx_monitor_call(bool (*ready)(),Sample sample) {
    if (!ready() || !dma || !touch || !nxWcnStackStarted) return -EBUSY;
    ++samples;
    Bus bus;
    mapped=true;
    int rc=sample(bus.arb,[&](int apid,uint8_t reg,uint8_t *v) {
        const auto a=usbSupply::trace[bus.calls++ % usbSupply::length];
        assert(apid==ids[a.page] && reg==a.reg);
        *v=a.value;
        if (!connected) {
            if (a.page==1 && reg==6) *v=7;
            if (a.page==2 && reg==11) *v=1;
            if (a.page==3 && reg==16) *v=4;
        }
        return 0;
    },ready);
    assert(bus.calls==usbSupply::all);
    mapped=false;
    return rc;
}
#include "nx_ac_impl.inc"
int main() {
    auto next=[](){nowMs+=1500; return nx_ac_sync(1);};
    assert(nx_ac_sync(0)==-1 && nx_ac_sync(2)==-EINVAL);
    assert(nx_power_input_cached()==-1);
    nx_battery_ac_cached=+[](){ ++cachedCalls; return fakeBatteryInput; };
    assert(nx_power_input_cached()==-1 && cachedCalls==1);
    daily=false; assert(next()==-ENOTSUP); daily=true;
    owner=1; assert(next()==-ENOTSUP); owner=0;
    awake=false; assert(next()==-EBUSY); awake=true;
    dma=false; assert(next()==-EBUSY); dma=true;
    assert(!samples && !events && pm==-1);
    assert(!next() && nx_ac_sync(0)==-1 && nxInputCache.read(nowMs)==-1);
    assert(!next() && nx_ac_sync(0)==1 && nxInputCache.read(nowMs)==1);
    assert(nx_power_input_cached()==1 && cachedCalls==1);
    assert(!next() && events==1 && pm==1 && samples==3);
    connected=false;
    assert(!next() && nx_ac_sync(0)==-1 && nxInputCache.read(nowMs)==-1);
    reject=true; assert(next()==-EIO && pm==1 && nx_ac_sync(0)==-1); reject=false;
    vanish=true; assert(!next() && next()==-EBUSY && pm==1); vanish=false;
    assert(!next() && !next() && pm==0 && events==2 && nx_ac_sync(0)==0);
    assert(nxInputCache.read(nowMs)==0);
    nowMs+=4000;
    assert(nx_ac_sync(0)==-1 && nxInputCache.read(nowMs)==-1 && events==2);
    fakeBatteryInput=1;
    assert(nx_power_input_cached()==1 && cachedCalls==2);
    fakeBatteryInput=0;
    assert(nx_power_input_cached()==0 && cachedCalls==3);
    assert(events==2);
    assert(deliver(2)==-EINVAL);
}
