// SPDX-License-Identifier: BSD-2-Clause-Patent
// Direct digitizer for the NX729J internal panel. Included by
// NxTouchMouse.cpp to share its deferred IOHIDFamily registration.
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IONotifier.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <pexpert/pexpert.h>
#include "NxScreenReport.h"

extern "C" bool nx_legacy_landscape(void);
extern "C" bool nx_touch_supply_ready(void);

namespace nxscreen {
// Preserve the PE reader's eight counters. Step 10 means that we are
// awaiting an event service, 11 bound its display, 12 failed to bind.
static unsigned stage = 10;
struct Sample {
    const nxgoodix::Point *points;
    unsigned count;
    bool sent;
    bool releaseOnly = false;
};

// Match NativeLegacyDisplay::containerID and its IOMFBUUID, including
// the zero seed fallback. The seed and UUID never enter the diagnostic log.
static void displayID(char (&text)[37]) {
    uint64_t seed = 0;
    if (auto *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane)) {
        auto *id = OSDynamicCast(OSData, chosen->getProperty("unique-chip-id"));
        if (id && id->getLength() >= sizeof seed) memcpy(&seed, id->getBytesNoCopy(), sizeof seed);
        chosen->release();
    }
    uint64_t h = 0xcbf29ce484222325ULL;
    auto add = [&h](uint8_t b) { h = (h ^ b) * 0x100000001b3ULL; };
    for (unsigned i = 0; i < 8; ++i) add(uint8_t(seed >> (8 * i)));
    constexpr char hex[] = "0123456789ABCDEF";
    unsigned pos = 0;
    for (unsigned half = 0; half < 2; ++half) {
        for (const char *p = "builtin-display-container"; *p; ++p) add(uint8_t(*p));
        add(uint8_t(half));
        for (unsigned i = 0; i < 8; ++i) {
            const unsigned at = 8 * half + i;
            if (at == 4 || at == 6 || at == 8 || at == 10) text[pos++] = '-';
            uint8_t b = uint8_t(h >> (8 * i));
            if (at == 6) b = (b & 15) | 0x50;
            if (at == 8) b = (b & 63) | 0x80;
            text[pos++] = hex[b >> 4];
            text[pos++] = hex[b & 15];
        }
    }
    text[pos] = 0;
}
} // namespace nxscreen

class NxTouchScreen : public IOHIDDevice {
    OSDeclareDefaultStructors(NxTouchScreen)
    IOWorkLoop *loop = nullptr;
    IOCommandGate *gate = nullptr;
    IOTimerEventSource *retry = nullptr;
    IOBufferMemoryDescriptor *report = nullptr;
    IONotifier *notifier = nullptr;
    char uuid[37] = {};
    bool gateAdded = false, timerAdded = false, stopping = false, sending = false, suppressed = false;
    bool landscape = false, twoFingerScroll = false;
    // One writer on the IOHID work loop except for the requested mode.
    // Readers can sample individual counters without taking the HID gate.
    enum Counter { Mode, PairFrames, Starts, Moves, Finishes, Aborts, HidErrors, CounterCount };
    uint32_t counters[CounterCount] = {};
    unsigned liveScroll = 0;
    void count(Counter index) { __atomic_fetch_add(&counters[index], 1u, __ATOMIC_RELAXED); }
    bool scrollAvailable() const {
        return __atomic_load_n(&liveScroll, __ATOMIC_ACQUIRE) && nx_screen_stage() == 11 &&
               nx_touch_supply_ready();
    }
    nxscreen::VerticalPan pan{};
    nxscreen::Router router{};
    uint8_t packet[nxscreen::bytes] = {};
    enum { None, Cancel, Lift } pending = None;

