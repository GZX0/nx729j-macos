// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included by ShengBattery.cpp only on the NX729J macOS build.
#include "NxBatteryState.h"
#include <kern/thread.h>
#if defined(KERNEL) || defined(XNU_KERNEL_PRIVATE)
#include <sys/errno.h>
#else
#include <errno.h>
#endif

extern "C" int nx_battery_request(int);
extern "C" int nx_battery_cycle_start(void);
extern "C" int nx_ac_notify(int);
extern "C" bool nx_register_battery_class(void);

class NxPowerSource : public IOPMPowerSource {
    OSDeclareDefaultStructors(NxPowerSource)
public:
    // No charge-current, USB, thermal, or power-policy calls on this path.
    void apply(const nx_battery::Reading &r) {
        setBatteryInstalled(true);
        setExternalConnected(r.usb == 1);
        setIsCharging(r.charging());
        setCurrentCapacity(unsigned(r.percent));
        setMaxCapacity(100);
        if (r.cycles>=0 && r.cycles<65535) setCycleCount(unsigned(r.cycles));
        setVoltage(unsigned(r.millivolts()));
        setAmperage(r.milliamps());
        setTimeRemaining(0xffff);
        flag("FullyCharged", r.status == 4);
        flag("AppleRawExternalConnected", r.usb == 1);
        // PMIC sample is in tenths, IORegistry uses hundredths of a degree.
        const OSSymbol *temp = OSSymbol::withCString("Temperature");
        OSNumber *value = OSNumber::withNumber((unsigned long long)(int64_t(r.deciC) * 10), 32);
        if (temp && value) setPSProperty(temp, value);
        OSSafeReleaseNULL(value);
        OSSafeReleaseNULL(temp);
        updateStatus();
    }
private:
    void flag(const char *name, bool enabled) {
        const OSSymbol *key = OSSymbol::withCString(name);
        if (key) setPSProperty(key, enabled ? kOSBooleanTrue : kOSBooleanFalse);
        OSSafeReleaseNULL(key);
    }
};
OSDefineMetaClassAndStructors(NxPowerSource, IOPMPowerSource)

