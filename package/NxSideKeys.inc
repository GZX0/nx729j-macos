// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J, buttons=2 only. Keep Consumer Control and the single accessibility
// shortcut on separate devices from each other and the direct touchscreen.
#include "NxKeyFilter.h"
#ifdef KERNEL
#include <sys/errno.h>
#else
#include <errno.h>
#endif

namespace nxkeys {
constexpr uint8_t consumerDescriptor[] = {
    0x05,0x0c, 0x09,0x01, 0xa1,0x01,             // Consumer Control
    0x09,0x30, 0x09,0xe9, 0x09,0xea,             // Power, Volume +, Volume -
    0x15,0x00, 0x25,0x01, 0x75,0x01, 0x95,0x03, 0x81,0x02,
    0x75,0x05, 0x95,0x01, 0x81,0x03, 0xc0
};
constexpr uint8_t shortcutDescriptor[] = {
    0x05,0x01, 0x09,0x06, 0xa1,0x01,             // Generic Desktop / Keyboard
    0x05,0x07, 0x19,0xe0, 0x29,0xe7, 0x15,0x00, 0x25,0x01,
    0x75,0x01, 0x95,0x08, 0x81,0x02,
    0x75,0x08, 0x95,0x01, 0x81,0x03,
    0x19,0x00, 0x29,0x6e, 0x25,0x6e, 0x95,0x06, 0x81,0x00, 0xc0
};
} // namespace nxkeys

class NxSideKeys : public IOHIDDevice {
    OSDeclareDefaultStructors(NxSideKeys)
    IOWorkLoop *loop = nullptr;
    IOCommandGate *gate = nullptr;
    IOTimerEventSource *retry = nullptr;
    IOBufferMemoryDescriptor *report = nullptr;
    bool shortcut = false, gateAdded = false, timerAdded = false;
    bool stopping = false, sending = false, releaseDue = false;
    unsigned held = 0;

    IOReturn send(unsigned mask) {
        // Fixed hardware actions only. No keycodes from a sysctl.
        uint8_t data[8] = {};
        if (shortcut && mask) {
            if (mask==1) {data[0]=0x0c;data[2]=0x3e;} // Option + Command + F5
            else if (mask==2 || mask==3) data[2]=mask==2?0x6d:0x6e; // F18 / F19
            else return kIOReturnBadArgument;
        }
        if (!shortcut) data[0] = uint8_t((mask >> 1) & 7);
        const unsigned n = shortcut ? sizeof data : 1;
        sending = true;
        report->setLength(n);
        const IOReturn rc = report->writeBytes(0, data, n) == n
            ? handleReport(report, kIOHIDReportTypeInput, 0) : kIOReturnNoSpace;
        sending = false;
        return rc;
    }
    IOReturn lift() {
        if (!held && !releaseDue) return kIOReturnSuccess;
        const IOReturn rc = send(0);
        held = 0;
        releaseDue = rc != kIOReturnSuccess;
        if (releaseDue && !stopping) retry->setTimeoutMS(50);
        return rc;
    }
    static void retryRelease(OSObject *owner, IOTimerEventSource *) {
        auto *self = static_cast<NxSideKeys *>(owner);
        if (!self->stopping && !self->sending && self->releaseDue) self->lift();
    }
    static IOReturn action(OSObject *owner, void *arg, void *, void *, void *) {
        auto *self = static_cast<NxSideKeys *>(owner);
        const unsigned mask = unsigned(reinterpret_cast<uintptr_t>(arg));
        if (self->stopping || self->sending) return kIOReturnNotReady;
        if (!mask) return self->lift();
        if (self->releaseDue) return kIOReturnNotReady;
        self->held = mask;
        const IOReturn down = self->send(mask);
        // On partial delivery only retry the release. The shortcut always
        // includes both edges in the same gate action, once per chord.
        if (!self->shortcut && !down) return kIOReturnSuccess;
        const IOReturn up = self->lift();
        return down ? down : up;
    }
public:
    void configure(bool keyboard) { shortcut = keyboard; }
    IOWorkLoop *getWorkLoop() const override { return loop; }
    OSString *newTransportString() const override { return OSString::withCString("Virtual"); }
    OSString *newProductString() const override {
        return OSString::withCString(shortcut ? "NX729J Accessibility Key" : "NX729J Side Keys");
    }
    OSNumber *newPrimaryUsagePageNumber() const override { return OSNumber::withNumber(shortcut ? 1 : 12, 32); }
    OSNumber *newPrimaryUsageNumber() const override { return OSNumber::withNumber(shortcut ? 6 : 1, 32); }
    IOReturn newReportDescriptor(IOMemoryDescriptor **out) const override {
        if (!out) return kIOReturnBadArgument;
        *out = shortcut
            ? IOBufferMemoryDescriptor::withBytes(nxkeys::shortcutDescriptor, sizeof nxkeys::shortcutDescriptor, kIODirectionNone)
            : IOBufferMemoryDescriptor::withBytes(nxkeys::consumerDescriptor, sizeof nxkeys::consumerDescriptor, kIODirectionNone);
        return *out ? kIOReturnSuccess : kIOReturnNoMemory;
    }
    bool start(IOService *provider) override {
        loop = IOWorkLoop::workLoop();
        if (!loop) return false;
        gate = IOCommandGate::commandGate(this);
        if (!gate || loop->addEventSource(gate)) return false;
        gateAdded = true;
        retry = IOTimerEventSource::timerEventSource(this, retryRelease);
        if (!retry || loop->addEventSource(retry)) return false;
        timerAdded = true;
        report = IOBufferMemoryDescriptor::withCapacity(shortcut ? 8 : 1, kIODirectionNone);
        return report && setProperty("Built-In", true) && setProperty("HIDDefaultBehavior", true) &&
               IOHIDDevice::start(provider);
    }
    IOReturn deliver(unsigned mask) {
        return gate->runAction(action, reinterpret_cast<void *>(uintptr_t(mask)));
    }
    void stop(IOService *provider) override {
        gate->runAction([](OSObject *owner, void *, void *, void *, void *) -> IOReturn {
            auto *self = static_cast<NxSideKeys *>(owner);
            self->stopping = true;
            self->retry->cancelTimeout();
            return self->sending ? kIOReturnNotReady : self->lift();
        });
        IOHIDDevice::stop(provider);
    }
    void free() override {
        if (timerAdded) loop->removeEventSource(retry);
        if (gateAdded) loop->removeEventSource(gate);
        OSSafeReleaseNULL(report);
        OSSafeReleaseNULL(retry);
        OSSafeReleaseNULL(gate);
        OSSafeReleaseNULL(loop);
        IOHIDDevice::free();
    }
};
OSDefineMetaClassAndStructors(NxSideKeys, IOHIDDevice)

