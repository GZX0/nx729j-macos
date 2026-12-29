// SPDX-License-Identifier: BSD-2-Clause-Patent
// The real mouse and touchscreen drivers and deferred registration, with
// synchronous IOHID stubs plus a controllable timer and report error injector.
#include "MockHid.h"
#include <cassert>

static unsigned failures, observed, constructors, mode, keys, starts;
class FaultHid : public IOHIDDevice {
public:
    IOReturn handleReport(IOMemoryDescriptor *report, IOHIDReportType type, IOOptionBits flags) {
        const auto rc = IOHIDDevice::handleReport(report, type, flags);
        bool down = report->data[0] != 0;
        if (mode == 2 && report->length == 61) {
            assert(report->length == 61 && report->data[0] == 1);
            down = false;
            for (unsigned i = 1; i < 61; i += 6) down |= (report->data[i] & 1) != 0;
        }
        const unsigned bit = down ? 1 : 2;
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
    assert(size == sizeof *out);
    if (!std::strcmp(name, "buttons")) { *out = keys; return keys != 0; }
    assert(!std::strcmp(name, "nx-touch"));
    *out = mode;
    return mode != 0;
}
extern "C" void native_hid_input_observed(unsigned event, int) { assert(event == 6 || (event == 5 && keys == 2)); ++observed; }
extern "C" void nx_buttons_begin(void) { ++starts; }
static bool panelDark;
extern "C" bool nx_display_active(void) { return !panelDark; }
static bool landscape;
extern "C" bool nx_legacy_landscape(void) { return landscape; }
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
// Slot 0 at the top left and slot 9 at the far corner. Compare every byte,
// including the empty slots, retained coordinates and identifiers on lift.
static void expectScreen(uint8_t first, uint8_t last = 0) {
    std::vector<uint8_t> expected(61, 0);
    expected[0] = 1;
    if (first) { expected[1] = first; expected[2] = 1; }
    if (last) {
        expected[55] = last; expected[56] = 10;
        expected[57] = expected[59] = 0xff;
        expected[58] = expected[60] = 0x7f;
    }
    assert(!reports.empty() && reports.front() == expected);
    reports.erase(reports.begin());
}
static void testScreen() {
    IOService provider;
    mode = 2;
    assert(nx_touch_mouse_start(nullptr) && !constructors);
    assert(nx_screen_update(nullptr, 0) == kIOReturnNotReady);
    char fallback[37];
    hostChipID = {1,2,3};
    nxscreen::displayID(fallback);
    assert(!std::strcmp(fallback, "2FF8CF9B-F12E-5990-8E08-C41910E3203D"));
    for (int i = 0; i < 4; ++i) {
        resetFailureCounters();
        if (i < 2) failGateAddAt = i;
        else if (i == 2) failCapacity = true;
        else failSuperStart = true;
        assert(nx_screen_attach(&provider) && !screen && !IONotifier::current && liveObjects == 1);
    }
    resetFailureCounters();
    // Independent known answer from NativeLegacyDisplay::containerID.
    hostChipID = {0xef,0xcd,0xab,0x89,0x67,0x45,0x23,0x01};
    const std::string uuid = "5FD4E93C-DF05-537D-9E08-44E95FB34827";
    assert(!nx_touch_mouse_start(&provider) && screen && !mouse && constructors == 1);
    assert(nx_touch_mouse_start(&provider) && constructors == 1 && scan(0));
    assert(screen->registered && screen->getProvider() == &provider);
    for (auto name : {"Built-In", "DisplayIntegrated", "HIDDefaultBehavior", "DigitizerCollectionDispatch"})
        assert(screen->boolProperties.at(name));
    assert(screen->stringProperties.at("displayUUID") == uuid && screen->stringProperties.at("kUSBContainerID") == uuid);
    auto *page = screen->newPrimaryUsagePageNumber(), *usage = screen->newPrimaryUsageNumber();
    assert(page && usage && page->value == 0x0d && usage->value == 4);
    page->release();
    usage->release();
    IOMemoryDescriptor *descriptor = nullptr;
    assert(!screen->newReportDescriptor(&descriptor));
    const uint8_t prefix[] = {0x05,0x0d,0x09,0x04,0xa1,0x01,0x85,0x01};
    assert(descriptor->getLength() > sizeof prefix && !std::memcmp(descriptor->data.data(), prefix, sizeof prefix));
    descriptor->release();
    {
        // First-publish notifications are global. Never bind sibling services.
        auto *notify = IONotifier::current;
        assert(notify && nx_screen_stage() == 10);
        IOService unrelated, other, interface, child;
        other.attach(&provider);
        unrelated.attach(&other);
        unrelated.setProperty("displayUUID", "other");
        assert(notify->publish(&unrelated) && unrelated.stringProperties.at("displayUUID") == "other");
        assert(nx_screen_stage() == 10);
        interface.attach(screen);
        child.attach(&interface);
        child.rejectStringProperties = true;
        assert(notify->publish(&child) && nx_screen_stage() == 12);
        child.rejectStringProperties = false;
        assert(notify->publish(&child) && nx_screen_stage() == 11 && child.stringProperties.at("displayUUID") == uuid);
        assert(interface.stringProperties.empty() && provider.stringProperties.empty());
    }
    assert(reports.empty() && !observed);
    const unsigned allocated = allocations;
    auto *timer = IOTimerEventSource::current;
    const nxgoodix::Point p[] = {{0,0,0}, {17856,39680,9}};
    assert(!nx_screen_update(p, 2) && !nx_screen_update(p + 1, 1) && !nx_screen_update(nullptr, 0));
    expectScreen(7,7); expectScreen(4,7); expectScreen(0,4);
    assert(!nx_screen_update(nullptr, 0) && reports.empty() && observed == 3);
    // Cancel sends Untouch then lift. Suppress new gestures until a clean lift.
    assert(!nx_screen_update(p, 1));
    nx_screen_cancel();
    expectScreen(7); expectScreen(15); expectScreen(4);
    assert(!nx_screen_update(p, 1) && !nx_screen_update(nullptr, 0) && reports.empty());
    // Failed lifts retry without another interrupt. Never retry a press.
    assert(!nx_screen_update(p, 1));
    failures = 2;
    assert(nx_screen_update(nullptr, 0) && timer->armed);
    timer->fire();
    expectScreen(7); expectScreen(4); expectScreen(4);
    assert(!timer->armed && reports.empty());
    // Simultaneous lift and down: only the newly pressed slot is cancelled.
    assert(!nx_screen_update(p, 1));
    failures = 1;
    assert(nx_screen_update(p + 1, 1) && timer->armed);
    timer->fire();
    expectScreen(7); expectScreen(4,7); expectScreen(4,15); expectScreen(4,4);
    assert(!nx_screen_update(nullptr, 0) && reports.empty() && !timer->armed);
    reportCallback = [] { assert(nx_screen_update(nullptr, 0) == kIOReturnNotReady); };
    assert(!nx_screen_update(p, 2));
    reportCallback = nullptr;
    assert(screen->terminate() && !IONotifier::current && !timer->armed);
    expectScreen(7,7); expectScreen(15,15); expectScreen(4,4);
    assert(reports.empty() && allocations == allocated);
    OSSafeReleaseNULL(screen);
    assert(liveObjects == 1);

    // Start the same driver against a rotated console. Verify descriptor
    // selection, the retried lift, and new contacts after both reset paths.
    landscape = true;
    assert(!nx_screen_attach(&provider));
    IOMemoryDescriptor expected;
    expected.data.resize(nxscreen::descriptorBytes);
    expected.length = expected.data.size();
    assert(nxscreen::writeDescriptor(expected, true));
    assert(!screen->newReportDescriptor(&descriptor) && descriptor->data == expected.data);
    descriptor->release();
    landscape = false;
    assert(screen->newReportDescriptor(&descriptor) == kIOReturnNotReady && !descriptor);
    landscape = true;
    auto corner = [](uint8_t flags) {
        std::vector<uint8_t> bytes(61, 0);
        bytes[0] = bytes[2] = 1;
        bytes[1] = flags;
        bytes[5] = 0xff;
        bytes[6] = 0x7f;
        assert(!reports.empty() && reports.front() == bytes);
        reports.erase(reports.begin());
    };
    assert(!nx_screen_update(p, 1));
    nx_screen_cancel();
    corner(7); corner(15); corner(4);
    assert(!nx_screen_update(nullptr, 0) && !nx_screen_update(p, 1));
    failures = 2;
    timer = IOTimerEventSource::current;
    assert(nx_screen_update(nullptr, 0) && timer->armed);
    timer->fire();
    corner(7); corner(4); corner(4);
    assert(!nx_screen_update(p, 1) && !nx_screen_update(nullptr, 0));
    corner(7); corner(4);
    assert(reports.empty() && screen->terminate());
    OSSafeReleaseNULL(screen);
    assert(liveObjects == 2); // provider and expected
}
static void testKeys(bool failKeyboard) {
    IOService provider;
    mode = keys = 2;
    if (failKeyboard) failSuperStartAt = 2;
    assert(!nx_touch_mouse_start(&provider) && screen && !mouse && constructors == 1);
    if (failKeyboard) {
        assert(!starts && !nxkeys::consumer && !nxkeys::accessibility);
    } else {
        assert(starts == 1 && nxkeys::consumer && nxkeys::accessibility);
        auto *timer = IOTimerEventSource::current;
        unsigned time = 0;
        auto hold = [&](unsigned raw, unsigned ticks, bool good=true) {
            for (unsigned i = 0; i < ticks; ++i) {
                hostClockNs = uint64_t(time += 10) * 1000000;
                nx_keys_sample(raw, good);
            }
        };
        hold(0, 10); hold(12, 12); hold(0, 5);
        assert(reports.empty()); // screen not bound yet
        IOService child;
        child.attach(screen);
        assert(IONotifier::current->publish(&child) && nx_screen_stage() == 11);
        hold(12, 10); hold(0, 6);
        assert(reports.empty()); // menu key held over boot
        hold(4, 6); hold(0, 6);
        expect({2}); expect({0});
        hold(8, 19); hold(0, 6);
        expect({4}); expect({0});
        hold(2, 10); hold(0, 6);
        expect({1}); expect({0});
        hold(12, 14); hold(0, 5);
        expect({12,0,62,0,0,0,0,0}); expect({0,0,0,0,0,0,0,0});
        assert(reports.empty() && observed == 7);
        assert(nx_power_key_stats[0] == 1 && nx_power_key_stats[1] == 1);
        assert(nx_power_key_stats[2] == 1 && !nx_display_tap()); // chord cancelled pending tap
        panelDark = true;
        hold(2, 1); hold(0, 6); // bounce
        assert(!nx_display_tap());
        hold(2, 10);
        panelDark = false; // still holding the same wake press
        hold(2, 50); hold(0, 6);
        expect({1}); expect({0}); // native wake still delivered
        assert(reports.empty() && observed == 9 && !nx_display_tap());
        assert(nx_power_key_stats[0] == 2 && nx_power_key_stats[1] == 2 && nx_power_key_stats[2] == 1);
        hold(2, 10); hold(0, 6);
        expect({1}); expect({0});
        assert(nx_display_tap() == 2 && nx_display_tap() == 2);
        hold(0, 101);
        assert(!nx_display_tap()); // expired
        panelDark = true;
        hold(2, 12); hold(0, 1, false); hold(2, 10); hold(0, 6);
        panelDark = false;
        expect({1}); expect({0});
        assert(reports.empty() && !nx_display_tap() && nx_power_key_stats[2] == 2);
        hold(2, 61); hold(0, 6); // long hold
        expect({1}); expect({0});
        hold(2, 12); hold(0, 1, false); hold(0, 6); // read error
        expect({1}); expect({0});
        hold(2, 8); hold(6, 3); hold(0, 6); // volume overlap
        expect({1}); expect({0});
        hold(2, 8); time += 70; hold(0, 6); // scheduling gap
        expect({1}); expect({0});
        hold(2, 8); panelDark = true; hold(0, 6); panelDark = false;
        expect({1}); expect({0});
        assert(!nx_display_tap() && nx_power_key_stats[2] == 2);
        hold(12, 12); hold(0, 1, false); hold(0, 5);
        assert(reports.empty());
        failures = 2; // failed keyboard lift must retry only all-zero release
        hold(12, 11); hold(0, 5);
        assert(timer->armed);
        timer->fire();
        expect({12,0,62,0,0,0,0,0}); expect({0,0,0,0,0,0,0,0}); expect({0,0,0,0,0,0,0,0});
        assert(!timer->armed && reports.empty());
        assert(nxkeys::accessibility->terminate() && nxkeys::consumer->terminate());
        OSSafeReleaseNULL(nxkeys::accessibility);
        OSSafeReleaseNULL(nxkeys::consumer);
    }
    assert(screen->terminate());
    OSSafeReleaseNULL(screen);
    assert(liveObjects == 1);
}
int main(int argc, char **argv) {
    if (argc == 2 && !std::strcmp(argv[1], "keys")) { testKeys(false); return 0; }
    if (argc == 2 && !std::strcmp(argv[1], "keys-fail")) { testKeys(true); return 0; }
    if (argc == 2 && !std::strcmp(argv[1], "screen")) { testScreen(); return 0; }
    IOService provider;
    assert(scan(0) && nx_touch_mouse_start(&provider));
    mode = 3;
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
    assert(!nx_touch_mouse_start(&provider) && mouse && !screen && constructors == 1);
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
