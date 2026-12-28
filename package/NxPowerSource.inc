// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included by ShengBattery.cpp only on the NX729J macOS build.
#include "NxBatteryState.h"
#include <kern/thread.h>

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

// PMIC traffic must not wait for service matching or powerd notifications.
// Start only after two distinct, valid 10 s rounds. If the session stops,
// withdraw the source instead of announcing a dead or disconnected pack.
static void nxPowerThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "nx-battery");
    NxPowerSource *source = nullptr;
    uint64_t last = 0;
    bool seen = false;
    unsigned invalid = 0;
    for (;;) {
        IOSleep(1000);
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
            source = OSTypeAlloc(NxPowerSource);
            if (!source || !source->init() || !source->attach(IOService::getPlatform())) {
                if (source) source->release();
                return;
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
