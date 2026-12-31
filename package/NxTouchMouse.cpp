// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J portrait GT9916 -> ordinary three-byte relative HID mouse. The
// device has no keyboard or digitizer collections. A genuine tap generates
// both edges of a click on lift, so losing contact mid-drag holds no button.
#include <IOKit/hid/IOHIDDevice.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOCommandGate.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <kern/clock.h>
#include <libkern/c++/OSString.h>
#include "NxTouchMouse.h"

extern "C" void native_hid_input_observed(unsigned, int);

namespace {
constexpr uint8_t mouseDescriptor[] = {
    0x05,0x01, 0x09,0x02, 0xa1,0x01, 0x09,0x01, 0xa1,0x00, // Mouse, Pointer
    0x05,0x09, 0x19,0x01, 0x29,0x03, 0x15,0x00, 0x25,0x01,
    0x95,0x03, 0x75,0x01, 0x81,0x02,                     // 3 buttons
    0x95,0x01, 0x75,0x05, 0x81,0x03,                     // padding
    0x05,0x01, 0x09,0x30, 0x09,0x31, 0x15,0x81, 0x25,0x7f,
    0x75,0x08, 0x95,0x02, 0x81,0x06, 0xc0,0xc0           // signed relative X,Y
};
struct Scan {
    unsigned count;
    int x, y;
    unsigned id;
    bool sent;
};
// The panel reports 16 units per physical pixel. Retain fractional movement
// across scans and leave acceleration and logical display scaling to macOS.
constexpr int unitsPerCount = 32;
constexpr int tapSlop = 10 * 16;
constexpr int maxStep = 512 * 16;
int clampDelta(int delta) { return delta < -127 ? -127 : (delta > 127 ? 127 : delta); }
}

class NxTouchMouse : public IOHIDDevice {
    OSDeclareDefaultStructors(NxTouchMouse)
    IOWorkLoop *loop = nullptr;
    IOCommandGate *gate = nullptr;
    IOTimerEventSource *retry = nullptr;
    IOBufferMemoryDescriptor *report = nullptr;
    bool gateAdded = false, timerAdded = false, stopping = false, sending = false, releaseDue = false;
    enum { Idle, Tracking, Moving, Suppressed } phase = Idle;
    unsigned finger = 0;
    int baseX = 0, baseY = 0;
    uint64_t began = 0, last = 0;

