// SPDX-License-Identifier: BSD-2-Clause-Patent
// Test the actual boot HID adapter with the synchronous IOHID stand-ins.
#include "MockHid.h"
#include <cassert>
#include <initializer_list>

static unsigned failDelivery;
static bool failTermination,deferTermination;
class FailingHid : public IOHIDDevice {
public:
    static inline FailingHid *pending=nullptr;
    static inline bool hostReleased=false;
    // The pinned IOHIDDevice::start publishes its service itself.
    void registerService() { assert(!registered); IOService::registerService(); }
    bool start(IOService *parent) override {
        if (!IOHIDDevice::start(parent)) return false;
        registerService();
        return true;
    }
    int handleReport(IOMemoryDescriptor *report,IOHIDReportType type,IOOptionBits options) {
        const int rc=IOHIDDevice::handleReport(report,type,options);
        if (failDelivery) { --failDelivery; return kIOReturnNotReady; }
        return rc;
    }
    bool terminate() {
        if (failTermination) return false;
        if (deferTermination) {
            assert(!pending);
            pending=this;
            hostReleased=false;
            return true;
        }
        return IOHIDDevice::terminate();
    }
    // IOKit may still own the service after successful terminate().
    void release() {
        if (pending==this) { assert(!hostReleased); hostReleased=true; }
        else IOHIDDevice::release();
    }
    static void completeTermination() {
        assert(pending && hostReleased);
        auto *retired=pending;pending=nullptr;
        assert(retired->IOHIDDevice::terminate());
        retired->IOHIDDevice::release();
    }
};
#define IOHIDDevice FailingHid
#include "../package/NxUsbHidDevice.h"
#undef IOHIDDevice

