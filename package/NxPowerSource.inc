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
// This additional opt-in affects only IOPMPowerSource, never the DSP, charger
// or radio. There is no automatic restart after teardown in the same boot.
namespace nx_publish {
enum : unsigned { Off, Ready, Starting, Live, Withdrawing, Ended };
static unsigned state;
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
} // namespace nx_publish

// PMIC traffic must not wait for service matching or powerd notifications.
// Start only after two distinct, valid 10 s rounds. If the session stops,
// withdraw the source instead of announcing a dead or disconnected pack.
static void nxPowerThread(void *manual, wait_result_t) {
    thread_set_thread_name(current_thread(), "nx-battery");
    NxPowerSource *source = nullptr;
    uint64_t last = 0;
    bool seen = false;
    unsigned invalid = 0;
    for (;;) {
        IOSleep(1000);
        if (manual && nx_publish::load() == nx_publish::Withdrawing) break;
        nx_battery::Reading r{};
        const auto now = nx_battery_copy(&r);
        if (!r.publishable()) {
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
        if (!seen) { seen = true; continue; }
        if (!source) {
            if (manual && !nx_register_battery_class()) return;
            source = OSTypeAlloc(NxPowerSource);
            if (!source || !source->init() || !source->attach(IOService::getPlatform())) {
                if (source) source->release();
                return;
            }
            // Class initialization and attachment may sleep. Resample to
            // avoid publishing a stale reading after a disconnect or timeout.
            if (manual) {
                const auto check = nx_battery_copy(&r);
                if (check < last || check - last >= nx_battery::Reading::maxAgeMs ||
                    r.sampledMs < last || !r.publishable() ||
                    !nx_publish::change(nx_publish::Starting, nx_publish::Live)) break;
                last = r.sampledMs;
            }
            source->apply(r);
            source->registerService();
        } else source->apply(r);
    }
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
