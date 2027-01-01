// SPDX-License-Identifier: BSD-2-Clause-Patent
// Whole DWC3 lease, descriptor handoff and native traffic. No on-device
// boot-HID object may be created in parallel with the native consumer.
struct NativeHandset : Handset {
    native::Service nativeBus{};
    native::Mailbox broker{};
    native::Counts latest{};
    unsigned closed=0,step=0,child=0;
    native::Work waiting{};
    bool screen,quiet,nested;
    unsigned parent=1;
    explicit NativeHandset(unsigned flip,unsigned mode,bool cascade=false)
        :Handset(false,flip,mode!=0,mode!=0),screen(mode==1),quiet(mode==2),nested(cascade) {
        if (quiet) {
            before.alt.received=before.port.sampled-30000;
            before.alt.hpd=0;
            after=before;
            varySinkSm=true;
        }
        children.nativeMode();
        children.boardNative=true;
        if (nested) children.secondHub(2,12,true);
        children.attach(nested?20:2,hid::Keyboard,hid::Low);
        children.device[nested?20:2].packet(0x81,8,0,0,5);
        nativeBus.portal={this,
            [](void *p,const native::Route &r) { return ref(p).broker.publish(r); },
            [](void *p,uint64_t c) {return ref(p).broker.remove(c);},
            [](void *p){return ref(p).broker.online();},
            [](void *p,uint64_t t,native::Work &w){return ref(p).broker.take(t,w);},
            [](void *p,const native::Work &w,native::Result r,const uint8_t *b,unsigned n) {
                return ref(p).broker.finish(w,r,b,n);
            },
            [](void *p){++ref(p).closed;ref(p).broker.stop();},
            [](void *p,const native::Counts &c){ref(p).latest=c;}
        };
        duration=1800;
    }
    static NativeHandset &ref(void *p) {return *static_cast<NativeHandset *>(p);}
    void send(unsigned cookie,native::SetupPacket q,unsigned ep=0) {
        assert(broker.post({cookie,ep,ep?8u:unsigned(q.length),q},waiting));
    }
    int stepRequest(unsigned count,unsigned keys,unsigned mouse) {
        assert(!locked && handoff && running && !mouse && reports.empty() && liveObjects==1);
        ++heartbeatCount;
        if (!broker.online()) {assert(!step && !count && !keys);return 1;}
        if (failAt==900 && elapsed/1000>=failAt) children.deviceStatus=0;
        else if (failAt && elapsed/1000>=failAt) return -1;
        native::Reply b{};
        if (waiting.ticket) {
            if (!broker.pop(waiting,b)) return 1;
            assert(b.status==native::Result::Done);
            waiting={};
        }
        if (nested && step>=9 && step<=17) {
            switch (step++) {
            case 9: assert(broker.at(1) && broker.at(1)->hub && broker.at(1)->port==2);
                    parent=unsigned(broker.at(1)->cookie);
                    send(parent,{0x80,6,0x200,0,64});break;
            case 10:assert(b.bytes==41 && b.data[5]==4);send(parent,{0,9,4,0,0});break;
            case 11:send(parent,{0xa0,6,0x2900,0,64});break;
            case 12:assert(b.bytes==11 && b.data[2]==12);send(parent,{0xa3,0,0,12,4});break;
            case 13:assert(b.bytes==4 && b.data[2]==1);send(parent,{0x23,1,16,12,0});break;
            case 14:send(parent,{0x23,3,4,12,0});break;
            case 15:send(parent,{0xa3,0,0,12,4});break;
            case 16:assert(b.bytes==4 && b.data[2]==16);send(parent,{0x23,1,20,12,0});break;
            case 17:assert(broker.post({parent,0x83,2,{}},waiting));waiting={};break;
            }
            return 1;
        }
        const auto *leaf=broker.at(nested?2:1);
        const auto which=step++;
        switch(nested && which>=18?which-9:which) {
        case 0: send(1,{0x80,6,0x100,0,18});break;
        case 1: assert(b.bytes==18 && b.data[8]==0x42);send(1,{0x80,6,0x200,0,64});break;
        case 2: assert(b.bytes==25 && b.data[5]==3);send(1,{0,9,3,0,0});break;
        case 3: send(1,{0xa0,6,0x2900,0,64});break;
        case 4: assert(b.bytes==9 && b.data[2]==2);send(1,{0xa3,0,0,2,4});break;
        case 5: assert(b.bytes==4 && b.data[2]==1);send(1,{0x23,1,16,2,0});break;
        case 6: send(1,{0x23,3,4,2,0});break;
        case 7: send(1,{0xa3,0,0,2,4});break;
        case 8: assert(b.bytes==4 && b.data[2]==16);send(1,{0x23,1,20,2,0});break;
        case 9: assert(leaf && leaf->port==(nested?0xc2u:2u) && leaf->appleSpeed()==0 &&
                       leaf->parent==(nested?parent:0u) && (!nested || children.branchPending));
                child=unsigned(leaf->cookie);send(child,{0x80,6,0x100,0,18});break;
        case 10:assert(b.bytes==18 && b.data[8]==1);send(child,{0,9,1,0,0});break;
        case 11:send(child,{0x81,6,0x2200,0,63});break;
        case 12:assert(b.bytes==63 && b.data[3]==6);send(child,{},0x81);break;
        case 13:assert(count==1 && keys==1 && b.bytes==8 && b.data[2]==5);
                assert(broker.post({1,0x81,2,{}},waiting));waiting={};break;
        default:assert(count==1 && keys==1 && children.statusPending);
                if (elapsed/1000>=duration) return 2;
                break;
        }
        return 1;
    }
    void check(unsigned fault) {
        reports.clear();
        Worker worker{*this};
        worker.baseMs=clockBase;
        worker.longRun=true;
        BoardHost board(*this,static_cast<WireIo &>(*this),stream,{1,2},window,cfg,Link::Usb2,Wiring::UtmiOnly);
        assert(!board.onNative(nativeBus));
        board.onInput([](NativeHandset &h,unsigned n,unsigned k,unsigned m){return h.stepRequest(n,k,m);});
        if (fault==1) failAt=1100;
        if (fault==2) revoke=clockBase+1000;
        if (fault==3) failAt=900;
        if (fault==4) children.noStop=true;
        assert(board.onNative(nativeBus) && !board.onNative(nativeBus));
        assert(board.run().result==Result::Refused && !nwrite);
        if (fault==5) board.externalOutlets();
        auto r=fault==6?board.runHid(worker,true):quiet?board.runDataHid(worker):
            screen?board.runScreenHid(worker):board.runHid(worker,false);
        assert(!running && reports.empty() && liveObjects==1 && !broker.online() && !children.enabledOutlets);
        if (fault>=5) { assert(!r.touched && !nwrite && !closed);return; }
        assert(r.touched && r.halted && r.inputs==1 && closed==1 && latest.keys==1 &&
               !latest.mouse && latest.selected==1 && r.keyboardReports==1 && !r.mouseReports);
        if (fault>=1 && fault<=4) {
            assert(!r.linkMbps && !disabled && r.result!=Result::Hub && r.configurationUnresolved);
        } else {
            assert(r.result==Result::Hub && r.linkMbps==480 && disabled && !r.configurationUnresolved &&
                   releases==1 && elapsed>=duration*1000 && heartbeatCount>300 && !children.statusPending);
            if (nested) assert(latest.ports==14 && latest.address==2 && !children.bridgeSlot &&
                               !children.branchPending && children.branchStops==1 &&
                               children.torn[0]==20 && children.torn[1]==2);
            order.finish(children.consumed);
        }
    }
};
static void nativeBoard() {
    for (unsigned f=0;f<7;++f) for (unsigned mode=0;mode<3;++mode)
        for (unsigned rev=0;rev<2;++rev) {
            NativeHandset(rev,mode).check(f);
            NativeHandset(rev,mode,true).check(f);
        }
}