#ifdef NX_USB_HID_PROVIDER
void injectReportFailure(unsigned count) { failDelivery=count; }
#else
using nx_usb_hid::Sink;
using nx_usb_hid::Keyboard;
using nx_usb_hid::Mouse;
static constexpr uint8_t key[]={0x02,0,4,0,0,0,0,0};
static constexpr uint8_t move[]={0x81,0x80,0x7f,5};
static void expect(std::initializer_list<uint8_t> bytes) {
    assert(!reports.empty() && reports.back()==std::vector<uint8_t>(bytes));
}
static void testStart(Sink &sink, IOService &provider) {
    assert(!sink.attach(3,1,Keyboard));
    nx_usb_hid_ready(nullptr);
    assert(!sink.attach(3,1,Keyboard));
    nx_usb_hid_ready(&provider);
    IOService another;
    nx_usb_hid_ready(&another);
    const auto initial=liveObjects;
    for (auto fail:{&failGateAdd,&failSuperStart,&failCapacity}) {
        *fail=true;
        assert(!sink.attach(3,1,Keyboard));
        assert(liveObjects==initial);
        *fail=false;
    }
    assert(!sink.attach(0,1,Keyboard) && !sink.attach(3,0,Keyboard));
    assert(!sink.attach(3,16,Mouse) && !sink.attach(3,1,0) && !sink.attach(3,1,3));
    assert(sink.attach(3,1,Keyboard));
    assert(sink.attach(3,1,Mouse));
    assert(!sink.attach(3,1,Keyboard) && !sink.attach(4,1,Mouse));
    for (unsigned proto:{Keyboard,Mouse}) {
        auto *child=nx_usb_hid::lookup(3,1,proto)->device;
        assert(child->getProvider()==&provider && child->registered && !child->terminated);
        assert(!child->boolProperties["Built-In"] && child->boolProperties["HIDDefaultBehavior"]);
        auto *transport=child->newTransportString();
        assert(transport->text=="USB"); transport->release();
        auto *usage=child->newPrimaryUsageNumber();
        auto *page=child->newPrimaryUsagePageNumber();
        assert(page->value==1 && usage->value==(proto==Keyboard ? 6u : 2u));
        usage->release(); page->release();
        IOMemoryDescriptor *desc=nullptr;
        assert(child->newReportDescriptor(nullptr)==kIOReturnBadArgument);
        assert(child->newReportDescriptor(&desc)==kIOReturnSuccess);
        // Calculate report length from the descriptor, independent of send().
        unsigned bits=0,width=0,count=0;
        for (size_t i=0; i<desc->length;) {
            const unsigned item=desc->data[i++];
            unsigned n=item&3;
            if (n==3) n=4;
            assert(i+n<=desc->length && item!=0x85 && item!=0x91 && item!=0xb1);
            if (item==0x95) count=desc->data[i];
            if (item==0x75) width=desc->data[i];
            if (item==0x81) bits+=width*count;
            i+=n;
        }
        assert(bits==(proto==Keyboard ? 64u : 24u));
        desc->release();
    }
}
static void testInput(Sink &sink) {
    assert(!sink.report(2,1,Keyboard,key,8));
    assert(!sink.report(3,0,Mouse,move,3));
    assert(!sink.report(3,2,Keyboard,key,8));
    assert(reports.empty());
    const unsigned start=allocations;
    assert(sink.report(3,1,Keyboard,key,8));
    expect({2,0,4,0,0,0,0,0});
    auto *keyboard=reportSenders.back();
    assert(sink.report(3,1,Mouse,move,4));
    expect({1,0x81,0x7f});
    assert(reportSenders.back()!=keyboard);
    assert(allocations==start);
    const uint8_t reserved[]={0,1,4,0,0,0,0,0};
    const uint8_t duplicate[]={0,0,4,4,0,0,0,0};
    const uint8_t invalid[]={0,0,0xE0,0,0,0,0,0};
    const uint8_t rollover[]={1,0,1,1,1,1,1,1};
    const uint8_t power[]={0,0,0x66,0,0,0,0,0};
    for (auto *bad:{reserved,duplicate,invalid}) {
        assert(!sink.report(3,1,Keyboard,bad,8));
        expect({0,0,0,0,0,0,0,0});
    }
    for (auto *safe:{rollover,power}) {
        assert(sink.report(3,1,Keyboard,safe,8));
        expect({0,0,0,0,0,0,0,0});
    }
    assert(!sink.report(3,1,Keyboard,nullptr,8));
    assert(!sink.report(3,1,Keyboard,key,7));
    assert(!sink.report(3,1,Keyboard,key,9));
    assert(!sink.report(3,1,Mouse,move,5));
    assert(!sink.report(3,1,Mouse,nullptr,3));
    assert(!sink.report(3,1,Mouse,move,2));
    expect({0,0,0});
    failDelivery=1;
    const auto count=reports.size();
    assert(!sink.report(3,1,Keyboard,key,8));
    assert(reports.size()==count+2);
    expect({0,0,0,0,0,0,0,0});
    const auto *desc=static_cast<const IOMemoryDescriptor *>(descriptors.back());
    for (auto n:desc->data) assert(n==0);
}
static void testDetach(Sink &sink) {
    // A synchronous callback must neither overwrite the report nor free
    // the sender before handleReport has returned.
    unsigned calls=0;
    reportCallback=[&]() {
        assert(!sink.report(3,1,Mouse,move,3));
        sink.detach(3,1,Mouse);
        ++calls;
    };
    assert(!sink.report(3,1,Mouse,move,3));
    reportCallback=nullptr;
    assert(calls==2);
    expect({0,0,0});
    assert(!sink.report(3,1,Mouse,move,3));
    assert(sink.attach(3,1,Mouse));
    assert(sink.report(3,1,Mouse,move,3));
    failTermination=true;
    sink.detach(3,1,Mouse);
    expect({0,0,0});
    assert(!sink.report(3,1,Mouse,move,3));
    assert(!sink.attach(3,1,Mouse));
    assert(!sink.attach(4,1,Mouse));
    failTermination=false;
    assert(!sink.attach(2,1,Mouse));
    assert(sink.attach(4,1,Mouse));
    sink.detach(3,1,Mouse);
    assert(sink.report(4,1,Mouse,move,3));
    assert(sink.report(3,1,Keyboard,key,8));
    sink.revoke(3);
    expect({0,0,0,0,0,0,0,0});
    assert(!sink.report(3,1,Keyboard,key,8));
    assert(sink.report(4,1,Mouse,move,3));
    sink.revoke(4);
    sink.revoke(4);
    expect({0,0,0});
    assert(terminatedServices==4);
}
static void testWheel(Sink &sink) {
    const auto wheel=nx_usb_hid::Wheel;
    const uint8_t down[]={25,0,0,255};
    assert(sink.attach(10,2,wheel));
    assert(!sink.attach(10,2,Mouse));
    auto *d=nx_usb_hid::lookup(10,2,wheel)->device;
    IOMemoryDescriptor *desc=nullptr;
    assert(d->newReportDescriptor(&desc)==kIOReturnSuccess);
    unsigned bits=0,width=0,count=0;
    bool z=false,five=false;
    for (size_t i=0;i<desc->length;i+=2) {
        const unsigned item=desc->data[i]; if (item==0xc0) break;
        const unsigned arg=desc->data[i+1];
        assert(item!=0x85 && item!=0x91 && item!=0xb1);
        if (item==0x95) count=arg;
        if (item==0x75) width=arg;
        if (item==0x81) bits+=width*count;
        if (item==0x09 && arg==0x38) z=true;
        if (item==0x29 && arg==5) five=true;
    }
    assert(bits==32 && z && five);
    desc->release();
    sink.detach(10,2,Mouse);
    assert(!sink.report(10,2,Mouse,down,4) && sink.report(10,2,wheel,down,4));
    expect({25,0,0,255});
    for (unsigned i=0;i<4;++i) {
        uint8_t bad[4]={};
        bad[i]=128;
        assert(!sink.report(10,2,wheel,bad,4));
        expect({0,0,0,0});
    }
    assert(!sink.report(10,2,wheel,down,3) && !sink.report(10,2,wheel,down,5));
    assert(sink.report(10,2,wheel,down,4));
    sink.revoke(10);
    expect({0,0,0,0});
    assert(!sink.report(10,2,wheel,down,4));
}
static void testDelayedStop(Sink &sink) {
    assert(sink.attach(8,1,Keyboard));
    assert(sink.report(8,1,Keyboard,key,8));
    deferTermination=true;
    sink.revoke(8);
    deferTermination=false;
    expect({0,0,0,0,0,0,0,0});
    assert(FailingHid::pending && !FailingHid::pending->terminated);
    assert(!sink.report(8,1,Keyboard,key,8));
    assert(sink.attach(9,1,Keyboard) && sink.report(9,1,Keyboard,key,8));
    const auto count=reports.size();
    FailingHid::completeTermination();
    assert(reports.size()==count && terminatedServices==5);
    sink.revoke(8);
    assert(sink.report(9,1,Keyboard,key,8));
    sink.revoke(9);
    expect({0,0,0,0,0,0,0,0});
    assert(terminatedServices==6);
}
int main() {
    IOService provider;
    Sink sink;
    testStart(sink,provider);
    testInput(sink);
    testDetach(sink);
    testDelayedStop(sink);
    testWheel(sink);
    assert(liveObjects==1);
}
#endif
