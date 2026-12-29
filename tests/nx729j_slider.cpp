// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "NxSlider.h"
#include <assert.h>
#include <errno.h>
#include <string.h>

using IOReturn=int;
constexpr int kIOReturnNotReady=-1, kIOReturnBadArgument=-2, kIOReturnSuccess=0;
constexpr unsigned kMaxLevel=2047, kMaxNits=500;
static int native_backlight_stats[16], failure, moveError;
static unsigned moves, dbv=2048, epoch=1;
static bool on=false;
static bool nx_panel_epoch(uint32_t *id) { *id=epoch; return on; }
static int nx_panel_move(unsigned goal, uint32_t id, unsigned *actual) {
    assert(on && id==epoch);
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
    unsigned level=0, scheduled=0, wait=0;
    bool published=false, fixed=false, scheduleFail=false;
    OSNumber input{};
    Mock *request=this, *dictionary=this;
    OSNumber *getObject(const char *key) {
        return fixed==(!strcmp(key,"brightness-nits")) ? &input : nullptr;
    }
    static unsigned levelForNits(int32_t n) { return n>0 ? kMaxLevel : 0; }
    int setTimeoutMS(unsigned delay) { wait=delay; ++scheduled; return scheduleFail ? -1 : 0; }
    void publishFirst() { published=true; nxReady=1; }
    void publish(unsigned v) { assert(v==nx_slider::scale(dbv)); }
    void setProperty(const char *, unsigned, unsigned) {}
#include "Slider.inc"
    int send(uint64_t v) { input.value=v; return setProperties(); }
};

int main() {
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
    assert(!failure && moves==2);
    moveError=0;
    for (int i=0;i<8;++i) m.nxService();
    assert(moves==10 && dbv==1024);
    moveError=EIO;
    assert(!m.send(2047));
    m.nxService();
    assert(failure==EIO && m.send(100)==kIOReturnNotReady && moves==10);
    Mock lost;
    lost.published=true; lost.nxReady=1; lost.scheduleFail=true;
    assert(lost.send(100)!=0 && lost.nxFailed && !lost.nxInbox.take(epoch));
}