    // WindowServer checks the event service when it is first published.
    // Match only our own descendants, including an intervening HID interface.
    static bool published(void *target, void *, IOService *service, IONotifier *) {
        auto *self = static_cast<NxTouchScreen *>(target);
        for (auto *p = service->getProvider(); p; p = p->getProvider()) {
            if (p != self) continue;
            const bool bound = service->setProperty("displayUUID", self->uuid);
            __atomic_store_n(&nxscreen::stage, bound ? 11u : 12u, __ATOMIC_RELEASE);
            IOLog("NXTOUCH screen event bound=%u\n", unsigned(bound));
            break;
        }
        return true;
    }
    void unsubscribe() {
        if (notifier) {
            notifier->remove();
            notifier = nullptr;
        }
    }
    IOReturn send() {
        sending = true;
        report->setLength(sizeof packet);
        const IOReturn rc = report->writeBytes(0, packet, sizeof packet) == sizeof packet
            ? handleReport(report, kIOHIDReportTypeInput, 0) : kIOReturnNoSpace;
        if (rc) count(HidErrors);
        sending = false;
        return rc;
    }
    // A cancelled gesture needs two edges. Keep the exact affected slots,
    // even if a failed scan included a lift and a new contact together.
    IOReturn drain() {
        while (pending != None) {
            const IOReturn rc = send();
            if (rc) {
                if (!stopping) retry->setTimeoutMS(50);
                return rc;
            }
            if (pending == Lift) {
                pending = None;
            } else {
                for (unsigned i = 1; i < sizeof packet; i += 6)
                    if (packet[i]) packet[i] = 0x04;
                pending = Lift;
            }
        }
        return kIOReturnSuccess;
    }
    static void retryRelease(OSObject *owner, IOTimerEventSource *) {
        auto *self = static_cast<NxTouchScreen *>(owner);
        if (!self->stopping && !self->sending) self->drain();
    }
    IOReturn releaseContacts() {
        if (pending == None && router.cancel(packet)) {
            pending = Cancel;
            router = {};
        }
        return drain();
    }
    IOReturn cancelContacts(bool released = false) {
        pan = {};
        suppressed = !released;
        return releaseContacts();
    }
    IOReturn submit(nxscreen::Sample *s, const nxgoodix::Point *points, unsigned count) {
        if (!count && !router.active()) return kIOReturnSuccess;
        if (!router.update(points, count, packet, landscape)) {
            cancelContacts();
            return kIOReturnBadArgument;
        }
        s->sent = true;
        const IOReturn rc = send();
        if (rc) {
            // Delivery can fail after partial consumption. Never resend a
            // press or drag. Cancel all tips, preserving any simultaneous ups.
            pan = {};
            suppressed = s->count != 0;
            pending = count ? Cancel : Lift;
            for (unsigned i = 1; i < sizeof packet; i += 6)
                if (packet[i] & 1) packet[i] = 0x0f;
            router = {};
            retry->setTimeoutMS(50);
        }
        return rc;
    }
    IOReturn update(nxscreen::Sample *s) {
        if (sending || stopping) return kIOReturnNotReady;
        if (!s || s->releaseOnly) {
            if (pan.scrolling()) count(Aborts);
            return cancelContacts(s != nullptr);
        }
        if (suppressed || pending != None) {
            // No new gesture until the sensor itself reports all fingers up.
            suppressed = s->count != 0;
            return drain();
        }
        // A write from SSH cannot reclassify a touch already in progress,
        // revive a suppressed finger or interrupt an outstanding release.
        if (s->count && !router.active())
            twoFingerScroll = __atomic_load_n(&counters[Mode], __ATOMIC_ACQUIRE) == 1;
        if (s->count == 2) count(PairFrames);
        if (twoFingerScroll) {
            using Pan = nxscreen::VerticalPan;
            uint64_t ns = 0;
            absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
            switch (pan.step(s->points, s->count, landscape, ns / 1000000)) {
                case Pan::Direct: break;
                // A stale all-up scan must cancel the drag without
                // suppressing the user's next, unrelated gesture.
                case Pan::Abort:
                    count(Aborts);
                    return cancelContacts(s->count == 0);
                case Pan::Finish: {
                    // Never turn the trailing finger into a fresh tap.
                    suppressed = s->count != 0;
                    const IOReturn rc = submit(s, nullptr, 0);
                    count(rc ? Aborts : Finishes);
                    return rc;
                }
                case Pan::Begin: {
                    // End both native slots with Untouch and release before
                    // reusing a slot. Deliver the initial displacement in
                    // this scan so an immediate lift cannot become a tap.
                    const IOReturn rc = releaseContacts();
                    if (rc) { pan = {}; suppressed = true; return rc; }
                    const IOReturn down = submit(s, &pan.anchor, 1);
                    if (down) return down;
                    const IOReturn moved = submit(s, &pan.current, 1);
                    if (!moved) count(Starts);
                    return moved;
                }
                case Pan::Move: {
                    const IOReturn rc = submit(s, &pan.current, 1);
                    count(rc ? Aborts : Moves);
                    return rc;
                }
            }
        }
        return submit(s, s->points, s->count);
    }
    static IOReturn action(OSObject *owner, void *sample, void *, void *, void *) {
        return static_cast<NxTouchScreen *>(owner)->update(static_cast<nxscreen::Sample *>(sample));
    }
public:
    int scrollMode(int value) {
        if (value < -1 || value > 1 || !scrollAvailable()) return -1;
        if (value == -1) return int(__atomic_load_n(&counters[Mode], __ATOMIC_ACQUIRE));
        __atomic_store_n(&counters[Mode], uint32_t(value), __ATOMIC_RELEASE);
        return value;
    }
    int scrollCounters(uint32_t *out, unsigned n) const {
        if (!out || n != CounterCount || !scrollAvailable()) return -1;
        for (unsigned i = 0; i < n; ++i)
            out[i] = __atomic_load_n(&counters[i], __ATOMIC_RELAXED);
        return CounterCount;
    }
    IOWorkLoop *getWorkLoop() const override { return loop; }
    OSString *newTransportString() const override { return OSString::withCString("SPI"); }
    OSString *newProductString() const override { return OSString::withCString("NX729J GT9916R Screen"); }
    OSNumber *newVendorIDNumber() const override { return OSNumber::withNumber(0x27c6, 32); }
    OSNumber *newProductIDNumber() const override { return OSNumber::withNumber(0x9916, 32); }
    OSNumber *newPrimaryUsagePageNumber() const override { return OSNumber::withNumber(0x0d, 32); }
    OSNumber *newPrimaryUsageNumber() const override { return OSNumber::withNumber(0x04, 32); }
    IOReturn newReportDescriptor(IOMemoryDescriptor **out) const override {
        if (!out) return kIOReturnBadArgument;
        *out = nullptr;
        if (nx_legacy_landscape() != landscape) return kIOReturnNotReady;
        auto *buffer = IOBufferMemoryDescriptor::withCapacity(nxscreen::descriptorBytes, kIODirectionNone);
        if (!buffer) return kIOReturnNoMemory;
        buffer->setLength(nxscreen::descriptorBytes);
        if (!nxscreen::writeDescriptor(*buffer, landscape)) {
            buffer->release();
            return kIOReturnNoSpace;
        }
        *out = buffer;
        return kIOReturnSuccess;
    }
    bool start(IOService *provider) override {
        landscape = nx_legacy_landscape();
        unsigned scroll = 0, panel = 0, touch = 0;
        counters[Mode] = PE_parse_boot_argn("nx-scroll", &scroll, sizeof scroll) && scroll == 1;
        // Only the native landscape NX729J digitizer may accept online
        // changes. Goodix identification and HID publication are also
        // required at the time of each request. Leave other boots alone.
        liveScroll = landscape && PE_parse_boot_argn("nx-panel", &panel, sizeof panel) && panel == 4 &&
                     PE_parse_boot_argn("nx-touch", &touch, sizeof touch) && touch == 2;
        loop = IOWorkLoop::workLoop();
        if (!loop) return false;
        gate = IOCommandGate::commandGate(this);
        if (!gate || loop->addEventSource(gate)) return false;
        gateAdded = true;
        retry = IOTimerEventSource::timerEventSource(this, retryRelease);
        if (!retry || loop->addEventSource(retry)) return false;
        timerAdded = true;
        report = IOBufferMemoryDescriptor::withCapacity(sizeof packet, kIODirectionNone);
        nxscreen::displayID(uuid);
        if (!report || !setProperty("Built-In", true) || !setProperty("DisplayIntegrated", true) ||
            !setProperty("HIDDefaultBehavior", true) || !setProperty("DigitizerCollectionDispatch", true) ||
            !setProperty("displayUUID", uuid) || !setProperty("kUSBContainerID", uuid)) return false;
        auto *match = IOService::serviceMatching("IOHIDEventService");
        if (!match) return false;
        notifier = IOService::addMatchingNotification(gIOFirstPublishNotification, match, published, this, nullptr);
        match->release();
        if (!notifier) return false;
        if (!IOHIDDevice::start(provider)) {
            unsubscribe();
            return false;
        }
        return true;
    }
    IOReturn deliver(nxscreen::Sample *sample) { return gate->runAction(action, sample); }
    void stop(IOService *provider) override {
        __atomic_store_n(&liveScroll, 0u, __ATOMIC_RELEASE);
        unsubscribe();
        gate->runAction([](OSObject *owner, void *, void *, void *, void *) -> IOReturn {
            auto *self = static_cast<NxTouchScreen *>(owner);
            self->stopping = true;
            self->retry->cancelTimeout();
            return self->sending ? kIOReturnNotReady : self->cancelContacts();
        });
        IOHIDDevice::stop(provider);
    }
    void free() override {
        unsubscribe();
        if (timerAdded) loop->removeEventSource(retry);
        if (gateAdded) loop->removeEventSource(gate);
        OSSafeReleaseNULL(report);
        OSSafeReleaseNULL(retry);
        OSSafeReleaseNULL(gate);
        OSSafeReleaseNULL(loop);
        IOHIDDevice::free();
    }
};
OSDefineMetaClassAndStructors(NxTouchScreen, IOHIDDevice)

