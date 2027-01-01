// SPDX-License-Identifier: BSD-2-Clause-Patent
// Full-speed keyboard/mouse receiver. Real IAD offsets, skipped sibling
// interfaces, no renumbering of interfaces or host-visible descriptors.
static void receivers() {
    for (unsigned mode=0;mode<12;++mode) {
        Host h(mode&1?32:64);
        auto &x=h.f.hw;
        assert(h.start());
        const bool cascade=mode&2;
        const auto via=cascade?addBridge(h,2):1;
        const unsigned physical=cascade?10:1;
        x.attach(physical,Keyboard|Mouse,Full);
        auto &dev=x.device[physical];
        dev.initReceiver();dev.wheel();
        switch(mode) {
        case 4:dev.cfg[32+2]=0;break;    // broken IAD
        case 5:dev.cfg[32+3]=4;break;    // runs beyond bNumInterfaces
        case 6:dev.cfg[8]=51;break;      // downstream port reservation
        case 7:dev.cfg[21]=2;break;      // sibling bulk OUT
        case 8:dev.cfg[115-7+2]=0x81;break;
        case 9:dev.cfg[115-7-1]=3;break; // sibling over 512
        case 10:dev.cfg[65+7]=2;break;   // duplicate mouse
        case 11:dev.cfg[9+5]=8;break;    // storage sibling
        }
        const auto c=h.enumerate(via,physical,Full,mode<4);
        if (mode>=4) {
            assert(!c && !dev.slot && !dev.features && h.state.totals.isolates==1);
            h.stop();continue;
        }
        assert(c && !dev.features && !dev.reportReads);
        h.choose(c);
        assert(h.pump.count()==2 && dev.reportReads==2 && x.configs==1);
        auto *r=h.io.find(c);
        assert(r && r->in[0].ep==0x82 && r->in[1].ep==0x81);
        assert(!r->pipe(0x85) && !r->pipe(5) && !r->pipe(0x83));
        const auto cfg=h.ctrl(c,{0x80,6,0x200,0,255});
        assert(cfg.bytes==115 && !memcmp(cfg.data,dev.cfg,115));
        assert(h.ctrl(c,{0x81,6,0x2100,1,9}).data[7]==sizeof Child::scroll);
        assert(h.ctrl(c,{0x81,6,0x2100,2,9}).data[7]==63);
        assert(h.ctrl(c,{0x81,6,0x2200,1,512}).bytes==sizeof Child::scroll);
        assert(h.ctrl(c,{0x81,6,0x2200,2,512}).bytes==63);
        for (uint16_t i=0;i<=3;++i) {
            if (i==0 || i==3) {
                h.ctrl(c,{0x81,6,0x2100,i,9},NR::Unsupported);
                h.ctrl(c,{0x81,6,0x2200,i,512},NR::Unsupported);
                h.ctrl(c,{0x21,11,0,i,0},NR::Unsupported);
            }
            if (i!=2) h.ctrl(c,{0x21,10,0,i,0},NR::Unsupported);
            h.ctrl(c,{0x21,10,1,i,0},NR::Unsupported);
            h.ctrl(c,{0xa1,2,0,i,2},NR::Unsupported);
        }
        assert(!x.idleOps);
        h.ctrl(c,{0x21,10,0x2100,2,0});
        assert(h.ctrl(c,{0xa1,2,0,2,1}).data[0]==33);
        h.ctrl(c,{0x21,10,0,2,0});
        assert(x.idleOps==3 && !x.idleRates[dev.slot]);
        auto k=h.post(c,{},0x81,8),m=h.post(c,{},0x82,8);
        h.tick();x.report(physical,0x81,8,0,0,30);x.report(physical,0x82,5,7,1,2);h.tick();
        assert(h.get(k).data[2]==30 && h.get(m).data[0]==7);
        assert(h.pump.keyboardReports()==1 && h.pump.mouseReports()==1);
        h.stop();
    }
}
