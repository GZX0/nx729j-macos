// SPDX-License-Identifier: BSD-2-Clause-Patent
// The real mouse driver and its deferred registration, with the existing
// synchronous IOHID stubs plus a controllable timer and report error injector.
#include "MockHid.h"
#include <cassert>

static unsigned failures, observed, constructors, mode;
class FaultHid : public IOHIDDevice {
public:
    IOReturn handleReport(IOMemoryDescriptor *report, IOHIDReportType type, IOOptionBits flags) {
        const auto rc = IOHIDDevice::handleReport(report, type, flags);
        const unsigned bit = report->data[0] ? 1 : 2;
        if (failures & bit) { failures &= ~bit; return kIOReturnNotReady; }
        return rc;
    }
};
class IOTimerEventSource : public OSObject {
    using Action = void (*)(OSObject *, IOTimerEventSource *);
    OSObject *owner;
    Action call;
public:
    static inline IOTimerEventSource *current;
    bool armed = false;
    static IOTimerEventSource *timerEventSource(OSObject *target, Action action) {
        current = new IOTimerEventSource;
        current->owner = target;
        current->call = action;
        return current;
    }
    void setTimeoutMS(unsigned ms) { assert(ms); armed = true; }
    void cancelTimeout() { armed = false; }
    void fire() { assert(armed); armed = false; call(owner, this); }
};
struct kmod_info_t { const char *name; };
kmod_info_t g_kernel_kmod_info = {"mock"};
struct OSMetaClass {
    static void *preModLoad(const char *) { return &g_kernel_kmod_info; }
    static int postModLoad(void *) { return 0; }
};
static bool PE_parse_boot_argn(const char *name, unsigned *out, size_t size) {
    assert(!std::strcmp(name, "nx-touch") && size == sizeof *out);
    *out = mode;
    return mode != 0;
}
extern "C" void native_hid_input_observed(unsigned event, int) { assert(event == 6); ++observed; }
#define IOHIDDevice FaultHid
#include "../package/NxTouchMouse.cpp"
#undef IOHIDDevice
#include "../package/NxTouchMouseStart.cpp"
extern "C" void nx_touch_mouse_static_init(void) { ++constructors; }

static int scan(unsigned ms, unsigned n = 1, int x = 300, int y = 500, unsigned id = 1) {
    hostClockNs = uint64_t(ms) * 1000000;
    return nx_touch_mouse_update(n, x, y, id);
}
static void expect(std::initializer_list<uint8_t> bytes) {
    assert(!reports.empty() && reports.front() == std::vector<uint8_t>(bytes));
    reports.erase(reports.begin());
}
int main() {
    IOService provider;
    assert(scan(0) && nx_touch_mouse_start(&provider));
    mode = 2;
    assert(nx_touch_mouse_start(&provider) && !constructors);
    mode = 1;
    assert(nx_touch_mouse_start(nullptr) && !constructors);
    // Fail each step before service registration and check partial cleanup.
    for (int i = 0; i < 4; ++i) {
        resetFailureCounters();
        if (i < 2) failGateAddAt = i;
        else if (i == 2) failCapacity = true;
        else failSuperStart = true;
        assert(nx_touch_mouse_attach(&provider) && !mouse && liveObjects == 1);
    }
    resetFailureCounters();
    assert(!nx_touch_mouse_start(&provider) && mouse && constructors == 1);
    assert(nx_touch_mouse_start(&provider) && constructors == 1);
    assert(mouse->boolProperties.at("HIDDefaultBehavior"));
    IOMemoryDescriptor *descriptor = nullptr;
    assert(!mouse->newReportDescriptor(&descriptor));
    assert(descriptor->data[1] == 1 && descriptor->data[3] == 2);
    assert(descriptor->data[descriptor->getLength() - 3] == 6); // relative
    descriptor->release();
    assert(reports.empty() && !observed);
    const unsigned allocated = allocations;

    // A real lift after a short stationary contact produces one click.
    assert(!scan(0) && !scan(40, 1, 306, 525) && !scan(60, 0) && !scan(61, 0));
    expect({1,0,0}); expect({0,0,0});
    assert(reports.empty() && observed == 1);
    // Relative movement, residuals carried, negative Y, saturation and no click on lift.
    assert(!scan(80) && !scan(90, 1, 505, 400) && !scan(100, 1, 524, 399));
    assert(!scan(110, 1, 7000, 399) && !scan(120, 0));
    expect({0,6,253}); expect({0,1,0}); expect({0,127,0});
    assert(reports.empty());
    // Rapid noise, long holds, invalid coordinates, ID changes and a second
    // finger all suppress a click, even when only one finger remains later.
    assert(!scan(140) && !scan(143, 0) && !scan(150) && !scan(500, 0));
    assert(!scan(510) && scan(520, 1, 17856, 0) && !scan(570, 0));
    assert(!scan(600) && scan(620, 1, 200, 39680) && !scan(660, 0));
    assert(!scan(700) && scan(730, 1, 310, 500, 2) && !scan(770, 0));
    assert(!scan(800) && !scan(840, 2) && !scan(860) && !scan(900, 0));
    assert(!scan(920) && scan(940, 1, 10000, 10000) && !scan(960, 0));
    assert(!scan(1000));
    nx_touch_mouse_cancel();
    assert(!scan(1020) && !scan(1090, 0) && reports.empty());
    // Ambiguous presses are always followed by a release. Failed releases
    // retry without further touch traffic and never replay a press.
    failures = 1;
    assert(!scan(1100) && scan(1170, 0));
    expect({1,0,0}); expect({0,0,0});
    failures = 2;
    assert(!scan(1200) && scan(1250, 0));
    auto *timer = IOTimerEventSource::current;
    timer->fire();
    expect({1,0,0}); expect({0,0,0}); expect({0,0,0});
    assert(!timer->armed && reports.empty());
    // A synchronous nested report must not overwrite the outer buffer.
    reportCallback = [] { assert(nx_touch_mouse_update(0, 0, 0, 0) == kIOReturnNotReady); };
    assert(!scan(1300, 1, 17855, 39679) && !scan(1370, 0));
    reportCallback = nullptr;
    expect({1,0,0}); expect({0,0,0});
    assert(allocations == allocated && reports.empty());
    assert(mouse->terminate() && scan(1400) && !timer->armed);
    OSSafeReleaseNULL(mouse);
    assert(liveObjects == 1);
}
