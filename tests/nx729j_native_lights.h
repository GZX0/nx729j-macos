// SPDX-License-Identifier: BSD-2-Clause-Patent
// The OS may set the five standard keyboard indicators. Deny vendor
// reports, selector changes, oversized writes and unrelated outputs.
static void indicators() {
    for (unsigned j=0;j<12;++j) {
        Host h(j&1?32:64);
        assert(h.start());
        auto &x=h.f.hw;
        const bool withOut=j%4!=0,down=(j&2)!=0;
        const unsigned via=down?addBridge(h,3):1;
        const unsigned path=down?9:1;
        const unsigned type=j%3+1,dir=withOut?(j&1?15:1):0;
        x.attach(path,Keyboard,type);
        if (withOut) x.keyboardLights(path,dir);
        auto c=h.enumerate(via,path,type);
        auto *r=h.io.find(c);
        const unsigned id=r->slot;
        assert(!r->keyboard && r->indicator.ep==dir);
        nxn::Request ctrl{c,0,1,{0x21,9,0x200,0,1},1};
        nxn::Request irq{c,dir,1,{},0};
        nxn::Work a{},b{};
        assert(h.io.post(ctrl,a));h.tick();h.get(a,NR::Unsupported);
        if (!withOut) {irq.ep=1;assert(!h.io.post(irq,a));}
        h.choose(c);
        for (unsigned fault=0;fault<9;++fault) {
            auto bad=ctrl;
            if (fault==0) bad.setup.type=0x20;
            if (fault==1) bad.setup.index=1;
            if (fault==2) bad.setup.value=0x300;
            if (fault==3) bad.setup.value=0x201;
            if (fault==4) bad.setup.length=2;
            if (fault==5) bad.capacity=2;
            if (fault==6) bad.lights=32;
            if (fault==7) bad.ep=1;
            if (fault==8) bad.setup.command=11;
            assert(!h.io.post(bad,a));
        }
        for (unsigned i=0;i<256;++i) {
            ctrl.lights=irq.lights=uint8_t(i);
            assert(ctrl.valid(*r)==(i<32) && irq.valid(*r)==(withOut && i<32));
        }
        const auto &ep=h.state.nodes[id-2].dev.endpoints[0];
        assert(!h.f.tx.nativeIndicators(id,ep,dir,32));
        assert(!h.f.tx.nativeIndicators(id,ep,16,0));
        nxn::Work input=h.post(c,{},0x81,8);
        h.tick();
        for (unsigned i=0;i<94;++i) {
            ctrl.lights=uint8_t((i+3)&31);irq.lights=uint8_t(i&31);
            assert(h.io.post(ctrl,a));
            if (withOut) assert(h.io.post(irq,b));
            h.tick();
            assert(h.get(a).bytes==1 && x.controlLights==i+1);
            if (withOut) assert(h.get(b).bytes==1 && x.interruptLights==i+1);
            assert(x.lastMask==(withOut?irq.lights:ctrl.lights));
            assert(!x.data[Model::map(id)+0x1e00] && !x.data[Model::map(id)+0x1600]);
        }
        if (withOut) assert(x.slot[id].led.wraps==3);
        x.report(path,0x81,8,0,0,25);h.tick();
        assert(h.get(input).data[2]==25);
        h.stop();
    }
    for (unsigned issue=0;issue<4;++issue) {
        Host h;
        auto &x=h.f.hw;
        assert(h.start());
        x.attach(2,Keyboard,Low);x.keyboardLights(2);
        x.badLightLayout=issue==0;x.badOUT=issue==1;
        auto c=h.enumerate(1,2,Low);
        if (issue==1) {
            h.post(c,{0,9,1,0,0});
            assert(!h.pump.poll(h.now+4) && !x.interruptLights);
            continue;
        }
        h.choose(c);
        nxn::Work w{};
        assert(h.io.post({c,3,1,{},1},w));
        if (!issue) {
            h.tick();h.get(w,NR::Unsupported);assert(!x.interruptLights);
            h.ctrl(c,{0x21,11,0,0,0}); // actual boot protocol
            assert(h.io.post({c,3,1,{},1},w));
            h.tick();assert(h.get(w).bytes==1 && x.interruptLights==1);
            h.stop();
        } else {
            if (issue==2) {
                assert(h.io.cancel(w));
                h.get(w,NR::Cancel);h.tick();assert(!x.interruptLights);h.stop();
            } else {
                x.fault=Fault::OldInterrupt;
                assert(!h.pump.poll(h.now+4) && x.interruptLights==1);
                h.get(w,NR::Fault);
            }
        }
    }
}
