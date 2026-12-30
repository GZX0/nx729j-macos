// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "NxSlider.h"
#include "NxPanelCore.h"
#include "nx729j_panel_model.h"
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Profiles.inc"
static const char *menu, *overrideKey, *overrideValue;
static const char *lookup(const char *line, const char *key) {
    const size_t n=strlen(key);
    while (*line) {
        if (!strncmp(line,key,n) && line[n]=='=') return line+n+1;
        line+=strcspn(line," \t");
        line+=strspn(line," \t");
    }
    return nullptr;
}
static const char *argument(const char *key) {
    if (overrideKey && !strcmp(overrideKey,key)) return overrideValue;
    const char *arg=lookup(menu,key);
    return arg ? arg : lookup(PE_builtin_boot_args,key);
}
static bool PE_parse_boot_argn(const char *key, unsigned *out, size_t bytes) {
    assert(bytes==sizeof *out);
    const char *arg=argument(key);
    if (!arg) return false;
    *out=unsigned(strtoull(arg,nullptr,0));
    return true;
}
static bool PE_parse_boot_arg_str(const char *key, char *out, size_t bytes) {
    assert(bytes>=3);
    const char *arg=argument(key);
    if (!arg) return false;
    size_t n=strcspn(arg," \t");
    if (n>=bytes) n=bytes-1;
    memcpy(out,arg,n);
    out[n]=0;
    return true;
}
#include "NxAdspOnline.h"
#include "Selection.inc"

static void profiles() {
    struct Reject { const char *key, *value; };
    const Reject common[]={{"nx-bl",nullptr},{"nx-bl","1x"},{"nx-panel","3"},{"fb-gpu","1"},
        {"offline-legacy-unit-scale","1"},{"offline-legacy-gop","0"},{"offline-legacy-phase","0"},
        {"dpu-vblank","1"},{"dpu-ubwc","1"},{"backlight","0"},{"nx-batt-ps","0"},
        {"nx-wait","0"},{"adsp-fw","file"},{"usb","1"},{"cam","1"},{"buttons","0"}};
    const Reject daily[]={{"adsp",nullptr},{"adsp","2"},{"adsp","00"},{"battery","0"},
        {"battery","2"},{"nx-co","0"},{"nx-co","1"}};
    const Reject online[]={{"adsp","0"},{"adsp","2x"},{"battery",nullptr},{"battery","1"},
        {"battery","4294967298"},{"nx-co",nullptr},{"nx-co","0"},{"nx-co","01"},
        {"audio","1"},{"log-audio",nullptr},{"gpu-pool","1"},{"ethernet","0"},{"dp","0"}};
    auto reject=[](Reject r) {
        overrideKey=r.key;
        overrideValue=r.value;
        assert(!nx_panel_slider_selected());
        overrideKey=nullptr;
    };
    for (const auto *args:menus) {
        menu=args;
        assert(nx_panel_slider_selected());
        for (auto r:common) reject(r);
        if (menu==menus[0]) { for (auto r:daily) reject(r); }
        else { for (auto r:online) reject(r); }
        assert(nx_panel_slider_selected());
    }
}

static int format(char *out, unsigned capacity, const nx_panel::Session &state, const nx_panel::Sample &s) {
#include "Diagnostic.inc"
}

static void diagnostic() {
    nx_panel::Sample s{};
    nx_panel::Session state{};
    char out[512];
    assert(format(out,sizeof out,state,s)>0 && strstr(out,"gcc=0") && strstr(out,"admit_lanes=0"));
    memset(&s,0xff,sizeof s);
    s.gate=nx_panel::Gate::Profile;
    state.phase="mismatch";
    state.last=INT32_MIN;
    state.stopped=state.fired=true;
    state.base=state.current=state.packets=state.writes=state.count=state.response=UINT32_MAX;
    state.status=state.command=state.admissionLanes=state.retries=state.rechecks=UINT32_MAX;
    state.target=state.observed=state.first=state.delayed=0xffff;
    const int n=format(out,sizeof out,state,s);
    assert(n>0 && n<512 && int(strlen(out))==n && strstr(out,"clocks=omitted"));
    assert(strstr(out,"admit_lanes=ffffffff") && strstr(out,"delayed=65535 retries=4294967295 edges=4294967295"));
}

