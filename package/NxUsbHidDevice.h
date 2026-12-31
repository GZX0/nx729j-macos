// SPDX-License-Identifier: BSD-2-Clause-Patent
// Include once in NxTouchMouse.cpp so the metaclass runs in the existing
// deferred IOHIDFamily registration. No USB provider or host is fabricated.
#pragma once
#include <IOKit/hid/IOHIDDevice.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOCommandGate.h>
#include <IOKit/IOWorkLoop.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include "NxUsbHid.h"

namespace nx_usb_hid {
// HID 1.11 Appendix B boot inputs without report IDs. These describe the
// sanitized fixed format, never a descriptor supplied by a USB peripheral.
constexpr uint8_t keyboardDescriptor[] = {
    0x05,0x01, 0x09,0x06, 0xa1,0x01,
    0x05,0x07, 0x19,0xe0, 0x29,0xe7, 0x15,0x00, 0x25,0x01,
    0x75,0x01, 0x95,0x08, 0x81,0x02,                  // modifiers
    0x75,0x08, 0x95,0x01, 0x81,0x03,                  // reserved
    0x15,0x00, 0x26,0xa4,0x00, 0x19,0x00, 0x2a,0xa4,0x00,
    0x75,0x08, 0x95,0x06, 0x81,0x00, 0xc0             // 6 usages
};
constexpr uint8_t mouseDescriptor[] = {
    0x05,0x01, 0x09,0x02, 0xa1,0x01, 0x09,0x01, 0xa1,0x00,
    0x05,0x09, 0x19,0x01, 0x29,0x03, 0x15,0x00, 0x25,0x01,
    0x75,0x01, 0x95,0x03, 0x81,0x02, 0x75,0x05, 0x95,0x01, 0x81,0x03,
    0x05,0x01, 0x09,0x30, 0x09,0x31, 0x15,0x81, 0x25,0x7f,
    0x75,0x08, 0x95,0x02, 0x81,0x06, 0xc0,0xc0
};
// Report-protocol mice use a separate local format. The worker strips
// report IDs, verifies the declared fields and bounds relative motion.
constexpr uint8_t wheelDescriptor[] = {
    0x05,0x01, 0x09,0x02, 0xa1,0x01, 0x09,0x01, 0xa1,0x00,
    0x05,0x09, 0x19,0x01, 0x29,0x05, 0x15,0x00, 0x25,0x01,
    0x75,0x01, 0x95,0x05, 0x81,0x02, 0x75,0x03, 0x95,0x01, 0x81,0x03,
    0x05,0x01, 0x09,0x30, 0x09,0x31, 0x09,0x38, 0x15,0x81, 0x25,0x7f,
    0x75,0x08, 0x95,0x03, 0x81,0x06, 0xc0,0xc0
};
struct Input {
    uint8_t bytes[8];
    bool held;

    bool parse(unsigned protocol, const uint8_t *data, unsigned length) {
        if (!data) return false;
        if (protocol == Wheel) {
            if (length!=4 || (data[0]&0xe0)) return false;
            for (unsigned i=1;i<4;++i) if (data[i]==0x80) return false;
            for (unsigned i=0;i<4;++i) bytes[i]=data[i];
            held=bytes[0]!=0;
            return true;
        }
        if (protocol == Mouse) {
            // Optional trailing bytes have no defined wheel format in boot mode.
            if (length != 3 && length != 4) return false;
            bytes[0] = data[0] & 7u;
            held = bytes[0] != 0;
            for (unsigned i=1; i<=2; ++i) bytes[i] = data[i]==0x80 ? 0x81 : data[i];
            return true;
        }
        if (protocol != Keyboard || length != 8 || data[1]) return false;
        // ErrorRollOver replaces all six ordinary keys. Clear any held
        // modifiers and let the next good frame resume normal delivery.
        if (data[2]==1) {
            for (unsigned i=3; i<8; ++i) if (data[i]!=1) return false;
            return true;
        }
        bytes[0] = data[0];
        held = data[0]!=0;
        for (unsigned i=2; i<8; ++i) {
            const uint8_t key=data[i];
            if (!key || key==0x66) continue; // macOS maps Keyboard Power to system power
            if (key<4 || key>0xa4) return false;
            for (unsigned j=2; j<i; ++j) if (key==bytes[j]) return false;
            bytes[i]=key;
            held=true;
        }
        return true;
    }
};
} // namespace nx_usb_hid

