// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercise physical-hub request handling on the same event-ring emulator
// as the original limited keyboard/mouse path.
#define main legacy_transfer_tests
#include "nx729j_hid_transfer.cpp"
#undef main

static void physical(unsigned stride) {
    Setup f(stride,10,233,251);
    f.hw.nativeMode();
    assert(!f.tx.assigned(1) && f.start() && f.tx.handoff(config()));
    assert(f.tx.assigned(1)==1 && !f.tx.assigned(0) && !f.tx.assigned(2));
    uint8_t buf[512]{};
    assert(f.tx.hubDescriptor(0x100,buf,18) && buf[4]==9 && buf[8]==0xd1);
    assert(f.tx.hubDescriptor(0x200,buf,25) && buf[18]==7 && buf[20]==0x81);
    assert(f.tx.hubDescriptor(0x2900,buf,9) && buf[2]==2 && buf[5]==50);
    const auto writes=f.hw.writes;
    assert(!f.tx.handoff(config()) && !f.tx.hubDescriptor(0x300,buf,8) &&
           !f.tx.hubDescriptor(0x2900,buf,11) && !f.tx.hubDescriptor(0x100,buf,17) &&
           !f.tx.hubDescriptor(0x200,nullptr,9) && writes==f.hw.writes);
    f.hw.attach(1,Keyboard|Mouse,Full);
    f.hw.device[1].wheel();
    assert(!f.tx.bitmap(buf,2));
    f.hw.statusEvent(2);
    assert(f.tx.control(1,0x23,1,16,1,nullptr,0) && f.tx.bitmap(buf,2)==1 && buf[0]==2);
    assert(f.tx.control(1,0x23,3,4,1,nullptr,0) && f.tx.control(1,0x23,1,20,1,nullptr,0));
    // xHC caches its running dequeue. Three completed notifications
    // precede the first address and no cursor has been written back.
    for (unsigned i=0;i<2;++i) {
        assert(f.tx.bitmap(buf,2)==0);
        f.hw.statusEvent(2);
        assert(f.tx.bitmap(buf,2)==1 && buf[0]==2);
    }
    f.hw.mem.put(outCtx+3*stride+8,iova(parked)|1u);
    auto slot=f.tx.address(1,1,1,Full,8);
    assert(slot==2 && f.tx.assigned(slot)==2);
    assert(f.tx.control(slot,0x80,6,0x100,0,buf,8) && buf[7]==16 && f.tx.packet(slot,buf[7]));
    uint8_t h[9]{};
    Device dev;
    assert(f.tx.control(slot,0x80,6,0x200,0,h,9) &&
           f.tx.control(slot,0x80,6,0x200,0,buf,h[2]) &&
           Device::parse(h,buf,h[2],Full,dev) && dev.count==2);
    assert(f.tx.configure(slot,dev.endpoints,2,dev.maxMa) && f.tx.assigned(slot)==2);
    assert(f.tx.control(slot,0,9,dev.number,0,nullptr,0));
    for (auto &ep:dev.endpoints) {
        assert(!f.tx.nativeProtocol(slot,ep,0));
        assert(!f.tx.reportDescriptor(slot,ep,buf,ep.reportBytes+1));
        assert(f.tx.reportDescriptor(slot,ep,buf,ep.reportBytes));
        assert(buf[0]==5 && buf[ep.reportBytes-1]==0xc0);
        assert(!f.tx.reportDescriptor(slot,ep,buf,ep.reportBytes));
        assert(f.tx.nativeProtocol(slot,ep,0) && f.tx.nativeProtocol(slot,ep,1));
        assert(!f.tx.nativeProtocol(slot,ep,2) && !f.tx.interrupt(slot,ep,buf,64));
        assert(!f.tx.nativeProtocol(slot,ep,0));
    }
    for (unsigned i=0;i<348;++i) {
        assert(!f.tx.bitmap(buf,2) && !f.tx.bitmap(buf,2));
        f.hw.report(1,0x82,5,7,i&31,1);
        f.hw.statusEvent(4,1+(i&1));
        assert(f.tx.bitmap(buf,2)==int(1+(i&1)) && buf[0]==4 && (!(i&1) || !buf[1]));
        assert(f.tx.interrupt(slot,dev.endpoints[1],buf,64)==5 && buf[0]==7 && buf[1]==(i&31));
        assert(!f.tx.interrupt(slot,dev.endpoints[0],buf,64));
    }
    assert(f.hw.statusIn.wraps>10 && f.hw.indications==351 && !f.hw.erdpFence);
    assert(!f.tx.bitmap(buf,2));
    f.tx.close(slot,false);
    assert(!f.tx.assigned(slot) && f.tx.finish() && !f.hw.selection &&
           !f.hw.statusPending && f.hw.closes==2 && !f.hw.enabledOutlets);
    assert(!f.tx.assigned(1) && !f.tx.finish());
}
static void statusErrors() {
    for (unsigned fail=0;fail<14;++fail) {
        Setup f(64,0,0,0,fail==0);
        f.hw.nativeMode();
        HubConfig c=config();
        assert(f.start());
        if (fail==1) c.selfPowered=false;
        if (fail==2) c.interval=1;
        if (fail==3) c.packet=c.payload=3;
        if (fail<=3) { assert(!f.tx.handoff(c) && !f.hw.indications);continue; }
        assert(f.tx.handoff(c) && f.tx.bitmap(f.hw.data,1)==0);
        uint8_t buf[2]{};
        switch (fail) {
        case 4:f.hw.statusEvent(0);break;
        case 5:f.hw.statusEvent(8);break;
        case 6:f.hw.statusEvent(0x102,2);break;
        case 7:f.hw.fault=Fault::OldInterrupt;f.hw.statusEvent(2);break;
        case 8:f.hw.held=false;break;
        case 9:f.hw.noStop=true;assert(!f.tx.finish() && f.hw.selection);continue;
        case 10:f.hw.stopLate=true;assert(f.tx.finish() && !f.hw.selection);continue;
        case 11:f.hw.fault=Fault::Detached;break;
        case 12:f.hw.event(f.hw.statusPending,1,3,26,2);break;
        default:f.hw.event(f.hw.statusPending,1,3,13,1);f.hw.statusEvent(4);break;
        }
        assert(f.tx.bitmap(buf,2)<0 && !f.tx.finish() && !f.hw.closes && f.hw.selection==1);
    }
}

