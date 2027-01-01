// SPDX-License-Identifier: BSD-2-Clause-Patent
// Run the real network loop. Only delivery to IONetworkingFamily, console
// changes, clock, locks and USB host completions are emulated.
#include "NxNcmWorker.h"
struct IOLock { bool owned=false; };
namespace worker_test {
enum Test { NoInterface, NoUser, NoLock, Replaced, WrongMode, BadOwner,
            EarlyLock, BeforePublish, NoPublish, Offline, Loss, Revoked, Disconnect, Stop, Count };
static struct Session {
    Test test;
    int32_t seed=77;
    unsigned reads=0,releases=0,calls=0,wakes=0,checks=0,step=0,notices=0;
    bool live=true;
    IOLock lock{};
    uint8_t *bytes=nullptr;
    ncm::Channel *link=nullptr;
    pc::Activity record{};
    void tick() {
        using namespace sm8750usb::dwc3;
        using Layout=sm8750usb::Layout;
        const auto i=step++;
        assert(i<16 && !core(GEVNTCOUNT));
        auto event=[&](uint32_t e) {
            memcpy(bytes+i*4,&e,4);
            core(GEVNTCOUNT)=4;
        };
        auto done=[&](unsigned ep) {
            auto *t=reinterpret_cast<uint32_t *>(bytes+Layout::kTrbs+32*ep);
            assert(t[3]&TRB_HWO);
            t[3]&=~TRB_HWO;
            t[2]=0;
            event((ep<<1)|(EPT_XFER_COMPLETE<<6));
        };
        auto setup=[&](uint8_t t,uint8_t req,uint8_t v,uint8_t ix) {
            const uint8_t a[]={t,req,v,0,ix,0,0,0};
            memcpy(bytes+Layout::kSetup,a,8);done(0);
        };
        if (test==EarlyLock) {++seed;return;}
        switch(i) {
        case 0:event(1|DEVT_RESET<<8);break;
        case 1:core(DSTS)=0;event(1|DEVT_CONNECT_DONE<<8);break;
        case 2:setup(0,5,32,0);break;
        case 3:case 6:case 9:event(2|EPT_XFER_NOT_READY<<6|EP0_NOTREADY_STATUS<<12);break;
        case 4:case 7:case 10:done(1);break;
        case 5:setup(0,9,1,0);break;
        case 8:setup(1,11,1,1);break;
        case 11:
            assert(link && link->inUse());
            if (test==Offline) link->shutdown(8);
            if (test==Loss) live=false;
            if (test==Revoked) {++seed;link->enable(false);}
            if (test==Disconnect) event(1|DEVT_DISCONNECT<<8);
            break;
        case 12:
            assert(test==Stop);
            assert(record.node && record.net.active() && record.net.unit==7);
            link->shutdown(0);
            break;
        default:assert(false);
        }
    }
} s{};
}
IOLock *IOLockAlloc() {
    using namespace worker_test;
    if (s.test==Replaced) ++s.seed;
    return s.test==NoLock?nullptr:&s.lock;
}
void IOLockLock(IOLock *lock) {
    assert(lock==&worker_test::s.lock && !lock->owned);
    lock->owned=true;
}
void IOLockUnlock(IOLock *lock) {
    assert(lock==&worker_test::s.lock && lock->owned);
    lock->owned=false;
}
void IOLockWakeup(IOLock *lock,void *arg,bool one) {
    assert(lock->owned && !one && static_cast<ncm::Wake *>(arg)->lock==lock);
    ++worker_test::s.wakes;
}
void clock_interval_to_deadline(uint32_t n,uint32_t scale,uint64_t *end) {
    assert(n==1 && scale==kMillisecondScale);
    *end=ns+n*scale;
}
int IOLockSleepDeadline(IOLock *lock,void *arg,uint64_t end,int wait) {
    assert(lock->owned && static_cast<ncm::Wake *>(arg)->lock==lock && wait==THREAD_UNINT);
    assert(ns<end);ns=end;
    IOLockUnlock(lock);
    worker_test::s.tick();
    IOLockLock(lock);return 0;
}
namespace nx_usb {
ConsoleUser consoleUser(uint32_t user) {
    using namespace worker_test;
    assert(user==501 && ++s.reads==1);
    if (s.test==NoUser) return {};
    return {&s,&s.seed,s.seed,11};
}
void ConsoleUser::release() {
    using namespace worker_test;
    assert(++s.releases==1 && (!object || object==&s) && !s.lock.owned);
    *this={};
}
namespace ncm {
extern "C" bool nx_ncm_available() {return worker_test::s.test!=worker_test::NoInterface;}
extern "C" bool nx_ncm_attach(Channel *ch,Wake *w) {
    using namespace worker_test;
    assert(++s.calls==1 && !s.lock.owned && w->lock==&s.lock && s.step==11);
    assert(ch->lineOpen() && !ch->current() && !ch->inUse() && s.seed==77);
    if (s.test==NoPublish) return false;
    s.link=ch;
    return ch->attach(7) && ch->enable(true);
}
}
}
static void networkWorkers() {
    using namespace worker_test;
    static uint8_t pool[dma::kBytes+2*dma::kTableBytes];
    auto *data=reinterpret_cast<uint8_t *>((uintptr_t(pool)+16383)&~uintptr_t(16383));
    auto *root=reinterpret_cast<uint64_t *>(data+dma::kBytes);
    for (unsigned n=0;n<Count;++n) {
        s={};s.test=Test(n);s.bytes=data;
        reset();sink=8;sm=0x19;misc=0xa9;
        pc::Frame frame{};
        {
            Port p;
            assert(p.prepare() && frame.capture([&](uint64_t a,uint32_t &v){return p.readPhysical(a,v);}));
            allocated=mapped=dropped=released=0;
        }
        pc::Backend b{&s,misc,frame,{data,dma::kBytes,root,dma::kTableBytes},
            {12,0x80000000,0x1000090000000,dma::kSid,dma::kIova,dma::kBytes,0x80a03020,0x38001,
             0xff44,0xc01027,0x1f303,1},
            [](void *,dma::Window w,const dma::Config &c){return w.data && c.generation==12;},
            [](void *,dma::Window,const dma::Config &,bool active){
                assert(active==(s.checks==4));++s.checks;return true;},
            [](void *){return s.live;},
            [](void *,const pc::Activity &a){
                s.record=a;++s.notices;
                // Publish the new console before an attach in the same loop.
                if (s.test==BeforePublish && a.dtr && s.seed==77) ++s.seed;
            },true};
        if (s.test==worker_test::WrongMode) b.network=false;
        if (s.test==BadOwner) b.context=nullptr;
        pc::NetworkWorker<OnlineIo> worker{};
        pc::Activity a{};
        const bool ok=worker.run(b,a);
        assert(a.network && s.reads==s.releases && !s.lock.owned);
        if (n<EarlyLock) {
            assert(!ok && !a.writes && !allocated && !s.step && !s.notices && !s.checks &&
                !s.calls && a.stage==pc::Empty && a.error!=pc::None);
            continue;
        }
        assert(ok && a.halted && a.stage==pc::Restored && !a.node && !a.open && !a.dtr &&
            !a.net.active() && !a.net.bps && a.net.ended && s.wakes && s.checks==6 && s.reads==1 &&
            !worker.device.pipe().current() && !s.record.node && s.record.stage==pc::Restored);
        assert(s.calls==unsigned(n>=NoPublish));
        if (s.test==EarlyLock || s.test==BeforePublish || s.test==Revoked)
            assert(a.error==pc::Node && a.net.reason==11);
        if (s.test==NoPublish) assert(a.error==pc::Node && a.net.reason==12);
        if (s.test==Offline) assert(a.error==pc::Node && a.net.reason==8);
        if (s.test==Loss) assert(a.error==pc::Health);
        if (s.test==Disconnect) assert(a.error==pc::Gadget);
        if (s.test==Stop) assert(a.error==pc::Node && a.net.reason==0);
        const auto after=s.checks;
        assert(!worker.device.start(b) && !worker.device.halt() && s.checks==after);
    }
}