using IOReturn=int;
constexpr int kIOReturnNotReady=-1, kIOReturnBadArgument=-2, kIOReturnSuccess=0;
constexpr unsigned kMaxLevel=2047, kMaxNits=500;
static int native_backlight_stats[16], failure, moveError;
static unsigned moves, dbv=2048, epoch=1;
static bool on=false, blankDuringMove=false;
static nx_panel_test::Admission *controller;
static nx_panel::Session *panel;
static void (*duringEpoch)(), (*duringMove)();
static bool nx_panel_epoch(uint32_t *id) {
    *id=epoch;
    const bool lit=on;
    if (duringEpoch) { auto f=duringEpoch; duringEpoch=nullptr; f(); }
    return lit;
}
static int nx_panel_move(unsigned goal, uint32_t id, unsigned *actual) {
    assert(on && id==epoch);
    if (controller) {
        assert(panel && id==controller->blankFrames());
        const int rc=goal?panel->slider(*controller,goal,id):panel->step(*controller,0);
        if (!rc) *actual=dbv=panel->current;
        return rc;
    }
    if (duringMove) { auto f=duringMove; duringMove=nullptr; f(); }
    if (blankDuringMove) ++epoch;
    if (moveError) return moveError;
    if (goal) { ++moves; dbv=nx_slider::next(dbv,goal); }
    *actual=dbv;
    return 0;
}
static void fail(int, int why) { failure=why; }
static void bump(int i) { ++native_backlight_stats[i]; }
struct OSNumber {
    uint64_t value=0;
    uint64_t unsigned64BitValue() const { return value; }
};
#define OSDynamicCast(type,object) (object)
struct Mock {
    unsigned level=0, scheduled=0, wait=0, publishedLevels=0;
    bool published=false, fixed=false, scheduleFail=false;
    OSNumber input{};
    Mock *request=this, *dictionary=this;
    OSNumber *getObject(const char *key) {
        return fixed==(!strcmp(key,"brightness-nits")) ? &input : nullptr;
    }
    static unsigned levelForNits(int32_t n) { return n>0 ? kMaxLevel : 0; }
    int setTimeoutMS(unsigned delay) { wait=delay; ++scheduled; return scheduleFail ? -1 : 0; }
    void publishFirst() { published=true; nxReady=1; }
    void publish(unsigned v) { ++publishedLevels; assert(v==nx_slider::scale(dbv)); }
    void setProperty(const char *, unsigned, unsigned) {}
#include "Slider.inc"
    int send(uint64_t v) { input.value=v; return setProperties(); }
};

static void interleavings() {
    static Mock m;
    on=true;
    m.nxReady=1; m.published=true;
    // A timer racing a half-staged producer must not eat its request.
    duringEpoch=[]() { m.nxService(); };
    assert(!m.send(100) && m.nxArmed && m.nxInbox.pending());
    // A suspended producer must not clear a new request after wake.
    on=false;
    duringEpoch=[]() { on=true; ++epoch; assert(!m.send(2047)); };
    assert(!m.send(100) && m.nxArmed && m.nxInbox.drain().goal(epoch)==2048);
    m.nxService();
    duringEpoch=[]() { ++epoch; assert(!m.send(2047)); };
    assert(!m.send(100) && m.nxArmed && m.nxInbox.drain().goal(epoch)==2048);
    m.nxService();
    assert(!m.send(100));
    // The panel went dark before the timer fired. An overlapping wake
    // queues the first fresh target after the timer took its epoch.
    on=false;
    duringEpoch=[]() { on=true; ++epoch; assert(!m.send(2047)); };
    m.nxService();
    assert(m.nxInbox.pending() && m.nxArmed && !moves);
    m.nxService();
    assert(!m.nxInbox.pending() && !m.nxArmed && moves==1 && dbv==2048);
    assert(!m.send(100));
    duringEpoch=[]() { assert(!m.send(0)); };
    m.nxService();
    assert(moves==1 && !m.nxArmed);
    assert(!m.send(100));
    moveError=EAGAIN;
    for (int i=0;i<3;++i) m.nxService();
    assert(m.nxBusy==3 && m.nxArmed);
    assert(!m.send(1500));
    m.nxService();
    assert(m.nxBusy==1 && m.nxArmed && m.nxInbox.pending());
    // A producer during a failed transaction owns its own timer and
    // request. The failed transaction's resume must not overwrite it.
    duringMove=[]() { assert(!m.send(2047)); };
    m.nxService();
    assert(!m.nxBusy && m.nxArmed);
    moveError=0;
    m.nxService();
    assert(moves==2 && dbv==2048 && !m.nxArmed);
    // Wake after the final verified DBV, before publication. Do not
    // resume the fade or publish the old request into the new interval.
    assert(!m.send(100));
    blankDuringMove=true;
    m.nxService();
    assert(moves==3 && dbv==1920 && m.publishedLevels==2 && !m.nxArmed && !m.nxInbox.pending());
    blankDuringMove=false;
    on=false; moves=0; dbv=2048;
}

