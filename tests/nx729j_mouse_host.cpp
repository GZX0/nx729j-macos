// SPDX-License-Identifier: BSD-2-Clause-Patent
// The real mouse and touchscreen drivers and deferred registration, with
// synchronous IOHID stubs plus a controllable timer and report error injector.
#include "MockHid.h"
#include <cassert>

static unsigned failures, observed, constructors, mode, keys, starts;
static unsigned scroll, failReport, panel;
static bool goodixReady;
extern "C" bool nx_touch_supply_ready(void) { return goodixReady; }
class FaultHid : public IOHIDDevice {
public:
    IOReturn handleReport(IOMemoryDescriptor *report, IOHIDReportType type, IOOptionBits flags) {
        const auto rc = IOHIDDevice::handleReport(report, type, flags);
        if (failReport && !--failReport) return kIOReturnNotReady;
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
    if (!std::strcmp(name, "nx-scroll")) { *out = scroll; return scroll != 0; }
    if (!std::strcmp(name, "nx-panel")) { *out = panel; return panel != 0; }
    assert(!std::strcmp(name, "nx-touch"));
    *out = mode;
    return mode != 0;
}
extern "C" void native_hid_input_observed(unsigned event, int) { assert(event == 6 || (event == 5 && keys == 2)); ++observed; }
extern "C" void nx_buttons_begin(void) { ++starts; }
static bool panelDark;
extern "C" bool nx_display_active(void) { return !panelDark; }
static int gameMode;
static unsigned edge;
extern "C" int nx_game_enable(int v) {
    if (v==-1) return gameMode;
    assert(v==0 || v==1);
    gameMode=v;
    return 0;
}
extern "C" void nx_game_tick(uint64_t ms,bool allowed,int (*deliver)(unsigned)) {
    assert(ms>0);
    if (edge && allowed && gameMode && deliver(edge)) gameMode=0;
    edge=0;
}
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
static void testOnlineScroll() {
    using Point = nxgoodix::Point;
    IOService provider;
    uint32_t stats[7];
    assert(!screen && nx_scroll_mode(-1) < 0 && nx_scroll_counters(stats,7) < 0);
    mode = 2;
    scroll = 0;
    landscape = true;
    panel = 3;
    goodixReady = true;
    assert(!nx_screen_attach(&provider));
    IOService child;
    child.attach(screen);
    assert(IONotifier::current->publish(&child) && nx_screen_stage() == 11);
    assert(nx_scroll_mode(1) < 0 && nx_scroll_counters(stats,7) < 0); // legacy surface
    assert(screen->terminate());
    OSSafeReleaseNULL(screen);
    panel = 4;
    goodixReady = false;
    assert(!nx_screen_attach(&provider));
    IOService event;
    event.attach(screen);
    assert(IONotifier::current->publish(&event) && nx_scroll_mode(1) < 0);
    goodixReady = true;
    event.rejectStringProperties = true;
    assert(IONotifier::current->publish(&event) && nx_scroll_mode(1) < 0);
    event.rejectStringProperties = false;
    assert(IONotifier::current->publish(&event) && nx_scroll_mode(-1) == 0);
    assert(nx_scroll_mode(2) < 0 && nx_scroll_mode(-2) < 0);
    assert(nx_scroll_counters(nullptr,7) < 0 && nx_scroll_counters(stats,6) < 0);
    const unsigned allocated = allocations;
    auto sample = [](unsigned ms, unsigned n, unsigned vertical, unsigned lateral = 0) {
        hostClockNs = uint64_t(ms) * 1000000;
        Point p[] = {{uint16_t(8000 + 16*vertical), uint16_t(8000 + 16*lateral), 0},
                     {uint16_t(8000 + 16*vertical), uint16_t(12000 + 16*lateral), 1}};
        assert(!nx_screen_update(n ? p : nullptr,n));
    };
    auto report = [](uint8_t a, uint8_t b) {
        assert(!reports.empty() && reports.front().size() == 61);
        const auto &pkt = reports.front();
        assert(pkt[1] == a && pkt[7] == b);
        if (!b) assert(nxgoodix::le16(&pkt[3]) == 8000u * 32767 / 39679); // no X drift
        reports.erase(reports.begin());
    };
    // Neither enabling nor disabling during contact changes that gesture.
    sample(0,2,0);
    assert(nx_scroll_mode(1) == 1 && nx_scroll_mode(-1) == 1);
    sample(20,2,50);
    sample(30,0,0);
    report(7,7); report(7,7); report(4,4);
    assert(reports.empty());
    sample(100,2,0);
    sample(200,2,12);
    sample(300,2,20);
    sample(400,2,32);
    report(7,7); report(7,7); report(7,7);
    report(15,15); report(4,4); report(7,0); report(7,0);
    assert(nx_scroll_mode(0) == 0 && nx_scroll_mode(-1) == 0);
    sample(430,2,110,20);
    sample(460,2,220,40);
    sample(490,2,340,60);
    sample(515,1,340,60);
    assert(nx_scroll_mode(1) == 1);
    sample(520,1,330);
    sample(530,0,0);
    report(7,0); report(7,0); report(7,0); report(4,0);
    assert(reports.empty());
    assert(nx_scroll_counters(stats,7) == 7);
    assert(stats[0]==1 && stats[1]==9 && stats[2]==1 && stats[3]==3 &&
           stats[4]==1 && !stats[5] && !stats[6]);
    // A real blank cancels the active drag. A held contact cannot tap
    // after wake, and the first fresh single-finger press still works.
    sample(600,2,0);
    sample(610,2,48);
    nx_screen_cancel();
    sample(620,1,52);
    nx_screen_rest_release();
    sample(640,1,0);
    sample(650,0,0);
    report(7,7); report(15,15); report(4,4);
    report(7,0); report(7,0); report(15,0); report(4,0); report(7,0); report(4,0);
    assert(nx_scroll_counters(stats,7) == 7 && stats[2] == 2 && stats[5] == 1);
    assert(reports.empty() && allocations == allocated && screen->terminate());
    assert(nx_scroll_mode(0) < 0 && nx_scroll_counters(stats,7) < 0);
    OSSafeReleaseNULL(screen);
}
static void testPan() {
    using Point = nxgoodix::Point;
    IOService provider;
    mode = 2;
    for (bool rotated : {false, true}) for (unsigned option : {0u, 2u, 1u}) {
        landscape = rotated;
        scroll = option;
        assert(!nx_screen_attach(&provider));
        const unsigned allocated = allocations;
        auto *timer = IOTimerEventSource::current;
        auto pt = [rotated](uint8_t id, int x, int y) -> Point {
            return rotated ? Point{uint16_t(17855 - 16*y),uint16_t(16*x),id}
                           : Point{uint16_t(16*x),uint16_t(16*y),id};
        };
        const Point a = pt(7,300,600), b = pt(2,540,602);
        const Point up = pt(7,302,552), up2 = pt(2,541,557), more = pt(7,302,489);
        const Point pair[] = {a,b}, moved[] = {up2,up}, continued[] = {more,pt(2,540,497)};
        auto scan = [](const Point *p = nullptr, unsigned n = 0) {
            hostClockNs += 8000000;
            return nx_screen_update(p,n);
        };
        // Compare all 61 report bytes, including untouched slots and lift positions.
        auto check = [rotated](unsigned flags, Point first, const Point *second = nullptr) {
            std::vector<uint8_t> expected(61,0);
            expected[0] = 1;
            auto fill = [&](Point p) {
                auto *slot = expected.data() + 1 + p.id * 6;
                const unsigned u = p.x * 32767u / 17855, v = p.y * 32767u / 39679;
                const unsigned x = rotated ? v : u, y = rotated ? 32767 - u : v;
                slot[0] = uint8_t(flags); slot[1] = p.id + 1;
                slot[2] = uint8_t(x); slot[3] = uint8_t(x >> 8);
                slot[4] = uint8_t(y); slot[5] = uint8_t(y >> 8);
            };
            fill(first);
            if (second) fill(*second);
            assert(!reports.empty() && reports.front() == expected);
            reports.erase(reports.begin());
        };
        // A held finger stays blocked after a dark cancellation. A valid
        // release while dark rearms the first post-wake touch, even if the
        // release itself must first finish cancelling an active gesture.
        assert(!scan(pair,2)); nx_screen_cancel();
        check(7,a,&b); check(15,a,&b); check(4,a,&b);
        assert(!scan(pair,2) && reports.empty());
        nx_screen_rest_release();
        assert(!scan(&a,1)); nx_screen_rest_release();
        check(7,a); check(15,a); check(4,a);
        assert(!scan(&a,1) && !scan(&up,1) && !scan());
        check(7,a); check(7,up); check(4,up);

        // The sensor reorders IDs during a parallel vertical stroke.
        assert(!scan(&a,1) && !scan(pair,2) && !scan(moved,2) && !scan(continued,2));
        check(7,a); check(7,a,&b);
        if (option != 1) {
            assert(!scan());
            check(7,up,&up2); check(7,more,continued+1); check(4,more,continued+1);
        } else {
            const Point vertical = pt(7,300,552), further = pt(7,300,489);
            check(15,a,&b); check(4,a,&b); check(7,a); check(7,vertical); check(7,further);
            assert(!scan(continued+1,1) && !scan(&b,1) && !scan());
            check(4,further);
            assert(reports.empty());
            // Replaced contacts, parallel turns and pinches must cancel
            // rather than turn into one-finger drag/drop or a fresh tap.
            const Point replaced[] = {more,pt(3,540,497)};
            const Point turn[] = {pt(7,400,552),pt(2,640,557)};
            const Point split[] = {pt(7,300,502),pt(2,540,557)};
            const Point jump[] = {pt(7,300,365),pt(2,540,362)};
            auto begin = [&]() {
                assert(!scan(pair,2) && !scan(moved,2));
                check(7,a,&b); check(15,a,&b); check(4,a,&b); check(7,a); check(7,vertical);
            };
            for (auto p : {replaced,turn,split,jump}) {
                begin();
                assert(!scan(p,2) && !scan(&a,1) && !scan());
                check(15,vertical); check(4,vertical);
                assert(reports.empty());
            }
            for (auto p : {turn,turn+1}) {
                begin();
                assert(!scan(p,1) && !scan(&a,1) && !scan());
                check(15,vertical); check(4,vertical);
                assert(reports.empty());
            }
            // Last-frame timing still matters if both fingers lift at
            // once. A real all-up also rearms the very next single tap.
            for (int elapsed : {120,121,-1}) {
                begin();
                if (elapsed < 0) hostClockNs -= 9000000;
                else hostClockNs += uint64_t(elapsed - 8) * 1000000;
                assert(!scan());
                if (elapsed != 120) check(15,vertical);
                check(4,vertical);
                assert(!scan(&a,1) && !scan());
                check(7,a); check(4,a);
                assert(reports.empty());
            }
            begin();
            hostClockNs += 200000000;
            failures = 2;
            assert(scan() && timer->armed);
            nx_screen_rest_release();
            timer->fire();
            check(15,vertical); check(4,vertical); check(4,vertical);
            assert(!scan(&a,1) && !scan());
            check(7,a); check(4,a);
            assert(reports.empty());
            // Failed cancel or lift cannot leak a synthetic down.
            for (unsigned fault : {1u,2u}) {
                assert(!scan(pair,2));
                failures = fault;
                assert(scan(moved,2) && timer->armed);
                timer->fire();
                assert(!scan(&a,1) && !scan() && !timer->armed);
                check(7,a,&b); check(15,a,&b); check(fault == 1 ? 15 : 4,a,&b); check(4,a,&b);
                assert(reports.empty());
            }
            // The transfer can also fail after the hand-off, on either
            // the new down or its first motion. Only cancellation retries.
            for (unsigned fault : {3u,4u}) {
                assert(!scan(pair,2));
                failReport = fault;
                assert(scan(moved,2) && timer->armed);
                timer->fire();
                assert(!scan(continued,2) && !scan() && !timer->armed);
                check(7,a,&b); check(15,a,&b); check(4,a,&b); check(7,a);
                if (fault == 4) check(7,vertical);
                auto last = fault == 3 ? a : vertical;
                check(15,last); check(4,last);
                assert(reports.empty());
            }
            // A real pinch, crosswise pan or late movement remains
            // entirely native, even if it later resembles a vertical pan.
            const Point pinch[] = {pt(7,250,600),pt(2,590,602)};
            const Point across[] = {pt(7,350,600),pt(2,590,602)};
            for (auto p : {pinch,across,pair}) {
                assert(!scan(pair,2));
                if (p == pair) hostClockNs += 300000000;
                assert(!scan(p,2) && !scan(moved,2) && !scan());
                check(7,a,&b); check(7,p[0],p+1); check(7,up,&up2); check(4,up,&up2);
            }
            // Moving down, then both lifting, takes the same path. An
            // interrupting third finger must instead cancel the drag.
            const Point down[] = {pt(7,300,661),pt(2,539,655)};
            const Point three[] = {down[0],down[1],pt(1,700,600)};
            for (bool third : {false,true}) {
                assert(!scan(pair,2) && !scan(down,2));
                check(7,a,&b); check(15,a,&b); check(4,a,&b);
                check(7,a); check(7,down[0]);
                if (third) {
                    assert(!scan(three,3) && !scan(&a,1));
                    check(15,down[0]);
                }
                assert(!scan());
                check(4,down[0]);
            }
        }
        assert(reports.empty() && allocated == allocations && screen->terminate());
        OSSafeReleaseNULL(screen);
        assert(liveObjects == 1);
    }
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
        assert(nx_game_keys(1)==-EBUSY && !nx_game_keys(-1));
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
        assert(!nx_display_hold());
        auto liftPower = [&]() {
            hold(0, 6);
            expect({1}); expect({0});
            assert(reports.empty() && !nx_display_tap() && nx_power_key_stats[2] == 2);
            return nx_display_hold();
        };
        hold(2, 119); assert(!liftPower());
        hold(2, 120); assert(!nx_display_hold() && !nx_display_tap());
        assert(liftPower() == 1 && nx_display_hold() == 1);
        hold(0, 101); assert(!nx_display_hold());
        hold(2, 250); assert(liftPower() == 2);
        hold(2, 1); assert(!nx_display_hold());
        hold(2, 250); assert(!liftPower()); // too long
        hold(2, 125); hold(6, 1); hold(2, 5); assert(!liftPower());
        hold(2, 125); time += 50; assert(!liftPower());
        hold(2, 125); hold(0, 1, false); assert(!liftPower());
        panelDark = true;
        hold(2, 12); panelDark = false; hold(2, 118); assert(!liftPower());
        hold(2, 125); panelDark = true; hold(2, 1); panelDark = false;
        assert(!liftPower());
        hold(2, 125); assert(liftPower() == 3);
        panelDark = true; hold(0, 1); panelDark = false;
        assert(!nx_display_hold());
        hold(12, 12); hold(0, 1, false); hold(0, 5);
        assert(reports.empty());
        failures = 2; // failed keyboard lift must retry only all-zero release
        hold(12, 11); hold(0, 5);
        assert(timer->armed);
        timer->fire();
        expect({12,0,62,0,0,0,0,0}); expect({0,0,0,0,0,0,0,0}); expect({0,0,0,0,0,0,0,0});
        assert(!timer->armed && reports.empty());
        hold(0,10);
        edge=1;hold(0,1);
        assert(reports.empty());
        panelDark=true;assert(nx_game_keys(1)==-EBUSY);panelDark=false;
        assert(!nx_game_keys(1) && nx_game_keys(-1));
        edge=1;hold(0,1);
        expect({0,0,109,0,0,0,0,0});expect({0,0,0,0,0,0,0,0});
        edge=2;hold(0,1);
        expect({0,0,110,0,0,0,0,0});expect({0,0,0,0,0,0,0,0});
        panelDark=true;edge=2;hold(0,1);panelDark=false;
        edge=1;hold(0,1,false);
        time+=60;edge=2;hold(0,1);
        edge=1;hold(12,1);hold(0,8);
        assert(reports.empty());
        failReport=2;edge=2;hold(0,1);
        assert(!nx_game_keys(-1) && timer->armed);
        timer->fire();
        expect({0,0,110,0,0,0,0,0});expect({0,0,0,0,0,0,0,0});expect({0,0,0,0,0,0,0,0});
        assert(reports.empty() && !timer->armed && !nx_game_keys(0));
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
    if (argc == 2 && !std::strcmp(argv[1], "pan")) { testPan(); testOnlineScroll(); return 0; }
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