#include "NxNativeHost.h"
namespace nxn = nx_usb::xhci::native;
using NR=nxn::Result;
struct PortalTest : nxn::Mailbox {
    nxn::Counts stats{};
    void report(const nxn::Counts &v) {stats=v;}
};
struct Host {
    Setup f;
    PortalTest io;
    nxn::State state{};
    nxn::Engine<Transport<Model>,PortalTest> pump;
    uint64_t now=30;
    static constexpr uint32_t identity=0x112218d1;
    const bool grant;
    Host(unsigned stride=64,bool power=false):f(stride,7,239,248,power),pump(f.tx,io,state),grant(power) {
        f.hw.nativeMode();
        assert(f.start());
    }
    bool start(uint32_t id=identity) {
        return pump.begin(Model::generation,1,id,config(),hub(f.hw.nports),grant);
    }
    void tick(unsigned plus=4) {now+=plus;assert(pump.poll(now));}
    nxn::Work post(unsigned cookie,nxn::SetupPacket setup,unsigned ep=0,unsigned capacity=0) {
        nxn::Work w{};
        assert(io.post({cookie,ep,capacity?capacity:setup.length,setup},w));
        return w;
    }
    nxn::Reply get(nxn::Work w,NR rc=NR::Done) {
        nxn::Reply b{};
        assert(io.pop(w,b) && b.status==rc && (rc==NR::Done || !b.bytes));
        return b;
    }
    nxn::Reply ctrl(unsigned cookie,nxn::SetupPacket setup,NR rc=NR::Done) {
        auto w=post(cookie,setup);
        tick(); return get(w,rc);
    }
    unsigned plug(unsigned id,unsigned prot,unsigned speed=Low,bool wheel=false,
                  bool supported=true,bool malformed=false) {
        f.hw.attach(id,prot,speed);
        if (wheel) f.hw.device[id].wheel();
        if (malformed) f.hw.device[id].cfg[9+5]=1;
        return enumerate(1,id,speed,supported);
    }
    unsigned enumerate(unsigned via,unsigned id,unsigned speed,bool supported=true) {
        const bool nested=via!=1;
        const auto number=uint16_t(nested?id-8:id);
        const auto initial=ctrl(via,{0xa3,0,0,number,4});
        assert(initial.bytes==4 && initial.data[0]==1 && initial.data[1]==1 && initial.data[2]==1);
        ctrl(via,{0x23,1,16,number,0});
        auto a=post(via,{0x23,3,4,number,0});
        // The first connection sample can predate SET_FEATURE's
        // completion when a switched outlet is still settling.
        const auto key=nested?id+8:id;
        const bool settled=now-state.ports[key].since>=100;
        nxn::Reply b{};
        if (!settled) {tick(80);assert(!io.pop(a,b));tick(24);}
        else tick(4);
        get(a);
        auto q=post(via,{0xa3,0,0,number,4});
        tick(4); assert(!io.pop(q,b) && state.phase==nxn::State::Recover);
        tick(9); assert(!io.pop(q,b) && state.phase==nxn::State::Recover);
        tick(1); assert(!io.pop(q,b) && state.phase==nxn::State::Address);
        tick(2);
        auto reply=get(q);
        assert(reply.bytes==4 && reply.data[2]==16 && (reply.data[0]&2)==(supported?2:0));
        ctrl(via,{0x23,1,20,number,0});
        if (!supported) return 0;
        auto slot=f.hw.device[id].slot;
        auto *route=io.at(slot-1);
        assert(route && route->address==slot && route->slot==slot &&
               route->port==(nested?((unsigned(number)<<4)|f.hw.bridge):id) &&
               route->parent==(nested?via:0) &&
               route->speed==speed && route->appleSpeed()==(speed==High?2u:speed==Low?0u:1u));
        const auto c=unsigned(route->cookie);
        auto desc=ctrl(c,{0x80,6,0x100,0,64});
        auto info=ctrl(c,{0x80,6,0x200,0,9});
        auto cfg=ctrl(c,{0x80,6,0x200,0,512});
        assert(desc.bytes==18 && desc.data[8]==1 && cfg.bytes==info.data[2] &&
               !memcmp(cfg.data,f.hw.device[id].cfg,cfg.bytes));
        return c;
    }
    void choose(unsigned c) {
        ctrl(c,{0,9,1,0,0});
        ctrl(c,{0,9,1,0,0});
        auto active=ctrl(c,{0x80,8,0,0,1});
        assert(active.bytes==1 && active.data[0]==1);
    }
    void stop() {
        pump.stop();pump.stop();
        assert(!io.online() && pump.failure()==Failure::None && !pump.count() &&
               f.tx.finish() && !f.hw.selection && !f.hw.enabledOutlets && !f.hw.restoredOutlets);
    }
};
#include "nx729j_native_branch.h"
#include "nx729j_native_outlets.h"
#include "nx729j_native_receiver.h"
#include "nx729j_native_lights.h"
static void appleEnumeration(unsigned stride) {
    Host h(stride);
    assert(h.start());
    assert(h.io.at(0) && h.io.at(0)->appleSpeed()==2 && h.io.at(0)->port==0);
    auto b=h.ctrl(1,{0x80,6,0x100,0,8});
    assert(b.bytes==8 && b.data[4]==9 && b.data[7]==64);
    b=h.ctrl(1,{0x80,6,0x100,0,18});
    assert(b.bytes==18 && b.data[8]==0xd1 && b.data[9]==0x18);
    b=h.ctrl(1,{0x80,6,0x200,0,255});
    assert(b.bytes==25 && b.data[20]==0x81);
    h.ctrl(1,{0x80,6,0x300,0,254},NR::Unsupported);
    h.ctrl(1,{0x80,6,0xf00,0,5},NR::Unsupported);
    h.ctrl(1,{0,9,1,0,0});
    h.ctrl(1,{0x23,3,8,1,0});
    h.ctrl(1,{0x23,1,8,1,0},NR::Unsupported);
    h.ctrl(1,{0x23,3,4,0,0},NR::Unsupported);
    b=h.ctrl(1,{0xa0,6,0x2900,0,71});
    assert(b.bytes==9 && b.data[1]==0x29 && b.data[2]==2);
    auto irq=h.post(1,{},0x81,2);
    h.tick();
    auto k=h.plug(1,Keyboard,Low);
    h.choose(k);
    b=h.ctrl(k,{0x81,6,0x2100,0,9});
    assert(b.bytes==9 && b.data[7]==63);
    b=h.ctrl(k,{0x81,6,0x2200,0,100});
    assert(b.bytes==63 && b.data[3]==6 && b.data[62]==0xc0);
    h.ctrl(k,{0x21,11,0,0,0});
    b=h.ctrl(k,{0xa1,3,0,0,1});
    assert(b.bytes==1 && !b.data[0]);
    h.ctrl(k,{0x21,11,1,0,0});
    h.ctrl(k,{0x21,11,2,0,0},NR::Unsupported);
    h.ctrl(k,{0x21,10,0,0,0});
    h.ctrl(k,{0x21,10,1,0,0},NR::Unsupported);
    h.ctrl(k,{0x21,10,0xff00,0,0});
    assert(h.ctrl(k,{0xa1,2,0,0,1}).data[0]==255 && h.f.hw.idleOps==3);
    assert(!h.ctrl(k,{0x81,10,0,0,1}).data[0]);
    h.ctrl(k,{0x81,6,0x2200,1,9},NR::Unsupported);
    auto m=h.plug(2,Mouse,Full,true);
    h.choose(m);
    b=h.ctrl(m,{0x81,6,0x2200,0,512});
    assert(b.bytes==sizeof Child::scroll && !memcmp(b.data,Child::scroll,b.bytes));
    assert(h.f.hw.configs==2 && h.pump.count()==2);
    h.f.hw.statusEvent(6);
    h.tick();b=h.get(irq);
    assert(b.bytes==1 && b.data[0]==6);
    for (unsigned i=0;i<140;++i) {
        auto key=h.post(k,{},0x81,8);
        auto motion=h.post(m,{},0x82,8);
        h.tick();
        h.f.hw.report(1,0x81,8,0,0,4+i%20);
        h.f.hw.report(2,0x82,5,7,1,2);
        h.tick();
        auto x=h.get(key), y=h.get(motion);
        assert(x.bytes==8 && x.data[2]==4+i%20 && y.bytes==5 && y.data[2]==2);
        for (auto x:h.state.reply) assert(!x);
        assert(!h.f.hw.slot[2].pending[0].trb && !h.f.hw.slot[3].pending[0].trb);
    }
    assert(h.pump.keyboardReports()==140 && h.pump.mouseReports()==140);
    auto pending=h.post(k,{},0x81,8);
    h.tick();
    h.f.hw.unplug(1);
    h.f.hw.transaction(2);
    h.tick();
    h.get(pending,NR::Gone);
    assert(!h.io.find(k) && h.io.find(m) && h.pump.count()==1);
    h.ctrl(1,{0x23,1,16,1,0});
    auto k2=h.plug(1,Keyboard|Mouse,Full,true);
    assert(k2>k && h.io.find(k2)->slot==2);
    h.choose(k2);
    assert(h.pump.count()==3);
    h.stop();
    assert(h.io.stats.online==3 && h.io.stats.address==3 && h.io.stats.lost==1 &&
           h.io.stats.bitmap==1 && !h.io.count());
}
static void abandoned() {
    Host h;
    assert(h.start());
    auto key=h.plug(1,Keyboard,High);
    h.choose(key);
    auto old=h.post(key,{},0x81,8);
    auto next=h.post(key,{},0x81,8);
    h.tick();
    assert(h.io.cancel(old));h.get(old,NR::Cancel);
    auto after=h.post(key,{},0x81,8);
    assert(after.index==old.index && !h.io.cancel(old));
    h.f.hw.report(1,0x81,8,0,0,6);h.tick();
    nxn::Work ready{};
    assert(!h.io.ready(ready) && h.state.totals.stale==1);
    h.tick();
    h.f.hw.report(1,0x81,8,0,0,9);h.tick();
    assert(h.io.ready(ready) && ready.ticket==next.ticket && h.get(next).data[2]==9);
    h.f.hw.report(1,0x81,8,0,0,10);h.tick();
    assert(h.get(after).data[2]==10);
    h.stop();
}
static void blocked() {
    {
        Host h;
        assert(!h.start(Host::identity+1) && !h.io.online() && !h.f.hw.assigned);
    }
    {
        Host h;
        assert(h.start());
        h.plug(1,Keyboard,Low,false,false,true);
        assert(!h.io.at(1) && !h.pump.count() && h.state.totals.isolates==1);
        auto m=h.plug(2,Mouse,Full,false);
        h.ctrl(m,{0,9,1,0,0},NR::Gone);
        assert(!h.io.find(m) && !h.pump.count() && h.state.totals.isolates==2);
        h.stop();
    }
    for (unsigned n=0;n<6;++n) {
        Host h;
        assert(h.start());
        h.tick();
        switch(n) {
        case 0:h.f.hw.inserted[2]|=8;break;
        case 1:h.f.hw.held=false;break;
        case 2:h.now+=500;break;
        case 3:h.f.hw.deviceStatus=0;h.now+=200;break;
        case 4:h.f.hw.hubStatus=2;h.now+=200;break;
        default:h.io.stop();break;
        }
        assert(!h.pump.poll(h.now+16) && h.pump.failure()!=Failure::None);
        h.pump.stop();
        assert(!h.io.online());
    }
}