static void dragOnPanel() {
    // Reproduce the observed count and final DBV, without claiming the
    // unseen intermediate brightness levels were present on the phone.
    Mock service;
    nx_panel_test::Admission bus;
    nx_panel::Session state;
    bus.after=UINT32_MAX;
    controller=&bus; panel=&state;
    epoch=0; on=true;
    for (unsigned i=0;i<7;++i) service.nxService();
    assert(service.published && state.packets==5 && state.base==2048 && !state.writes);
    for (unsigned i=1;i<=25;++i) {
        assert(service.send(nx_slider::scale(2048-313*i/25))==kIOReturnSuccess);
        service.nxService();
        assert(state.writes==i && !service.nxArmed && !service.nxFailed);
    }
    assert(dbv==1735 && state.current==1735 && state.packets==155);
    auto edge=[&](unsigned packet,unsigned check) {
        bus.after=bus.triggered+packet;
        bus.edgeRead=false;
        bus.samples=0;
        bus.sampleAt=check;
    };
    // STATUS=0 with the data lanes still active just before 0x52.
    edge(2,2);
    assert(!service.send(nx_slider::scale(1700)));
    service.nxService();
    assert(service.nxDeferrals==1 && service.nxArmed && state.writes==25 && !state.fired);
    assert(state.command==nx_panel::getDbv && state.current==1735 && !state.status);
    // A newer target replaces the deferred command. Inject the same
    // edge on its post-write read. It must not enqueue a second write.
    edge(5,1);
    assert(!service.send(nx_slider::scale(1792)));
    service.nxService();
    assert(state.writes==26 && state.rechecks==1 && dbv==1792 && !service.nxArmed);
    assert(!state.stopped && !service.nxFailed && !service.nxInbox.pending());
    assert(service.publishedLevels==26 && state.packets==163 && bus.triggered==163);
    // Alternate post-write packet and sample order across both ramps.
    for (unsigned sweep=0;sweep<80;++sweep) {
        const unsigned goal=sweep%2?2048:1024;
        assert(!service.send(nx_slider::scale(goal)));
        unsigned steps=0;
        while (service.nxArmed) {
            assert(++steps<=8);
            edge(4+(steps&1),1+((steps>>1)&1));
            const auto writes=state.writes;
            service.nxService();
            assert(state.writes==writes+1 && state.rechecks==state.writes-25);
            assert(state.packets==7+6*state.writes && state.packets==bus.triggered);
            assert(!service.nxFailed && !state.stopped && !state.retries);
            bus.restored();
        }
        assert(dbv==goal && state.current==goal && bus.level==goal);
    }
    assert(state.writes==664 && state.rechecks==639 && service.publishedLevels==664);
    edge(4,2); bus.finalRace=true;
    assert(!service.send(100));
    service.nxService();
    assert(state.stopped && service.nxFailed && failure==EBUSY);
    assert(state.writes==665 && service.publishedLevels==664 && !service.nxArmed);
    assert(dbv==2048 && state.current==2048 && bus.level==1920);
    assert(service.send(100)==kIOReturnNotReady && state.writes==665);
    controller=nullptr; panel=nullptr; failure=0; on=false; epoch=1;
}

int main() {
    profiles();
    diagnostic();
    dragOnPanel();
    interleavings();
    Mock m;
    assert(m.send(100)==kIOReturnNotReady);
    m.nxService();
    assert(!m.published && m.wait==500);
    on=true;
    for (int i=0;i<6;++i) m.nxService();
    assert(!m.published);
    m.nxService();
    assert(m.published && !moves && !failure);
    const unsigned start=m.scheduled;
    for (unsigned i=700;i>=100;--i) assert(!m.send(i));
    assert(m.scheduled==start+1 && m.wait==50);
    m.nxService();
    assert(dbv==1920 && moves==1);
    assert(!m.send(2047));
    m.nxService();
    assert(dbv==2048 && moves==2);
    assert(!m.send(100));
    ++epoch;
    m.nxService();
    assert(moves==2 && !failure);
    assert(!m.send(100));
    m.fixed=true;
    assert(!m.send(0xffffffffu));
    m.nxService();
    assert(moves==2 && m.send(uint64_t(1)<<32)==kIOReturnBadArgument);
    m.fixed=false;
    assert(!m.send(100));
    moveError=EAGAIN;
    m.nxService();
    assert(!failure && moves==2 && m.nxBusy==1 && m.nxDeferrals==1);
    const unsigned queued=m.scheduled;
    m.nxService();
    m.nxService();
    m.nxService();
    assert(!failure && moves==2 && m.scheduled==queued+2 && !m.nxBusy && !m.nxArmed);
    assert(!m.nxInbox.pending() && m.nxDeferrals==4);
    assert(!m.send(100));
    blankDuringMove=true;
    m.nxService();
    blankDuringMove=false;
    assert(!failure && !m.nxBusy && !m.nxArmed && !m.nxInbox.word);
    assert(!m.send(100));
    m.nxService();
    assert(m.nxBusy==1 && m.nxArmed);
    ++epoch;
    m.nxService();
    assert(!m.nxBusy && !m.nxArmed && !m.nxInbox.word && moves==2);
    assert(!m.send(100));
    m.nxService();
    assert(m.nxBusy==1 && m.nxArmed);
    assert(!m.send(2047)); // replace a deferred target with a new request
    moveError=0;
    m.nxService();
    assert(moves==3 && dbv==2048 && !m.nxBusy);
    assert(!m.send(100));
    for (int i=0;i<8;++i) m.nxService();
    assert(moves==11 && dbv==1024);
    moveError=EIO;
    assert(!m.send(2047));
    m.nxService();
    assert(failure==EIO && m.send(100)==kIOReturnNotReady && moves==11);
    Mock lost;
    lost.published=true; lost.nxReady=1; lost.scheduleFail=true;
    assert(lost.send(100)!=0 && lost.nxFailed && !lost.nxInbox.drain().goal(epoch));
}
