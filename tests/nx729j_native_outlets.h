// SPDX-License-Identifier: BSD-2-Clause-Patent
static void outletTests() {
    const nxn::SetupPacket on{0x23,3,8,1,0},off{0x23,1,8,1,0};
    for (unsigned i=0;i<6;++i) {
        Host h(64,i!=0);
        auto &x=h.f.hw;
        assert(h.start());
        x.inserted[1]=0;
        if (i==1) h.state.hub.power=HubDetails::Control::Ganged;
        if (i==2) h.state.hub.protection=HubDetails::Control::Absent;
        if (i==3) h.state.hub.fixed=2;
        if (i==4) x.changes[1]=1;
        if (i==5) {
            x.inserted[1]=256;
            h.ctrl(1,on);
            x.inserted[1]=0;
        }
        h.ctrl(1,on,NR::Unsupported);
        h.ctrl(1,off,NR::Unsupported);
        h.ctrl(1,{0x23,3,8,0,0},NR::Unsupported);
        h.ctrl(1,{0x23,3,8,3,0},NR::Unsupported);
        assert(!h.pump.switchesIssued() && !x.enabledOutlets);
        h.stop();
    }
    for (unsigned stride=32;stride<=64;stride+=32) for (unsigned depth=0;depth<2;++depth) {
        Host h(stride,true);
        auto &x=h.f.hw;
        assert(h.start() && !h.pump.displayReady(12));
        const unsigned via=depth?addBridge(h,12,true):1u;
        const unsigned port=depth?7:1,index=depth?15:1;
        if (depth) {
            // In this fixture port 12 is permanently wired inside the hub.
            x.inserted[20]=0;
            h.ctrl(via,{0x23,3,8,12,0},NR::Unsupported);
        }
        const uint32_t bit=1u<<(depth?23:1);
        x.attach(index,Keyboard,Low);
        x.inserted[index]=x.changes[index]=0;
        auto w=h.post(via,{0x23,3,8,uint16_t(port),0});
        h.tick();
        assert(h.pump.switchesIssued()==bit && h.pump.switchesPending()==bit && x.enabledOutlets==bit);
        h.tick(40);
        h.tick(99);
        nxn::Reply b{};
        assert(!h.io.pop(w,b) && h.state.power.warming && !x.restoredOutlets);
        h.tick(1);
        assert(!h.state.power.warming && !h.get(w).bytes);
        h.ctrl(via,{0x23,3,8,uint16_t(port),0});
        h.ctrl(via,{0x23,1,8,uint16_t(port),0},NR::Unsupported);
        const auto kid=h.enumerate(via,index,Low);
        h.choose(kid);
        auto input=h.post(kid,{},0x81,8);
        h.tick();
        x.report(index,0x81,8,0,0,9);
        h.tick();
        assert(h.get(input).data[2]==9 && h.pump.count()==1 && h.pump.keyboardReports()==1);
        if (depth) h.ctrl(1,{0x23,1,1,2,0},NR::Unsupported);
        h.pump.stop();
        assert(!h.io.online() && !h.pump.count() && h.pump.failure()==Failure::None);
        assert(h.pump.switchesIssued()==bit && !h.pump.switchesPending());
        assert(x.restoredOutlets==bit && !x.inserted[index] && h.f.tx.finish());
    }
    for (unsigned i=0;i<4;++i) {
        Host h(64,true);
        auto &x=h.f.hw;
        assert(h.start());
        x.inserted[1]=x.inserted[2]=0;
        if (i==3) h.state.hub.powerGoodMs=510;
        auto w=h.post(1,on);
        h.tick();
        assert(x.enabledOutlets==2);
        if (i==1) assert(h.io.cancel(w));
        auto w2=h.post(1,{0x23,3,8,2,0});
        h.tick();h.tick(99);
        assert(x.enabledOutlets==2);
        if (i==3) {h.tick(400);assert(x.enabledOutlets==2);h.tick(10);assert(x.enabledOutlets==2);}
        h.tick(1);
        if (i!=1) h.get(w);
        h.tick();
        assert(x.enabledOutlets==6);
        if (i==2) {
            h.pump.stop();
            assert(h.pump.switchesPending()==6 && !x.restoredOutlets && h.pump.failure()!=Failure::None);
            continue;
        }
        h.tick();h.tick(100);
        if (i==3) h.tick(410);
        h.get(w2);
        h.pump.stop();
        assert(x.restoredOutlets==6 && !h.pump.switchesPending() && h.f.tx.finish());
    }
    for (unsigned i=0;i<10;++i) {
        Host h(64,true);
        auto &x=h.f.hw;
        assert(h.start());
        const auto via=i==7?addBridge(h,7):1u;
        const unsigned socket=i==7?15:1;
        const uint32_t bit=i==7?1u<<23:2u;
        x.inserted[socket]=0;
        if (i<3) x.latchFault=i+1;
        if (i==8) x.flipAfterStatus=socket;
        if (i==9) x.inserted[2]=8;
        auto w=h.post(via,i==7?nxn::SetupPacket{0x23,3,8,7,0}:on);
        if (i>=8) {
            assert(!h.pump.poll(++h.now) && !h.pump.switchesIssued() && !x.enabledOutlets);
            h.pump.stop();continue;
        }
        h.tick();
        assert(x.enabledOutlets==bit);
        if (i==1) assert(!h.pump.poll(++h.now));
        else {
            h.tick();
            if (i==3) x.held=false;
            if (i==4) x.deviceStatus=0;
            if (i==7) x.unplug(2);
            if (i==0 || i==3 || i==4 || i==7) assert(!h.pump.poll(h.now+=100));
            else {
                h.tick(100);
                h.get(w);
                if (i==5) x.changes[socket]=1;
                if (i==6) x.inserted[socket]=0;
            }
        }
        h.pump.stop();
        assert(h.pump.switchesPending()==bit && h.pump.failure()!=Failure::None);
        assert(x.restoredOutlets==(i==2?bit:0u));
    }
}