// The online sampler is started separately, after Wi-Fi ownership checks.
// This additional opt-in publishes to IOPMPowerSource and the root power
// domain. There is no automatic restart after teardown in the same boot.
namespace nx_publish {
enum : unsigned { Off, Ready, Starting, Live, Withdrawing, Ended };
static unsigned state;
static uint64_t confirmed;
static void cache(uint64_t word) { __atomic_store_n(&confirmed,word,__ATOMIC_RELEASE); }
static unsigned load() { return __atomic_load_n(&state, __ATOMIC_ACQUIRE); }
static bool change(unsigned from, unsigned to) {
    return __atomic_compare_exchange_n(&state, &from, to, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}
static bool eligible() {
    // State 3 is reachable only through nx-co=1 and a successful manual
    // nxbat_start claim. Never treat "thread launched" as a PMIC reading.
    if (nx_battery_request(0) != 3) return false;
    nx_battery::Reading r{};
    const auto now = nx_battery_copy(&r);
    return r.phase == 6 && r.fresh(now, nx_battery::Reading::maxAgeMs).publishable();
}

struct CycleRequest {
    unsigned attempts=0;
    bool done=false;
    // Only local admission failures can wait for another window. The
    // PMIC worker owns the packet and deadline after a successful enqueue.
    void consider(const nx_battery::Reading &r) {
        if (done || attempts>=3 || load()!=Live || r.phase!=6) return;
        if (r.cycles>=0) { done=true; return; }
        ++attempts;
        const int rc=nx_battery_cycle_start();
        done=rc!=-EAGAIN && rc!=-EBUSY;
    }
};
// The daily SCPQ sampler is excluded by the ADSP profile. This path
// only consumes USB_ONLINE from complete, timed PMIC GET sequences.
// Never derive external supply from battery current or charging status.
struct Adapter {
    int candidate=-1, sent=-1;
    uint64_t sampled=0;
    void invalidate() {
        cache(0);
        candidate=-1;
    }
    void observe(const nx_battery::Reading &r,uint64_t now,bool attached) {
        constexpr auto limit=nx_battery::Reading::maxAgeMs;
        if (!r.fresh(now,limit).publishable()) { invalidate(); return; }
        if (candidate==r.usb && r.sampledMs==sampled) return;
        const bool agree=attached && candidate==r.usb && r.sampledMs>sampled &&
                         now>=sampled && now-sampled<limit;
        candidate=r.usb;
        sampled=r.sampledMs;
        if (!agree || (sent!=candidate && nx_ac_notify(candidate))) {
            cache(0);
            return;
        }
        sent=candidate;
        cache(sampled <= (UINT64_MAX>>2) ? (sampled<<2) | unsigned(sent+1) : 0);
    }
};
} // namespace nx_publish

// Recheck the live sample even when the publisher is between wakeups.
// This reads a cached value only. No GLINK traffic or source registration.
extern "C" int nx_battery_ac_cached(void) {
    const auto word=__atomic_load_n(&nx_publish::confirmed,__ATOMIC_ACQUIRE);
    if (!word || nx_publish::load()==nx_publish::Withdrawing) return -1;
    const int input=int(word&3)-1;
    nx_battery::Reading r{};
    const auto now=nx_battery_copy(&r);
    return r.sampledMs==(word>>2) && r.usb==input && r.fresh(now,nx_battery::Reading::maxAgeMs).publishable() &&
           __atomic_load_n(&nx_publish::confirmed,__ATOMIC_ACQUIRE)==word &&
           nx_publish::load()!=nx_publish::Withdrawing ? input : -1;
}

// PMIC traffic must not wait for service matching or powerd notifications.
// Start only after two distinct, valid 10 s rounds. If the session stops,
// withdraw the source instead of announcing a dead or disconnected pack.
static void nxPowerThread(void *manual, wait_result_t) {
    thread_set_thread_name(current_thread(), "nx-battery");
    NxPowerSource *source = nullptr;
    nx_publish::Adapter adapter{};
    nx_publish::CycleRequest cycles{};
    uint64_t last = 0;
    bool seen = false;
    unsigned invalid = 0;
    for (;;) {
        IOSleep(1000);
        if (manual && nx_publish::load() == nx_publish::Withdrawing) break;
        nx_battery::Reading r{};
        const auto now = nx_battery_copy(&r);
        if (!r.fresh(now,nx_battery::Reading::maxAgeMs).publishable()) {
            adapter.invalidate();
            // Do not create a second service when the cable changes between
            // GETs. Never refresh powerd with an incoherent reading. Drop the
            // service once the last value sent to powerd is 30 s old.
            if (r.phase == 8 || r.phase == 9) break;
            if (source && (now < last || now - last >= nx_battery::Reading::maxAgeMs)) break;
            if (!source && ++invalid >= 120) break;
            if (!source) seen = false;
            continue;
        }
        invalid = 0;
        // A delayed reader can skip an entire validity window. A recent
        // second sample does not make an expired first reading usable.
        if (!source && seen && (now < last || now - last >= nx_battery::Reading::maxAgeMs))
            seen = false;
        if (seen && r.sampledMs == last) continue;
        last = r.sampledMs;
        if (!seen) { seen = true; adapter.observe(r,now,false); continue; }
        if (!source) {
            if (manual && !nx_register_battery_class()) return;
            source = OSTypeAlloc(NxPowerSource);
            if (!source || !source->init() || !source->attach(IOService::getPlatform())) {
                if (source) source->release();
                return;
            }
            // Class initialization and attachment may sleep. Resample to
            // avoid publishing a stale reading after a disconnect or timeout.
            const auto check = nx_battery_copy(&r);
            if (check < last || check - last >= nx_battery::Reading::maxAgeMs ||
                r.sampledMs < last || r.sampledMs > check || !r.publishable() ||
                (manual && !nx_publish::change(nx_publish::Starting, nx_publish::Live))) break;
            last = r.sampledMs;
            source->apply(r);
            source->registerService();
        } else source->apply(r);
        // Service matching and updateStatus may sleep. Recheck after
        // both and never send an old AC edge after withdrawal.
        nx_battery::Reading check{};
        const auto checkedAt=nx_battery_copy(&check);
        if (manual && nx_publish::load()!=nx_publish::Live) break;
        if (check.sampledMs==last && check.usb==r.usb)
            adapter.observe(check,checkedAt,true);
        else adapter.invalidate();
        if (manual && check.sampledMs==last && check.fresh(checkedAt,nx_battery::Reading::maxAgeMs).publishable())
            cycles.consider(check);
    }
    adapter.invalidate();
    if (source) {
        source->terminate();
        source->release();
    }
}
extern "C" void nx_power_source_start(void) {
    thread_t thread = nullptr;
    if (kernel_thread_start(nxPowerThread, nullptr, &thread) == KERN_SUCCESS)
        thread_deallocate(thread);
}

static void nxOnlinePowerThread(void *, wait_result_t result) {
    nxPowerThread(&nx_publish::state, result);
    __atomic_store_n(&nx_publish::state, nx_publish::Ended, __ATOMIC_RELEASE);
}

extern "C" int nx_battery_publish(int action) {
    using namespace nx_publish;
    const unsigned current = load();
    if (action == -1) return int(current == Off && eligible() ? Ready : current);
    if (action == 0) {
        if (change(Starting, Withdrawing) || change(Live, Withdrawing)) return 0;
        return -EALREADY;
    }
    if (action != 1) return -EINVAL;
    if (current != Off) return -EALREADY;
    if (!eligible()) return -EAGAIN;
    if (!change(Off, Starting)) return -EALREADY;
    thread_t thread = nullptr;
    if (kernel_thread_start(nxOnlinePowerThread, nullptr, &thread) != KERN_SUCCESS) {
        __atomic_store_n(&state, Ended, __ATOMIC_RELEASE);
        return -ENOMEM;
    }
    thread_deallocate(thread);
    return 0;
}
