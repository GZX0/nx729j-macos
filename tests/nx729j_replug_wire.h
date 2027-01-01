// SPDX-License-Identifier: BSD-2-Clause-Patent
// The same Machine, Apps SMMU, USB aperture, PHY and live HID event rings
// span multiple cable insertions. Only successful HCRST swaps the model.
static bool rpText(const char *s) {
    char out[256]{};
    const int n=nx_replug_text(out,sizeof out);
    assert(n>0 && unsigned(n)==strlen(out) && unsigned(n)<sizeof out);
    return strstr(out,s);
}
static void testReplug(const char *name) {
    replay=name;
    assert(nx_replug_check_submit(2)==-EINVAL && nx_replug_submit(3)==-EALREADY &&
           !nx_replug_text(nullptr,0) && rpText("replug=none"));
    generation=10;
    if (rp("-quiet") || rp("-screen")) {
        screenMode=idleDock=screenFixture=true;
        hpd=rp("-screen");
        negotiated=0x406b0000;bytes[1][0xa]=0x19;
        if (!hpd) epoch=4150000;
        rpExpected=hpd?4:3;
    } else if (rp("-otg")) {
        negotiated=0x403d0000; bytes[1][6]=0; bytes[1][8]=8;
        bytes[1][0xa]=0xb9; bytes[1][0xb]=0xc9;
        rpExpected=2;
    } else rpExpected=1;
    if (rp("-flipped")) {bytes[1][0xb]=0xab;word(0xf10b004)=1;}
    if (rp("-cold")) {
        word(0x139068)=0x80000000;word(0x13906c)=2;word(0xa6f8808)=13;
    }
    auto next=[](){
        ++generation; ++pairId;
        epoch+=elapsed/1000+30;elapsed=0;
    };
    const unsigned stride=rp("-small")?32:64;
    struct Fixture final : monitor::InputHub {
        static void *operator new(size_t,void *p) noexcept {return p;}
        Fixture(unsigned n,unsigned g):InputHub(n,monitor::upstream::Defect::None,g) {}
    };
    alignas(Fixture) static uint8_t banks[3][sizeof(Fixture)];
    auto &a=*new(banks[0]) Fixture(stride,11);
    auto &b=*new(banks[1]) Fixture(stride,13);
    auto &c=*new(banks[2]) Fixture(stride,15);
    dockFixture=true;
    inputHub=&a;
    memcpy(regions[9],a.regs,sizeof a.regs);
    passive=true;
    assert(!(hpd?nx_screen_check_submit(generation):screenFixture?nx_dpair_check_submit(generation):
             nx_host_audit_submit(generation)));run();
    assert(auditResult(hpd?"audit=checked":screenFixture?"audit=dpair":"audit=pass"));
    next();
    passive=false;
    const bool system=rp("-native");
    if (system) {
        const bool powered=rp("-outlets");
        auto submit=powered?nx_native_outlet_submit:nx_native_submit;
        assert(submit(generation)==-EAGAIN && !pending && !M::writes);
        rpArmed=generation;
        if (rp("-otg")) {
            assert(submit(generation)==-EAGAIN && !pending && !M::writes);
            return;
        }
        Fixture *collection[]{&a,&b,&c};
        for (auto *item:collection) {
            item->children.nativeMode();
            item->children.boardNative=true;
            if (rp("-keys")) {
                item->children.attach(1,nx_usb::xhci::hid::Keyboard,nx_usb::xhci::hid::Low);
                item->children.attach(2,nx_usb::xhci::hid::Mouse,nx_usb::xhci::hid::Full);
                item->children.device[2].wheel();
            }
        }
        if (powered) {
            a.children.device[1]={};
            a.children.inserted[1]=a.children.changes[1]=0;
        }
        rpLost=rp("-drop");
        assert(!submit(generation) && pending && !natMock::opened);
        assert(submit(generation)<0);
        run();
        assert(natMock::opened==1 && natMock::ended==1);
        if (rp("-keys")) assert(natMock::client.keys==1 && natMock::client.motion==1);
        else assert(natMock::totals.control==(powered?2u:1u));
        assert(a.children.enabledOutlets==(powered?2u:0u));
        assert(a.children.restoredOutlets==(powered && !rpLost?2u:0u));
        char diag[448]{};
        assert(nx_hid_diag_text(diag,sizeof diag)>8);
        if (powered) assert(strstr(diag,rpLost?"switched=00000002 unconfirmed=00000002":
                                               "switched=00000002 unconfirmed=00000000"));
        else assert(!strstr(diag,"switched="));
        assert(ended==1 && cleanEnd==!rpLost && !a.running && a.handoff && a.children.indications==1);
        assert(!attachedHid && !detachedHid && !revoked && !M::frees && M::writes==16);
        assert(reports(rpLost?"host=stopped":"host=hub") && submit(generation)<0 && !pending);
        if (powered) {assert(rpText("replug=none") && rpText("eligible=0"));return;}
        assert(rpText("native=1"));
        natMock::blocked=true;
        assert(rpText("eligible=0") && nx_replug_check_submit(generation+1)==-EAGAIN && !pending);
        natMock::blocked=false;
    } else {
        rpLost=rp("-drop");
        if (rpLost) rpArmed=generation;
        assert(!(hpd?nx_screen_hid_submit(generation):screenFixture?nx_dpair_submit(generation):
                 nx_hid_submit(generation)));run();
        assert(!!ended==rpLost && !cleanEnd && a.handoff && attachedHid==2 && detachedHid==2);
        assert(rpText("native=0"));
    }
    assert(M::writes==16 && M::maps==1 && !M::frees && writes==2 && !a.running);
    assert(reports(rpLost?"host=stopped":"host=hub"));
    assert(rpText("eligible=1") && rpText("base=11") && rpText("count=0"));
    assert(rpText(rpLost?"replug=disconnected":"replug=parked"));
    assert(nx_host_rearm(generation)==-EALREADY);
    assert(nx_replug_submit(generation)==-EALREADY);
    const unsigned oldMaps=mapped,oldClosed=closed;
    if (rpLost) {
        if (!rp("-missing")) ++rpChanges;
        if (!rp("-csc")) word(bases[9]+a.selected)|=1u<<17;
        assert(!cleanEnd);
        rpLost=false;
        bytes[1][0xb]|=2;word(0xf10b004)=1;
    }
    auto probe=[&](monitor::InputHub &bus) {
        next();
        passive=true;
        const unsigned old=a.nwrite;
        assert(nx_replug_submit(generation)==-EAGAIN && !pending);
        createFails=true;
        assert(nx_replug_check_submit(generation)==-ENOMEM && !pending);
        createFails=false;
        if (rp("-deny")) highVoltage=true;
        if (highVoltage) {
            assert(nx_replug_check_submit(generation)==-EAGAIN && !pending);
            highVoltage=false;
        }
        if (rp("-core")) word(0xa60c118)^=1;
        if (rp("-oc")) word(bases[9]+a.selected)|=8;
        if (rp("-regs")) word(bases[9]+a.op+0x30)^=64;
        if (rp("-heat")) thermalResult=1;
        if (rp("-smmu")) M::reg(0x804)^=1;
        if (rp("-clash")) nx_acm_status[0]=1;
        const auto resets=rpResets;
        assert(!nx_replug_check_submit(generation) && rpText("replug=checking"));
        assert(nx_replug_check_submit(generation)<0 && nx_host_submit(generation)<0 && pending);
        run();
        assert(!M::locked && M::maps==1 && writes==2 && M::writes==16 && !M::frees &&
               old==a.nwrite && resets==rpResets && mapped==oldMaps && oldClosed==closed);
        if (rp("-core") || rp("-regs") || rp("-heat") || rp("-smmu") || rp("-clash") ||
            rp("-oc") || rp("-deny") || rp("-csc") || rp("-missing")) {
            assert(rpText("replug=rejected") || rpText("replug=retained"));
            next(); assert(nx_replug_submit(generation)<0 && !pending);
            return false;
        }
        assert(rpText("replug=checked") && rpText("stage=5 ") && rpText("attempts=0"));
        assert(nx_replug_submit(generation)==-EALREADY && !pending);
        next();
        passive=false;
        afterReset=&bus;
        watchKeys=watchMouse=ended=watch=0;
        if (rp("-drain")) {
            natMock::blocked=true;
            assert(system && nx_replug_submit(generation)==-EAGAIN && !pending && !rpResets);
            return false;
        }
        if (rp("-seq")) {
            ++pairId;
            assert(nx_replug_submit(generation)==-EAGAIN && !pending);
            return false;
        }
        if (rp("-expire")) epoch+=30000;
        if (rp("-clock")) word(0x139068)=0x80000000;
        if (rp("-route")) word(0xa6f8808)=4;
        if (rp("-context")) word(bases[9]+a.ir+24)^=16;
        if (rp("-flip") && !rp("-flipped")) {word(0xf10b004)=1;bytes[1][0xb]=0xab;}
        if (rp("-event")) ++rpChanges;
        if (rp("-pd")) changeContract=true;
        createFails=true;
        assert(nx_replug_submit(generation)==-ENOMEM && !pending && rpText("replug=checked"));
        createFails=false;
        assert(!nx_replug_submit(generation) && rpText("replug=starting"));
        assert(nx_replug_submit(generation)<0 && nx_host_rearm(generation)<0 &&
               nx_host_audit_submit(generation)<0);
        run();
        assert(!M::locked && M::writes==16 && writes==2 && M::maps==1 && !M::frees &&
               mapped==oldMaps && closed==oldClosed && !bus.running);
        if (rp("-expire") || rp("-clock") || rp("-event") || rp("-route") || rp("-context") ||
            (!rp("-flipped") && rp("-flip")) || rp("-pd")) {
            assert(rpText("replug=rejected") && rpText("attempts=0") && rpResets==resets && !watch);
            return false;
        }
        assert(rpResets==resets+1 && rpText("attempts=1"));
        if (rp("-timeout") || rp("-stale") || rp("-owner") || rp("-late") || rp("-lost")) {
            assert(rpText("replug=retained") && rpText("eligible=0") && reports("host=retained") &&
                   !watch && !bus.bells && !bus.nwrite);
            next();assert(nx_replug_check_submit(generation)<0 && !pending);
            return false;
        }
        assert(rpText("replug=parked") && rpText("stage=9 ") && rpText("eligible=1"));
        if (system) {
            assert(ended && cleanEnd && !rpArmed && watch==generation && bus.handoff && bus.resets==1);
            assert(!attachedHid && !detachedHid && !revoked && natMock::ended && natMock::reopens==rpResets);
            assert(rpText("native=1") && reports("host=hub") && reports("mbps=480"));
            if (rp("-keys")) {
                assert(natMock::client.keys==1 && natMock::client.motion==1 && inputsSent==(rpResets+1)*2);
                assert(reports("inputs=2 input_err=0 unresolved=0 kbd_reports=1 mouse_reports=1"));
            } else assert(natMock::totals.control==1);
            return true;
        }
        assert(ended && cleanEnd && !rpArmed && watch==generation && bus.disabled && bus.handoff &&
               bus.resets==1 && bus.order.completed && attachedHid==detachedHid &&
               attachedHid==2*(rpResets+1) && revoked==rpResets+1 && renewals>=2*rpResets);
        assert(reports("host=hub") && reports("mbps=480") && reports("inputs=2 input_err=0 unresolved=0"));
        assert(nx_host_submit(generation)==-EALREADY && nx_host_rearm(generation)==-EALREADY);
        return true;
    };
    if (!probe(b)) return;
    assert(rpText("base=13") && rpText("count=1"));
    if (rp("-long")) assert(probe(c) && rpText("base=15") && rpText("count=2"));
}