static NxTouchScreen *screen;
// The published device keeps its boot reference. These accessors do no I/O
// and never generate an input report, including on a sysctl size query.
extern "C" int nx_scroll_mode(int value) {
    auto *device = __atomic_load_n(&screen, __ATOMIC_ACQUIRE);
    return device ? device->scrollMode(value) : -1;
}
extern "C" int nx_scroll_counters(uint32_t *out, unsigned count) {
    auto *device = __atomic_load_n(&screen, __ATOMIC_ACQUIRE);
    return device ? device->scrollCounters(out, count) : -1;
}
extern "C" unsigned nx_screen_stage(void) {
    return __atomic_load_n(&nxscreen::stage, __ATOMIC_ACQUIRE);
}
extern "C" int nx_screen_attach(IOService *resource) {
    auto *device = new NxTouchScreen;
    if (!device) return kIOReturnNoMemory;
    const bool attached = device->init() && device->attach(resource);
    if (!attached || !device->start(resource)) {
        if (attached) device->detach(resource);
        device->release();
        return kIOReturnNotReady;
    }
    device->registerService();
    __atomic_store_n(&screen, device, __ATOMIC_RELEASE);
    return kIOReturnSuccess;
}
extern "C" int nx_screen_update(const nxgoodix::Point *points, unsigned count) {
    auto *device = __atomic_load_n(&screen, __ATOMIC_ACQUIRE);
    if (!device) return kIOReturnNotReady;
    nxscreen::Sample sample = {points, count, false};
    const IOReturn rc = device->deliver(&sample);
    if (sample.sent) native_hid_input_observed(6, rc);
    return rc;
}
extern "C" void nx_screen_cancel(void) {
    if (auto *device = __atomic_load_n(&screen, __ATOMIC_ACQUIRE)) device->deliver(nullptr);
}
extern "C" void nx_screen_rest_release(void) {
    nxscreen::Sample released = {nullptr, 0, false, true};
    if (auto *device = __atomic_load_n(&screen, __ATOMIC_ACQUIRE)) device->deliver(&released);
}