class NxUsbBootHid : public IOHIDDevice {
    OSDeclareDefaultStructors(NxUsbBootHid)
    IOWorkLoop *loop=nullptr;
    IOCommandGate *gate=nullptr;
    IOBufferMemoryDescriptor *buffer=nullptr;
    unsigned protocol=0;
    bool added=false, stopping=false, sending=false, held=false;
    using Input = nx_usb_hid::Input;

    IOReturn send(const Input &in) {
        const unsigned size=protocol==nx_usb_hid::Keyboard ? 8 : protocol==nx_usb_hid::Wheel ? 4 : 3;
        sending=true;
        buffer->setLength(size);
        const IOReturn rc=buffer->writeBytes(0,in.bytes,size)==size
            ? handleReport(buffer,kIOHIDReportTypeInput,0) : kIOReturnNoSpace;
        // The gate owns this buffer. Do not cache USB key contents.
        const Input up{};
        buffer->writeBytes(0,up.bytes,size);
        sending=false;
        // A failed press might already have reached the HID stack. Keep
        // the obligation to release until an all-up report succeeds.
        held=in.held || (rc!=kIOReturnSuccess && held);
        return rc;
    }
    IOReturn lift() { return held ? send(Input{}) : kIOReturnSuccess; }
    static IOReturn action(OSObject *owner,void *payload,void *,void *,void *) {
        auto *self=static_cast<NxUsbBootHid *>(owner);
        if (!payload) self->stopping=true;
        if (self->sending) return kIOReturnNotReady;
        if (!payload) return self->lift();
        if (self->stopping) return kIOReturnNotReady;
        const auto rc=self->send(*static_cast<const Input *>(payload));
        if (rc!=kIOReturnSuccess || self->stopping) self->lift();
        return rc;
    }
public:
    void configure(unsigned value) { protocol=value; }
    bool accepts(unsigned value) const { return protocol==value; }
    IOWorkLoop *getWorkLoop() const override { return loop; }
    OSString *newTransportString() const override { return OSString::withCString("USB"); }
    OSString *newProductString() const override {
        return OSString::withCString(protocol==nx_usb_hid::Keyboard
            ? "NX729J USB Boot Keyboard" : protocol==nx_usb_hid::Wheel
            ? "NX729J USB Wheel Mouse" : "NX729J USB Boot Mouse");
    }
    OSNumber *newPrimaryUsagePageNumber() const override { return OSNumber::withNumber(1,32); }
    OSNumber *newPrimaryUsageNumber() const override {
        return OSNumber::withNumber(protocol==nx_usb_hid::Keyboard ? 6 : 2,32);
    }
    IOReturn newReportDescriptor(IOMemoryDescriptor **out) const override {
        if (!out) return kIOReturnBadArgument;
        *out=protocol==nx_usb_hid::Keyboard
            ? IOBufferMemoryDescriptor::withBytes(nx_usb_hid::keyboardDescriptor,
                sizeof(nx_usb_hid::keyboardDescriptor),kIODirectionNone)
            : protocol==nx_usb_hid::Wheel
            ? IOBufferMemoryDescriptor::withBytes(nx_usb_hid::wheelDescriptor,
                sizeof(nx_usb_hid::wheelDescriptor),kIODirectionNone)
            : IOBufferMemoryDescriptor::withBytes(nx_usb_hid::mouseDescriptor,
                sizeof(nx_usb_hid::mouseDescriptor),kIODirectionNone);
        return *out ? kIOReturnSuccess : kIOReturnNoMemory;
    }
    bool start(IOService *provider) override {
        loop=IOWorkLoop::workLoop();
        if (!loop) return false;
        gate=IOCommandGate::commandGate(this);
        if (!gate || loop->addEventSource(gate)) return false;
        added=true;
        buffer=IOBufferMemoryDescriptor::withCapacity(8,kIODirectionNone);
        return buffer && setProperty("Built-In",false) && setProperty("HIDDefaultBehavior",true) &&
               IOHIDDevice::start(provider);
    }
    bool deliver(const uint8_t *data,unsigned length) {
        Input frame{};
        const bool valid=frame.parse(protocol,data,length);
        if (!valid) frame=Input{};
        const IOReturn rc=gate->runAction(action,&frame);
        return valid && rc==kIOReturnSuccess;
    }
    void quiesce() { gate->runAction(action); }
    void stop(IOService *provider) override {
        quiesce();
        IOHIDDevice::stop(provider);
    }
    void free() override {
        if (added) loop->removeEventSource(gate);
        OSSafeReleaseNULL(buffer);
        OSSafeReleaseNULL(gate);
        OSSafeReleaseNULL(loop);
        IOHIDDevice::free();
    }
};
OSDefineMetaClassAndStructors(NxUsbBootHid, IOHIDDevice)

