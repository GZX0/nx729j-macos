// SPDX-License-Identifier: BSD-2-Clause-Patent
// A powered USB-C display with two internal high-speed hubs. Exercise
// system requests through the real controller engine and DWC3 model.
#include "NxNativeBinding.h"
static unsigned addBridge(Host &h,unsigned ports,bool multi=false) {
    auto &x=h.f.hw;
    x.secondHub(2,ports,multi);
    auto c=h.enumerate(1,2,High);
    assert(h.io.find(c)->hub && !x.downSelected && !x.bridgeSlot);
    assert(h.ctrl(c,{0x80,8,0,0,1}).data[0]==0);
    h.ctrl(c,{0xa3,0,0,1,4},NR::Unsupported);
    h.ctrl(c,{0xa0,6,0x2900,0,64},NR::Unsupported);
    h.ctrl(c,{0,9,1,0,0},NR::Unsupported);
    h.ctrl(c,{0,9,4,0,0});
    const auto old=x.markedDown;
    assert(old && x.downSelected==4 && h.state.fork.enabled && h.state.totals.ports==2+ports);
    auto req=h.post(c,{0xa3,0,0,1,4});
    h.tick(8);nxn::Reply state{};assert(!h.io.pop(req,state));
    h.tick(2);assert(h.get(req).bytes==4);
    h.ctrl(c,{0,9,4,0,0});
    h.ctrl(c,{1,11,1,0,0},NR::Unsupported);
    h.ctrl(c,{1,11,0,0,0});
    assert(x.markedDown==old && h.ctrl(c,{0x80,8,0,0,1}).data[0]==4);
    auto b=h.ctrl(c,{0xa0,6,0x2900,0,64});
    assert(b.bytes==(ports>7?11u:9u) && b.data[1]==0x29 && b.data[2]==ports);
    h.ctrl(c,{0x23,3,8,1,0});
    h.ctrl(c,{0x23,1,8,1,0},NR::Unsupported);
    h.ctrl(c,{0xa3,0,0,uint16_t(ports+1),4},NR::Unsupported);
    return c;
}
static void tree(unsigned stride,unsigned count,unsigned mode) {
    Host h(stride);
    auto &x=h.f.hw;
    assert(h.start());
    auto a=h.plug(1,Keyboard,Low);
    h.choose(a);
    auto b=addBridge(h,count,mode&1);
    const auto branch=x.bridgeSlot;
    assert(branch==3 && x.markedDown==1 && h.pump.count()==1);
    x.keepBranchCursor=mode&2;
    x.lateBranch=mode&1;
    for (unsigned j=0;j<88;++j) {
        const auto w=h.post(b,{},0x83,2);
        const auto v=h.post(1,{},0x81,2);
        h.tick(1);
        assert(x.branchPending && x.statusPending);
        if (j&1) x.statusEvent(2);
        x.branchEvent(1u<<count,count>7?2:1);
        if (!(j&1)) x.statusEvent(2);
        h.tick(1);
        auto result=h.get(w);
        assert(result.bytes==(count>7?2u:1u));
        assert((unsigned(result.data[0])|unsigned(result.data[1])<<8)==(1u<<count));
        assert(h.get(v).data[0]==2);
    }
    assert(x.branchIn.wraps==2 && x.statusIn.wraps==2 && h.state.totals.bitmap==176);
    const auto far=8+count;
    x.attach(far,Mouse,Full);x.device[far].wheel();
    auto m=h.enumerate(b,far,Full);
    h.choose(m);
    x.attach(9,Keyboard,Low);
    auto k=h.enumerate(b,9,Low);
    h.choose(k);
    assert(h.pump.count()==3 && x.assigned==4 && h.state.allocated==4);
    assert(x.mem.get(Model::map(x.device[far].slot)+8)==(branch|(count<<8)));
    assert(x.mem.get(Model::map(x.device[9].slot)+8)==(branch|0x100));
    assert(h.io.find(k)->port==0x12 && h.io.find(m)->port==(2|(count<<4)));
    for (unsigned j=0;j<32;++j) {
        const auto key=h.post(k,{},0x81,8);
        const auto mouse=h.post(m,{},0x82,8);
        const auto primary=h.post(a,{},0x81,8);
        h.tick(2);
        x.report(9,0x81,8,0,0,5);x.report(far,0x82,5,7,2,1);x.report(1,0x81,8,0,0,10);
        h.tick(2);
        assert(h.get(key).data[2]==5 && h.get(mouse).data[0]==7 && h.get(primary).data[2]==10);
    }
    const auto held=h.post(k,{},0x81,8);
    const auto stale=h.post(m,{},0x82,8);
    const auto bitmap=h.post(b,{},0x83,2);
    h.tick();
    x.report(9,0x81,8,0,0,12);
    if (!(mode&2)) x.branchEvent(2,2,4);
    x.unplug(2);
    h.tick();
    h.get(held,NR::Gone);h.get(stale,NR::Gone);h.get(bitmap,NR::Gone);
    assert(!x.bridgeSlot && !h.io.find(b) && !h.io.find(m) && !h.io.find(k) && h.io.find(a));
    assert(h.pump.count()==1 && h.state.totals.lost==3 && h.state.allocated==1);
    assert(x.torn[0]>8 && x.torn[1]>8 && x.torn[2]==2 && !x.branchPending);
    assert(x.branchStops==unsigned(bool(mode&2)));
    h.ctrl(1,{0x23,1,16,2,0});
    // Same physical address and route, fresh device and TT generation.
    const auto fresh=addBridge(h,3);
    assert(fresh>k && x.bridgeSlot==branch);
    x.attach(9,Mouse,Full);x.device[9].wheel();
    const auto n=h.enumerate(fresh,9,Full);
    h.choose(n);
    const auto mm=h.post(n,{},0x82,8);
    h.tick();x.report(9,0x82,5,7,3,1);h.tick();
    assert(h.get(mm).data[1]==3);
    h.post(fresh,{},0x83,2);h.tick();
    h.stop();
    assert(!x.branchPending && !x.bridgeSlot && x.branchStops==1u+unsigned(bool(mode&2)));
}
static void branchRejects() {
    for (unsigned fault=0;fault<13;++fault) {
        Host h;
        auto &x=h.f.hw;
        assert(h.start());
        if (fault<8) {
            x.secondHub(2,12);
            switch (fault) {
            case 0:x.device[2].cfg[7]=0x80;break;
            case 1:x.device[2].cfg[8]=51;break;
            case 2:x.downSupply=0;break;
            case 3:x.downFlags=1;break;
            case 4:x.badTranslator=true;break;
            case 5:x.shortHub=true;break;
            case 6:x.downMa=101;break;
            case 7:x.device[2].cfg[21]=2;break;
            }
            auto b=h.enumerate(1,2,High,fault>=3 && fault<7);
            if (fault<3 || fault==7) {
                assert(!b && !x.parkedHubs && !x.markedDown && !x.downSelected);h.stop();
            } else {
                auto w=h.post(b,{0,9,4,0,0});
                assert(!h.pump.poll(h.now+4));
                h.get(w,NR::Fault);
            }
            continue;
        }
        const auto b=addBridge(h,3);
        auto w=h.post(b,{},0x83,2);
        h.tick();
        if (fault==8) x.branchEvent(0);
        if (fault==9) x.branchEvent(16);
        if (fault==10) {x.fault=Fault::OldInterrupt;x.branchEvent(4);}
        if (fault==11) x.mem.put(Model::map(x.bridgeSlot)+7*x.caps.stride+8,iova(parked)|1);
        if (fault==12) x.branchEvent(4,2,4); // no physical disconnect
        assert(!h.pump.poll(h.now+4));
        h.get(w,NR::Fault);
    }
}
static void branchBindings() {
    using namespace nx_usb::xhci::native;
    Mailbox io{};
    Binding b{};
    Route base{1,1,0,3,1,{{0x81,12,2},{}}};
    Route hub{2,2,2,3,7,{{0x83,12,2},{}},0,true};
    Route k{3,3,0x12,2,5,{{0x81,10,8},{}},2};
    Route out{};
    int p{},q{},r{},s{};
    assert(io.publish(base) && !io.publish(k) && io.publish(hub));
    for (unsigned i=0;i<8;++i) {
        auto x=k;
        if (!i) x.port=1;
        if (i==1) x.port=0x13;
        if (i==2) x.port=0x110;
        if (i==3) x.parent=1;
        if (i==4) x.hub=true;
        if (i==5) x.address=hub.address;
        if (i==6) x.parent=0;
        if (i==7) {x.port=1;x.parent=0;x.hub=true;x.speed=3;}
        assert(!io.publish(x));
    }
    assert(io.publish(k) && !io.remove(hub.cookie));
    assert(b.reserve(io,2,1,true,out) && b.bind(io,1,&p));
    assert(!b.reserve(io,0,0x12,false,out));
    assert(b.reserve(io,2,2,false,out) && b.bind(io,2,&q));
    assert(!b.reserve(io,0,1,false,out) && !b.reserve(io,0,Binding::Root|0x21000u|0x10000000u,false,out));
    assert(b.reserve(io,0,Binding::Root|0x21000u,false,out) && b.bind(io,3,&r));
    assert(b.open(io,&r,&s,3,0x81));
    Request req{};
    assert(b.resolve(io,&r,&s,req) && req.cookie==3 && req.ep==0x81);
    assert(b.disable(&q) && !b.resolve(io,&r,&s,req) && b.disable(&r));
    assert(io.remove(3) && io.remove(2));
    hub.cookie=4;k.cookie=5;
    assert(io.publish(hub) && !io.publish(k));
    k.parent=4;assert(io.publish(k));
    assert(b.reserve(io,2,2,false,out) && b.bind(io,4,&q));
    assert(b.reserve(io,0,0x12,false,out) && b.bind(io,5,&r));
    assert(!b.resolve(io,&r,&s,req) && b.open(io,&r,&s,5,0x81));
    assert(b.resolve(io,&r,&s,req) && req.cookie==5);
}
static void branchTests() {
    branchBindings();
    for (unsigned m=0;m<4;++m) {
        tree(32,m&1?15:3,m);
        tree(64,m&1?2:8,m);
    }
    branchRejects();
}