namespace nxkeys {
static NxSideKeys *consumer, *accessibility;
static NxSideKeys *attach(IOService *resource, bool keyboard) {
    auto *device = new NxSideKeys;
    if (!device) return nullptr;
    device->configure(keyboard);
    const bool attached = device->init() && device->attach(resource);
    if (!attached || !device->start(resource)) {
        if (attached) device->detach(resource);
        device->release();
        return nullptr;
    }
    device->registerService();
    return device;
}
// The sole producer is the polling thread, started after both attachments.
static Filter filter{};
static unsigned last;
static bool powerDown, candidate;
static uint64_t started, lastSample, published, inhibited;
static uint64_t holdPublished;
static uint32_t holds;
} // namespace nxkeys

extern "C" int nx_keys_attach(IOService *resource) {
    if (!resource || nxkeys::consumer || nxkeys::accessibility) return kIOReturnNotReady;
    auto *buttons = nxkeys::attach(resource, false);
    if (!buttons) return kIOReturnNotReady;
    auto *keyboard = nxkeys::attach(resource, true);
    if (!keyboard) {
        buttons->terminate();
        buttons->release();
        return kIOReturnNotReady;
    }
    nxkeys::consumer = buttons;
    nxkeys::accessibility = keyboard;
    IOLog("NXKEYS ready for physical input\n");
    return kIOReturnSuccess;
}

extern "C" {
bool nx_display_active(void);
int nx_game_enable(int value);
void nx_game_tick(uint64_t now,bool allowed,int (*send)(unsigned));
// Debounced power state transitions, then eligible display-off taps.
// No raw key states or absolute timestamps.
volatile uint32_t nx_power_key_stats[3];
}

extern "C" int nx_game_keys(int value) {
    if (value==1 && (!nxkeys::consumer || !nxkeys::accessibility ||
        nx_screen_stage()!=11 || !nx_display_active())) return -EBUSY;
    return nx_game_enable(value);
}
static int nx_game_send(unsigned edge) {
    if ((edge!=1 && edge!=2) || !nx_display_active() || nx_screen_stage()!=11)
        return kIOReturnNotReady;
    const int rc=nxkeys::accessibility->deliver(edge+1);
    native_hid_input_observed(5,rc);
    return rc;
}