namespace nx_usb_hid {
// Exactly one host worker owns these entries. IOKit stop callbacks see
// only their own command gate. Deferring reentrant detach until delivery
// returns keeps the descriptor and its owning object alive throughout.
struct Entry {
    NxUsbBootHid *device;
    uint64_t generation;
    bool busy, retiring;

    void remove() {
        retiring=true;
        if (busy) return;
        busy=true;
        device->quiesce();
        if (!device->terminate()) { busy=false; return; }
        device->release();
        *this=Entry{};
    }
};
static Entry children[LastPort][2];
static IOService *provider;
static Entry *lookup(uint64_t gen,unsigned port,unsigned protocol) {
    // 1..15 belong to the dock. 17..31 are the secondary hub sockets.
    return gen && port && port!=16 && port<=LastPort && (protocol==Keyboard || protocol==Mouse || protocol==Wheel)
        ? &children[port-1][protocol==Keyboard?0:1] : nullptr;
}
} // namespace nx_usb_hid

extern "C" void nx_usb_hid_ready(IOService *resource) {
    // IOHIDResource is shared by the screen, side keys and USB input.
    // Keep one provider reference for the boot, never a child reference.
    if (!resource) return;
    IOService *empty=nullptr;
#ifdef KERNEL
    resource->retain();
#endif
    if (!__atomic_compare_exchange_n(&nx_usb_hid::provider,&empty,resource,false,
                                      __ATOMIC_RELEASE,__ATOMIC_RELAXED)) {
#ifdef KERNEL
        resource->release();
#endif
    }
}
extern "C" bool nx_usb_hid_attach(uint64_t gen,unsigned port,unsigned protocol) {
    auto *slot=nx_usb_hid::lookup(gen,port,protocol);
    IOService *parent=__atomic_load_n(&nx_usb_hid::provider,__ATOMIC_ACQUIRE);
    if (!parent || !slot || slot->busy) return false;
    // A refused termination must not permanently poison this connector.
    // Retry only the quiesced, retiring child before a newer insertion.
    if (slot->device && slot->retiring && gen>slot->generation) slot->remove();
    if (slot->device || slot->busy) return false;
    auto *device=new NxUsbBootHid;
    if (!device) return false;
    *slot={device,gen,true,false};
    device->configure(protocol);
    const bool attached=device->init() && device->attach(parent);
    if (!attached || !device->start(parent)) {
        if (attached) device->detach(parent);
        device->release();
        *slot=nx_usb_hid::Entry{};
        return false;
    }
    // IOHIDFamily-2238.120.5 IOHIDDevice::start already calls
    // registerService() after the report descriptor has been parsed.
    slot->busy=false;
    if (slot->retiring) { slot->remove(); return false; }
    return true;
}
extern "C" bool nx_usb_hid_report(uint64_t gen,unsigned port,unsigned protocol,
                                   const uint8_t *data,unsigned length) {
    auto *slot=nx_usb_hid::lookup(gen,port,protocol);
    if (!slot || slot->generation!=gen || slot->busy || slot->retiring ||
        !slot->device || !slot->device->accepts(protocol)) return false;
    slot->busy=true;
    const bool ok=slot->device->deliver(data,length);
    slot->busy=false;
    if (slot->retiring) { slot->remove(); return false; }
    return ok;
}
extern "C" void nx_usb_hid_detach(uint64_t gen,unsigned port,unsigned protocol) {
    auto *slot=nx_usb_hid::lookup(gen,port,protocol);
    if (slot && slot->generation==gen && slot->device && slot->device->accepts(protocol)) slot->remove();
}
extern "C" void nx_usb_hid_revoke(uint64_t gen) {
    if (!gen) return;
    for (auto &port:nx_usb_hid::children)
        for (auto &slot:port) if (slot.generation==gen && slot.device) slot.remove();
}