static void mailboxTests() {
    PortalTest io;
    nxn::Route root{1,1,0,High,7,{{0x81,12,2},{}}};
    nxn::Route d{2,2,1,Low,4,{{0x82,10,8},{}}};
    assert(!io.publish(d) && io.publish(root) && !io.publish(root));
    auto dup=d;dup.address=7;assert(!io.publish(dup));
    dup=d;dup.in[0].packet=9;assert(!io.publish(dup));
    assert(io.publish(d) && !io.publish(d));
    nxn::Work held[32]{},a{},b{};
    assert(!io.post({2,0,8,{0x21,9,0x200,0,1}},a)); // payload, OUT
    assert(!io.post({2,0x02,8,{}},a) && !io.post({2,0,1,{0x80,6,0x100,0,2}},a));
    for (unsigned i=0;i<32;++i)
        assert(io.post(i==29?nxn::Request{1,0,18,{0x80,6,0x100,0,18}}:
                           nxn::Request{2,0x82,8,{}},held[i]));
    assert(io.count()==32 && !io.post({1,0x81,2,{}},b));
    assert(io.take(1,a) && a.ticket==held[0].ticket && io.finish(a,NR::Pending,nullptr,0));
    assert(io.take(1,b) && b.ticket==held[29].ticket && !io.take(1,a));
    uint8_t test[513]{1,2,3,4};
    assert(!io.finish(b,NR::Done,test,19) && !io.finish(b,NR::Done,nullptr,2));
    assert(!io.finish(b,NR::Gone,test,4) && io.finish(b,NR::Done,test,4));
    assert(io.take(2,a) && a.ticket==held[0].ticket && io.cancel(a));
    assert(!io.finish(a,NR::Done,test,4));
    nxn::Reply out{};
    assert(io.pop(a,out) && !io.pop(a,out));
    nxn::Work later{};
    assert(io.post({2,0x82,8,{}},later) && later.index==a.index && later.ticket>a.ticket);
    assert(!io.finish(a,NR::Done,test,4) && !io.cancel(a) && !io.pop(a,out));
    assert(io.remove(2) && !io.remove(2) && !io.remove(1));
    assert(!io.publish(d)); d.cookie=3;assert(io.publish(d));
    assert(!io.find(2) && io.find(3) && !io.post({2,0x82,8,{}},later));
    while (io.ready(a)) {
        assert(io.pop(a,out));
        if (a.ticket==b.ticket) assert(out.bytes==4 && out.data[3]==4 && out.status==NR::Done);
        else assert(!out.bytes && out.status==NR::Gone);
    }
    io.stop();
    assert(!io.publish(root) && !io.online() && !io.count());
}
static void framing() {
    nxn::Framing fmt{};
    auto ep=Endpoint{0,Mouse,0x82,8,10,sizeof Child::scroll};
    uint8_t ok[]{7,4,1,2,0};
    assert(fmt.parse(Child::scroll,sizeof Child::scroll,ep) && fmt.matches(ok,5));
    ok[0]=3;assert(!fmt.matches(ok,5));ok[0]=7;assert(!fmt.matches(ok,6));
    for (unsigned i=0;i<sizeof Child::scroll;++i) {
        ep.reportBytes=i;
        assert(!fmt.parse(Child::scroll,i,ep));
    }
    ep.reportBytes=sizeof Child::scroll;
    uint8_t body[sizeof Child::scroll]{};
    for (unsigned test=0;test<5;++test) {
        memcpy(body,Child::scroll,sizeof body);
        switch(test) {
        case 0:body[0]=0xfe;break;
        case 1:body[3]=6;break;
        case 2:body[7]=0;break;
        case 3:body[5]=3;break;
        default:ep.packet=4;break;
        }
        assert(!fmt.parse(body,sizeof body,ep));
    }
}
int main() {
    mailboxTests();framing();branchTests();receivers();indicators();outletTests();
    appleEnumeration(32);appleEnumeration(64);abandoned();blocked();
    physical(64); physical(32); statusErrors();
    return 0;
}