// Read-only, short-lived sequence. A delayed reader cannot replay an old
// press after an automatic display sleep, a login or a long scheduling gap.
static uint32_t nx_recent_press(uint64_t *published, volatile uint32_t *sequence) {
    const auto when = __atomic_load_n(published, __ATOMIC_ACQUIRE);
    if (!when || !nx_display_active()) return 0;
    uint64_t ns;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    if (ns < when || ns - when >= 1000000000ull) return 0;
    const auto seq = __atomic_load_n(sequence, __ATOMIC_RELAXED);
    return __atomic_load_n(published, __ATOMIC_ACQUIRE) == when ? seq : 0;
}

extern "C" uint32_t nx_display_tap(void) {
    return nx_recent_press(&nxkeys::published, &nx_power_key_stats[2]);
}

extern "C" uint32_t nx_display_hold(void) {
    return nx_recent_press(&nxkeys::holdPublished, &nxkeys::holds);
}

extern "C" int nx_keys_sample(unsigned raw, bool valid) {
    if (!nxkeys::consumer || !nxkeys::accessibility) return kIOReturnNotReady;
    uint64_t ns;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    const auto ms = ns / 1000000;
    valid = valid && nx_screen_stage() == 11;
    const auto next = nxkeys::filter.sample(raw, valid, ms);
    constexpr unsigned power = 2u;
    const bool down = (next.mask & power) != 0;
    const bool edge = down != nxkeys::powerDown;
    const bool continuous = valid && ms >= nxkeys::lastSample && ms - nxkeys::lastSample <= 40;
    nxkeys::lastSample = ms;
    const bool lit = nx_display_active();
    if (!continuous || !lit || (raw & ~power)) nxkeys::inhibited = ms;
    if ((raw || !continuous || !lit) && __atomic_load_n(&nxkeys::published, __ATOMIC_RELAXED))
        __atomic_store_n(&nxkeys::published, uint64_t(0), __ATOMIC_RELEASE);
    if ((raw || !continuous || !lit) && __atomic_load_n(&nxkeys::holdPublished, __ATOMIC_RELAXED))
        __atomic_store_n(&nxkeys::holdPublished, uint64_t(0), __ATOMIC_RELEASE);
    if (edge) {
        nxkeys::powerDown = down;
        __atomic_fetch_add(&nx_power_key_stats[down ? 0 : 1], 1u, __ATOMIC_RELAXED);
        // Sample before delivering the HID press. A wake tap must never
        // turn into a display-off request when the panel comes back on.
        if (down) {
            nxkeys::started = ms;
            nxkeys::candidate = raw == power && lit && ms - nxkeys::inhibited >= 60;
        }
    }
    if (!continuous || (raw & ~power) ||
        (nxkeys::candidate && (ms - nxkeys::started > 2500 || !lit)))
        nxkeys::candidate = false;
    const bool changed = next.mask != nxkeys::last;
    nxkeys::last = next.mask;
    int rc = 0;
    if (changed) {
        rc = nxkeys::consumer->deliver(next.mask);
        if (rc) nxkeys::candidate = false;
        native_hid_input_observed(5, rc);
        IOLog("NXKEYS consumer active=%u result=%d\n", unsigned(next.mask != 0), rc);
    }
    if (edge && !down) {
        if (nxkeys::candidate && !raw && nx_display_active()) {
            const uint64_t duration = ms - nxkeys::started;
            if (duration >= 30 && duration <= 500) {
                __atomic_fetch_add(&nx_power_key_stats[2], 1u, __ATOMIC_RELAXED);
                __atomic_store_n(&nxkeys::published, ns, __ATOMIC_RELEASE);
            } else if (duration >= 1200 && duration <= 2500) {
                // Release only. No automatic action while held. Native HID
                // edges and the PMIC's forced-reset path stay untouched.
                __atomic_fetch_add(&nxkeys::holds, 1u, __ATOMIC_RELAXED);
                __atomic_store_n(&nxkeys::holdPublished, ns, __ATOMIC_RELEASE);
            }
        }
        nxkeys::candidate = false;
    }
    if (!rc && next.shortcut && !next.mask) {
        rc = nxkeys::accessibility->deliver(1);
        native_hid_input_observed(5, rc);
        IOLog("NXKEYS accessibility result=%d\n", rc);
    }
    nx_game_tick(ms, continuous && lit && !raw && !next.mask && !changed && !next.shortcut && !rc,
                 nx_game_send);
    return rc;
}