    IOReturn send(unsigned buttons, int dx, int dy) {
        const uint8_t bytes[] = {uint8_t(buttons), uint8_t(dx), uint8_t(dy)};
        sending = true;
        report->setLength(sizeof bytes);
        IOReturn rc = report->writeBytes(0, bytes, sizeof bytes) == sizeof bytes
            ? handleReport(report, kIOHIDReportTypeInput, 0) : kIOReturnNoSpace;
        sending = false;
        return rc;
    }
    IOReturn releaseButton() {
        if (!releaseDue) return kIOReturnSuccess;
        const IOReturn rc = send(0, 0, 0);
        releaseDue = rc != kIOReturnSuccess;
        if (releaseDue && !stopping) retry->setTimeoutMS(50);
        return rc;
    }
    static void retryRelease(OSObject *owner, IOTimerEventSource *) {
        // Timer and command gate share a work loop. Never retry a press.
        auto *self = static_cast<NxTouchMouse *>(owner);
        if (!self->stopping && !self->sending) self->releaseButton();
    }
    IOReturn update(Scan *s) {
        if (stopping || sending) return kIOReturnNotReady;
        if (!s || s->count > 1) {
            phase = Suppressed;
            return releaseButton();
        }
        if (releaseDue) {
            phase = s->count ? Suppressed : Idle;
            return releaseButton();
        }
        uint64_t ns;
        absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
        const uint64_t now = ns / 1000000;
        if (!s->count) {
            const bool tap = phase == Tracking && now >= last && now - began >= 24 && now - began <= 260;
            phase = Idle;
            if (!tap) return kIOReturnSuccess;
            s->sent = true;
            releaseDue = true;
            const IOReturn down = send(1, 0, 0);
            // Even an error can follow partial delivery of the press.
            const IOReturn up = releaseButton();
            return down ? down : up;
        }
        if (phase == Suppressed) return kIOReturnSuccess;
        if (s->x < 0 || s->x >= 17856 || s->y < 0 || s->y >= 39680 || s->id > 15) {
            phase = Suppressed;
            return kIOReturnBadArgument;
        }
        if (phase == Idle) {
            phase = Tracking;
            finger = s->id;
            baseX = s->x; baseY = s->y;
            began = last = now;
            return kIOReturnSuccess;
        }
        const int dx = s->x - baseX, dy = s->y - baseY;
        if (s->id != finger || now < last || dx < -maxStep || dx > maxStep || dy < -maxStep || dy > maxStep) {
            phase = Suppressed;
            return kIOReturnBadArgument;
        }
        last = now;
        if (phase == Tracking && dx * dx + dy * dy <= tapSlop * tapSlop) return kIOReturnSuccess;
        phase = Moving;
        if (!(dx / unitsPerCount) && !(dy / unitsPerCount)) return kIOReturnSuccess;
        baseX = s->x - dx % unitsPerCount;
        baseY = s->y - dy % unitsPerCount;
        s->sent = true;
        return send(0, clampDelta(dx / unitsPerCount), clampDelta(dy / unitsPerCount));
    }
    static IOReturn action(OSObject *owner, void *sample, void *, void *, void *) {
        return static_cast<NxTouchMouse *>(owner)->update(static_cast<Scan *>(sample));
    }
public:
    IOWorkLoop *getWorkLoop() const override { return loop; }
    OSString *newTransportString() const override { return OSString::withCString("Virtual"); }
    OSString *newProductString() const override { return OSString::withCString("NX729J Touch Mouse"); }
    IOReturn newReportDescriptor(IOMemoryDescriptor **out) const override {
        if (!out) return kIOReturnBadArgument;
        *out = IOBufferMemoryDescriptor::withBytes(mouseDescriptor, sizeof mouseDescriptor, kIODirectionNone);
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
        report = IOBufferMemoryDescriptor::withCapacity(3, kIODirectionNone);
        return report && setProperty("HIDDefaultBehavior", true) && IOHIDDevice::start(provider);
    }
    IOReturn deliver(Scan *sample) { return gate->runAction(action, sample); }
    void stop(IOService *provider) override {
        gate->runAction([](OSObject *owner, void *, void *, void *, void *) -> IOReturn {
            auto *self = static_cast<NxTouchMouse *>(owner);
            self->stopping = true;
            self->retry->cancelTimeout();
            return self->sending ? kIOReturnNotReady : self->releaseButton();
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
OSDefineMetaClassAndStructors(NxTouchMouse, IOHIDDevice)

// A successful attachment keeps the initial reference for this boot. The
// producer may already be polling on another CPU when the HID family loads.
static NxTouchMouse *mouse;
extern "C" int nx_touch_mouse_attach(IOService *resource) {
    auto *device = new NxTouchMouse;
    if (!device) return kIOReturnNoMemory;
    const bool attached = device->init() && device->attach(resource);
    if (!attached || !device->start(resource)) {
        if (attached) device->detach(resource);
        device->release();
        return kIOReturnNotReady;
    }
    __atomic_store_n(&mouse, device, __ATOMIC_RELEASE);
    return kIOReturnSuccess;
}
extern "C" int nx_touch_mouse_update(unsigned count, int x, int y, unsigned id) {
    auto *device = __atomic_load_n(&mouse, __ATOMIC_ACQUIRE);
    if (!device) return kIOReturnNotReady;
    Scan sample = {count, x, y, id, false};
    const IOReturn rc = device->deliver(&sample);
    if (sample.sent) native_hid_input_observed(6, rc);
    return rc;
}
extern "C" void nx_touch_mouse_cancel(void) {
    if (auto *device = __atomic_load_n(&mouse, __ATOMIC_ACQUIRE)) device->deliver(nullptr);
}

// Share the deferred IOHIDFamily metaclass initializer. Only the device
// selected at boot is instantiated and attached to IOHIDResource.
#include "NxTouchScreen.inc"
#include "NxSideKeys.inc"

#ifdef KERNEL
// Register the keyboard/mouse class with the same IOHIDFamily batch.
// A child is created only after a live host has bound a boot interface.
#include "NxUsbHidDevice.h"
#endif
