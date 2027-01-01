// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J explicit root requests only. No automatic serial driver or power.
#ifndef NX_QUP_TEST
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <sys/errno.h>
#endif
#include "NxQupCheck.h"
extern "C" bool nx_adsp_qup_live(bool);
extern "C" bool nx_bt_qup_ready();
extern "C" int nx_usb_thermals();
extern "C" int armcpu_nx_qup_poll(uint32_t,uint32_t,uint64_t *);
extern "C" bool sm8550_gcc_update32(volatile uint32_t *,uint32_t,uint32_t);

namespace nx_qup {
namespace {
struct Window {
    IOMemoryMap *map=nullptr;
    volatile uint32_t *v=nullptr;
    unsigned length=0;
    Window()=default;
    Window(const Window &)=delete;
    Window &operator=(const Window &)=delete;
    ~Window() { if (map) map->release(); }
    bool open(unsigned pa,unsigned size,bool writable=false) {
        if (map || (pa&3u) || !size || (size&3u)) return false;
        auto *mem=IODeviceMemory::withRange(pa,size);
        if (!mem) return false;
        map=mem->map(kIOMapAnywhere|kIOMapInhibitCache|(writable?0u:unsigned(kIOMapReadOnly)));
        mem->release();
        if (!map || map->getLength()!=size) return false;
        const auto address=map->getVirtualAddress();
        if (!address || (address&3u)) return false;
        length=size;
        v=reinterpret_cast<volatile uint32_t *>(address);
        return true;
    }
    unsigned load(unsigned offset) const {
        if ((offset&3u) || offset>=length || !v) return UINT32_MAX;
        return v[offset/4];
    }
};
class Board final {
    Window pin[5],votes,core,source,wrap,se;
    const Port *port=nullptr;
    const bool local;
public:
    explicit Board(bool active):local(active) {}
    static void fence() { __atomic_thread_fence(__ATOMIC_SEQ_CST); }
    static void delay(unsigned us) { IODelay(us); }
    static uint64_t nowUs() {
        uint64_t ns=0;
        absolutetime_to_nanoseconds(mach_continuous_time(),&ns);
        return ns/1000;
    }
    static bool live() { return nx_adsp_qup_live(false); }
    static bool irq(unsigned id,unsigned action,uint64_t &key) {
        return !armcpu_nx_qup_poll(id,action,&key);
    }
    bool open(const Port &p) {
        if (port || (local && !p.uart())) return false;
        port=&p;
        for (unsigned i=0;i<p.count;++i) {
            const auto gpio=p.gpio(i);
            if (gpio==80 || gpio==82 || !pin[i].open(0x0f100000+gpio*0x1000,gpio==81?8:4))
                return false;
        }
        return votes.open(0x152000,0x1c,true) && core.open(0x123000,0x3d8) &&
               source.open(p.hub()?0x117000:0x11e000,p.hub()?0xa0:0x778);
    }
    unsigned pad(unsigned gpio,unsigned off) const {
        for (unsigned i=0;port && i<port->count;++i)
            if (gpio==port->gpio(i)) return pin[i].load(off);
        return UINT32_MAX;
    }
    unsigned gcc(unsigned reg) const {
        if (reg>=0x52000) return votes.load(reg-0x52000);
        if (reg>=0x23000) return core.load(reg-0x23000);
        return port?source.load(reg-(port->hub()?0x17000:0x1e000)):UINT32_MAX;
    }
    bool vote(unsigned reg,unsigned clear,unsigned set) {
        if (!port || !votes.v || reg!=port->vote() || !(clear|set) || (clear && set) ||
            ((clear|set)&~(port->shared()|port->bit)) || !live()) return false;
        return sm8550_gcc_update32(votes.v+(reg-0x52000)/4,clear,set);
    }
    bool connect(const Port &p,bool write) {
        return port==&p && write==local && (!write || p.uart()) &&
               wrap.open(p.wrapper(),8) && se.open(p.engine,p.hub()?0xe20:0x2008,write);
    }
    unsigned wrapper() const { return wrap.load(4); }
    bool read(unsigned reg,unsigned &out) const {
        if (reg==0x780 && !local) return false;
        out=se.load(reg);
        return out!=UINT32_MAX;
    }
    bool write(unsigned reg,unsigned value) {
        if (!local || !port || !port->uart() || !se.v || reg>=se.length || !live()) return false;
        switch (reg) {
            case 0x48: case 0x4c: case 0x7c: case 0x22c: case 0x254: case 0x25c:
            case 0x260: case 0x264: case 0x268: case 0x26c: case 0x280: case 0x284:
            case 0x288: case 0x28c: case 0x294: case 0x2a4: case 0x2a8: case 0x2ac:
            case 0x80c: case 0x810: case 0x814: break;
            case 0x270: if (value && value!=8) return false; break;
            case 0x600: case 0x630: if (value!=(1u<<27)) return false; break;
            case 0x604: case 0x634: if (value!=4) return false; break;
            case 0x618: if (value&~0x4c000011u) return false; break;
            case 0x648: if (value&~0x0c000010u) return false; break;
            case 0x700: if (value!=0x49a5c36du && value!=0x702cb196u) return false; break;
            default: return false;
        }
        se.v[reg/4]=value;
        return true;
    }
};

unsigned busy,running,attempted,request;
bool uartChecked;
Report latest{};
void runOne(void *,wait_result_t) {
    thread_set_thread_name(current_thread(),"nx729j-qup");
    Report result{};
    result.request=request;
    result.step=Report::Guard;
    const bool uart=request==1 || request==loop;
    if (!nx_adsp_qup_live(true) || (uart && !nx_bt_qup_ready()) || nx_usb_thermals())
        result.fail(Report::Denied);
    else {
        Board hw(request==loop);
        result=execute(hw,request);
    }
    latest=result;
    if (request==1) uartChecked=result.ok();
    if (result.changed || result.retained || result.ok()) attempted|=1u<<request;
    __atomic_store_n(&running,0u,__ATOMIC_RELEASE);
    thread_terminate(current_thread());
}
struct Guard {
    bool held=!__atomic_exchange_n(&busy,1u,__ATOMIC_ACQUIRE);
    ~Guard() { if (held) __atomic_store_n(&busy,0u,__ATOMIC_RELEASE); }
};
} // namespace
extern "C" int nx_qup_submit(unsigned which) {
    if (!which || which>loop) return -EINVAL;
    Guard lock;
    if (!lock.held || __atomic_load_n(&running,__ATOMIC_ACQUIRE) || latest.retained) return -EBUSY;
    if (attempted&(1u<<which)) return -EALREADY;
    // Loopback is a distinct second request after a clean clocked survey.
    if (which==loop && !uartChecked) return -EINVAL;
    if (!nx_adsp_qup_live(true) || ((which==1 || which==loop) && !nx_bt_qup_ready())) return -EBUSY;
    const unsigned old=request;
    request=which;
    __atomic_store_n(&running,1u,__ATOMIC_RELEASE);
    thread_t thread=nullptr;
    if (kernel_thread_start(runOne,nullptr,&thread)!=KERN_SUCCESS) {
        request=old;
        __atomic_store_n(&running,0u,__ATOMIC_RELEASE);
        return -EAGAIN;
    }
    thread_deallocate(thread);
    return 0;
}
extern "C" int nx_qup_snapshot(char *text,unsigned cap) {
    if (!text || cap<2) return -EINVAL;
    text[0]=0;
    Guard lock;
    if (!lock.held) return -EBUSY;
    const auto &r=latest;
    int n=0;
    if (__atomic_load_n(&running,__ATOMIC_ACQUIRE))
        n=snprintf(text,cap,"qup=running request=%u",request);
    else if (!r.request) n=snprintf(text,cap,"qup=idle");
    else n=snprintf(text,cap,
        "qup=%s request=%u step=%u err=%u retained=%u initial=%05x taken=%05x cfg=%06x hz=%u"
        " wrap=%08x proto=%u rev=%u tx=%u rx=%u dma=%02x irq=%x active=%04x writes=%u echo=%u",
        r.ok()?"done":"stopped",r.request,unsigned(r.step),unsigned(r.error),unsigned(r.retained),
        r.initial,r.taken,r.cfg,r.hz,r.version,r.protocol,r.revision,r.tx,r.rx,r.dma,r.irq,
        r.activity,r.writes,r.echoed);
    if (n<=0 || unsigned(n)>=cap) { text[0]=0; return -EOVERFLOW; }
    return n;
}
} // namespace nx_qup
