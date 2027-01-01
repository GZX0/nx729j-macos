// SPDX-License-Identifier: BSD-2-Clause-Patent
// All endpoints and time are simulated. Only the worker can touch the
// GLINK pair. Requests and status reads must never transmit on their own.
#define NX729J_ADSP 1
static bool staged;
static bool nxStagedBoot() { return staged; }
#include "StagedFixture.inc"

namespace {
namespace bridge {
constexpr unsigned kReady=2, kFatal=1;
constexpr int StReady=11, StGlink=12;
int native_adsp_stats[16];
unsigned gSlave, opens, pass, testCase, adsp;
bool awake, touch, blocked;
bool nxAuditAwake() {return awake;}
bool nx_touch_supply_ready() {return touch;}
bool nxBlocked() {return blocked;}
void nxStagedResult(bool success) {adsp=success ? 3 : 4;}
void fail(int step, int error) {native_adsp_stats[0]=-step; native_adsp_stats[1]=error;}
void serviceSmp2p() {if (testCase==2) nxSmp2pPaused=true;}
unsigned waitEvents(unsigned);
void service(unsigned);
bool startGlink() {
    assert(!guard.held && !opens && !gGlinkStarted);
    ++opens;
    if (testCase==3) return false;
    nxBatteryLock=&guard;
    gGlinkStarted=true;
    return true;
}

#define gNxBattery (fixture->live)
#define gGlink (fixture->apps)
#include "../package/NxStagedLink.inc"
#undef gGlink
#undef gNxBattery

void reset(Integration &s) {
    fixture=&s;
    staged=true;
    mode=3;
    awake=touch=true;
    blocked=nxSmp2pPaused=gGlinkStarted=false;
    gSlave=kReady;
    native_adsp_stats[0]=StReady;
    adsp=2;
    nxBatteryLock=nullptr;
    nxBatteryReading={};
    nxPortView={}; nxInputView={}; nxPowerView={}; nxCycles={}; nxSensorsView={};
    nxPanView={}; nxTrialView={}; nxDomainView={}; nxDomainPending=0;
    nxPortDiagnostic=nxPortPending=nxInputPending=nxSensorsPending=nxPanPending=false;
    nxPortUnsent=false;
    nxHidWatch={}; nxHidQueued=false;
    nxPanPairs={}; nxPanRefresh=0;
    nxTrialPending=nxPowerPending=nxExpectedPort=0;
    opens=pass=wakes=nxGlinkState=nxUcsiState=0;
    nxPortRequestedAt=nxPortVerifiedAt=0;
    assert(!nx_host_audit_input(1) && !guard.held && !s.connectorPackets);
}

static void pump(Integration &s) {
    s.pump();
    nxBatteryReading=Reading::capture(s.live.report);
    nxPortService();
    s.pump();
    nxStagedProgress(tick);
}

unsigned waitEvents(unsigned ms) {
    assert(ms && !guard.held && ++pass<=6 && adsp==3);
    if (pass<3) {
        assert(nx_glink_start(0)==1 && !nx_ucsi_start(0) && !opens && !wakes);
        assert(nx_ucsi_start(1)==-EAGAIN);
        if (pass==2) {
            assert(!nx_glink_start(1) && wakes==1 && !opens);
            assert(nx_glink_start(0)==2 && nx_glink_start(1)==-EALREADY);
        }
        return pass==1 ? 2 : kEvSend;
    }
    assert(opens==1 && gGlinkStarted && !fixture->connectorPackets);
    if (pass==3) {
        assert(nx_glink_start(0)==2 && !nx_ucsi_start(0));
        if (testCase==4) tick+=40000;
        else if (testCase==5) fixture->apps.broken=1;
        else {fixture->notify(initialUp); fixture->complete();}
    } else {
        assert(nx_glink_start(0)==3 && nx_ucsi_start(0)==1);
        gSlave=kFatal;
    }
    return kEvSend;
}
void service(unsigned) {
    if (pass==2 && testCase==1) gSlave=0;
    if (opens && !fixture->apps.broken && testCase!=4 && gSlave==kReady) pump(*fixture);
}
static void boundaries() {
    for (testCase=0;testCase<7;++testCase) {
        Integration s(2);
        reset(s);
        assert(!nx_glink_start(0) && !nx_ucsi_start(0));
        assert(nx_glink_start(1)==-EAGAIN && nx_ucsi_start(1)==-EAGAIN);
        if (testCase==6) blocked=true;
        nxStagedWorker();
        assert(opens==unsigned(testCase==0 || (testCase>=3 && testCase<6)));
        nxStagedAbort();
        assert(adsp==4 && nx_glink_start(0)==4 && nx_ucsi_start(0)==4);
        assert(nx_glink_start(1)<0 && nx_ucsi_start(1)<0 && !s.connectorPackets);
    }
}

// Interpose between the real dequeue and staged worker. No field by itself
// (including an unchanged generation) proves it is safe to accept a new read.
static void missedWindowFaults() {
    for (unsigned fault=0;fault<18;++fault) {
        Integration s(2);
        reset(s);
        nxGlinkState=NxActive;
        nxBatteryLock=&guard;
        s.notify(initialUp);
        s.complete();
        pump(s);
        assert(!nx_ucsi_start(1) && nxPortPending && !s.connectorPackets);
        tick+=1000;
        if (fault==15) nxPortView.error=nx_ucsi::Query::Protocol;
        if (fault==16) nxBatteryReading.phase=nx_battery::Sample::Stopped;
        nxPortService();
        assert(!nxPortPending && !s.connectorPackets);
        assert(nxPortUnsent==(fault!=15 && fault!=16));
        switch(fault) {
            case 0: ++nxPortView.generation; break;
            case 1: nxPortView.error=nx_ucsi::Query::Timeout; break;
            case 2: nxSmp2pPaused=true; break;
            case 3: gSlave=kReady|kFatal; break;
            case 4: s.apps.version_agreed=0; break;
            case 5: s.apps.broken=1; break;
            case 6: nxGlinkState=NxFailed; break;
            case 7: awake=false; break;
            case 8: touch=false; break;
            case 9: blocked=true; break;
            case 10: nxPanView.waiting=true; break;
            case 11: nxPortRequestedAt=tick+1; break;
            case 12: tick+=Sample::refreshMs; break;
            case 13: nxBatteryInterrupted(); break;
            case 14: nxStagedAbort(); break;
            case 17: nxExpectedPort=0; break;
        }
        nxStagedProgress(tick);
        assert(nx_ucsi_start(0)==4 && nx_ucsi_start(1)<0 && !nxPortUnsent);
        assert(!s.connectorPackets && !nxPortPending && !s.powerReads && !s.enables);
    }
}

static void stagedCycles() {
    for (unsigned fault=0;fault<8;++fault) {
        Integration s(2);
        reset(s);
        nxGlinkState=NxActive;
        nxBatteryLock=&guard;
        s.notify(initialUp); s.complete(); pump(s);
        assert(!nx_battery_cycle_start() && !s.powerReads && s.gets==6);
        assert(nx_battery_cycle_start()==-EBUSY && nx_ucsi_start(5)<0);
        pump(s);
        assert(s.powerReads==1 && s.powerOp==0x30 && s.powerId==15);
        if (fault==1) tick+=4000;
        else s.property(15,fault==2?0: fault==3?65535: fault==4?-1:776,false);
        pump(s);
        const int expected=fault==2?0: fault>=1 && fault<=4 ? -1:776;
        assert(nxBatteryReading.cycles==expected && nx_battery_cycle_start()<0);
        assert(!s.connectorPackets && s.gets==6);
        if (fault==5) {
            nxBatteryInterrupted();
            assert(nxCycles.value<0 && nxBatteryReading.cycles<0);
            continue;
        }
        if (fault==6 || fault==7) {
            assert(!nx_power_sensor_submit(fault==6 ? 7 : 2)); pump(s);
            s.property(15,1,fault==6); pump(s);
            assert(nxBatteryReading.cycles==776);
        }
        tick=Sample::refreshMs; pump(s);
        assert(s.gets==7);
        s.complete(); pump(s);
        assert(s.gets==12 && s.powerReads==1+unsigned(fault>=6) &&
               nxBatteryReading.cycles==expected && nxBatteryReading.publishable());
    }
}
static void stagedPmic() {
    for (unsigned fault=0; fault<11; ++fault) {
        Integration s(2);
        reset(s);
        nxGlinkState=NxActive;
        nxBatteryLock=&guard;
        s.notify(initialUp);
        s.complete();
        assert(nx_usb_input_submit()<0 && nx_power_sensor_submit(1)<0);
        pump(s);
        assert(!s.inputs && !s.powerReads && !s.connectorPackets && s.gets==6);
        assert(nx_power_sensor_submit(0)==-EINVAL && nx_power_sensor_submit(9)==-EINVAL);
        assert(nx_sensors_submit()==-ENOTSUP && nx_pan_submit()==-ENOTSUP &&
               nx_ucsi_submit()==-ENOTSUP && nx_trial_submit(1)==-ENOTSUP);
        if (fault) {
            const bool current=fault%2;
            assert(!(current ? nx_usb_input_submit() : nx_power_sensor_submit(8)));
            assert(nx_ucsi_start(5)<0 && nx_ucsi_start(1)<0);
            switch(fault) {
                case 1: tick+=1000; break;
                case 2: nxStagedAbort(); break;
                case 3: nxGlinkState=NxFailed; break;
                case 4: nxUcsiState=NxFailed; break;
                case 5: nxSmp2pPaused=true; break;
                case 6: gSlave=kFatal; break;
                case 7: nxPortView.error=nx_ucsi::Query::Timeout; break;
                case 8: awake=false; break;
                case 9: nxBatteryInterrupted(); break;
                case 10: nxPortDiagnostic=true; break;
            }
            nxPortService(); s.pump();
            assert(!nxInputPending && !nxPowerPending && !s.inputs && !s.powerReads &&
                   !s.connectorPackets && !s.enables && !s.sensorsOpened);
            continue;
        }
        assert(!nx_usb_input_submit() && !s.inputs && nx_power_sensor_submit(8)==-EBUSY);
        nxStagedProgress(tick);
        assert(nx_ucsi_start(0)==NxWaiting);
        pump(s);
        assert(s.inputs==1 && s.lastInput==1 && nx_ucsi_start(5)<0);
        s.property(1,4900000,true); pump(s);
        assert(s.inputs==2 && s.lastInput==3 && nx_ucsi_start(1)<0);
        s.property(3,1250000,true); pump(s);
        assert(nxInputView.fresh(tick) && nxInputView.uv==4900000 && nxInputView.ua==1250000);
        assert(nx_ucsi_start(0)==NxAvailable && !nx_power_sensor_submit(8) && !s.powerReads);
        assert(nx_usb_input_submit()==-EBUSY && nx_ucsi_start(5)<0);
        pump(s);
        assert(s.powerReads==1 && s.powerOp==0x32 && s.powerId==11 && nx_ucsi_start(5)<0);
        s.property(11,3,true); pump(s);
        assert(nxPowerView.fresh(tick) && nxPowerView.raw==3 && !s.connectorPackets);
        assert(!nx_ucsi_start(5) && nx_usb_input_submit()<0 && nx_power_sensor_submit(7)<0);
        pump(s);
        assert(s.connectorPackets==1 && nx_usb_input_submit()<0);
        tick+=nx_ucsi::Query::budgetMs;
        pump(s);
        assert(nx_ucsi_start(0)==NxFailed && nx_usb_input_submit()<0 && nx_power_sensor_submit(1)<0);
        char report[256];
        assert(nxPortWindow(tick)>0);
        assert(nx_power_sensor_text(report,sizeof report)>0 && strstr(report," window_ms=0"));
        assert(nx_usb_input_text(report,sizeof report)>0 && strstr(report," window_ms=0"));
        assert(s.inputs==2 && s.powerReads==1 && s.connectorPackets==1 && !s.sensorsOpened && !s.enables);
    }
}

// Exercise a direct PC followed by a powered dock, without creating a
// second PMIC owner. A passive indication cannot be turned into a role.
// The scripted PPM advertises the NX729J's single physical receptacle.
// Use actual transport packets through GLINK, including the two distinct
// ACK commands. None of the new status reads may enqueue a request.
// Complete the real staged UCSI registration first. The PDR service
// exists even without SSC. Exercise the same worker queue as a sysctl.
static void stagedDomains(Integration &s,unsigned fault) {
    using namespace fake_ssc;
    gGlinkStarted=true;
    s.host.remote_node=2;
    SensorWire wire(s);
    tick+=Sample::refreshMs; pump(s); s.complete(); pump(s);
    auto check=[&](const char *expected) {
        char line[256]{};
        const auto sent=wire.pdrQueries;
        int n=nx_domains_text(line,sizeof line);
        assert(n>0 && int(strlen(line))==n && strstr(line,expected) && !guard.held);
        assert(nx_domains_text(line,n)<0 && !line[0] && !nx_domains_text(nullptr,0));
        assert(wire.pdrQueries==sent && !s.inputs && !s.powerReads);
    };
    auto edge=[&]() {
        const uint8_t usb[32]={0x0c,0x80,0,0,2,0,0,0,0x16,0,0,0,0,1,1};
        assert(!qcom_glink_send(&s.remote,s.pmic,usb,sizeof usb));
        pump(s);
        assert(nxPanView.waiting && s.acks==1);
    };
    check("pdr=1 sensor=idle audio=idle error=0/0 closed=0/0 window_ms=5000");
    assert(nx_domain_submit(3)==-EINVAL && nx_domain_submit(0)==-EINVAL);
    if (fault>=19) {
        // Never invent an SSC endpoint. Its announcement, domain registration,
        // metadata, enable and disable all travel through the real wire code.
        assert(nx_sensors_submit()<0);
        auto discovery=[](void *,QcomQrtr *,uint32_t p,uint32_t node,uint32_t src,const uint8_t *,uint32_t) {
            assert(!guard.held && p==42 && node==1 && src==0x5202);
        };
        assert(!qcom_qrtr_add_service(&s.dsp,400,1,42,discovery,nullptr));
        pump(s);
        assert(!nx_sensors_submit() && nx_domain_submit(2)<0 && !s.sensorsOpened);
        if (fault==21) {edge(); assert(!s.sensorsOpened); return;}
        pump(s);
        assert(s.sensorsOpened==1 && !wire.pdrQueries);
        s.notifySensor(initialUp); pump(s);
        auto send=[&](const Bytes &payload,uint32_t dest=0x5202) {
            uint8_t packet[1200];
            auto n=qcom_qrtr_pack_client(&s.dsp,packet,sizeof packet,43,dest,payload.data,payload.n);
            assert(n>32 && n<=sizeof packet);
            packet[12]=42;
            assert(!qcom_glink_send(&s.remote,wire.remote,packet,n)); pump(s);
        };
        send(ack(256)); send(report(fake_ssc::lookup,768,registry()));
        for (unsigned k=0;k<6;++k) {
            send(ack(2*k+1)); send(report(fake_ssc::lookup,768,names(k,100+k)));
            send(ack(2*k+2)); send(report(100+k,128,props(k,k<2)));
        }
        assert(nxSensorsView.phase==NxSensors::Complete && nxSensorsView.eligible==63 && !trials &&
               wire.lookups==1 && nx_domain_submit(1)<0);
        assert(nx_trial_submit(1)==-EINVAL && nx_trial_submit(1025)<0 && nx_trial_submit(529)<0);
        assert(!nx_trial_submit(513) && nx_trial_submit(514)<0 && nx_ucsi_start(1)<0);
        if (fault==22) {edge(); assert(!trials); return;}
        pump(s);
        assert(trials==1 && !nxTrialPending && nxTrialView.uncertain && nx_domain_submit(2)<0);
        if (fault==20) edge();
        else send(report(100,1025,reading(0)),0x5203);
        send(ack(1),0x5203);
        assert(trials==2 && !nxTrialView.count && nxTrialView.phase==NxTrial::Stopping);
        if (fault==23) {
            tick+=1000; pump(s);
            assert(nxTrialView.uncertain && !nxTrialView.count && nx_domain_submit(1)<0);
            return;
        }
        send(ack(2),0x5203);
        assert(trials==3 && nxTrialView.stopped && nxTrialView.closed && !nxTrialView.uncertain);
        if (fault==20) {
            assert(nxTrialView.phase==NxTrial::Failed && !nxTrialView.count);
            return;
        }
        assert(nxTrialView.phase==NxTrial::Ready && nxTrialView.count==1 &&
               nxTrialView.sample.xyz[0]==150250 && nx_trial_submit(514)<0);
        return;
    }
    assert(nx_sensors_submit()<0 && !s.sensorsOpened && !trials);
    if (fault==8) {
        auto good=nxBatteryReading;
        nxBatteryReading.deciC=421; assert(nx_domain_submit(1)<0);
        nxBatteryReading=good; nxBatteryReading.percent=19; assert(nx_domain_submit(1)<0);
        nxBatteryReading=good;
        nxHidWatch.phase=nx_hid_watch::Armed; assert(nx_domain_submit(1)<0);
        nxHidWatch={}; ++nxPortView.events.indications;
        assert(nx_domain_submit(1)<0 && !wire.pdrQueries);
        return;
    }
    assert(!nx_domain_submit(1) && !wire.pdrQueries && !s.sensorsOpened && !trials);
    check("sensor=pending audio=idle");
    assert(nx_domain_submit(2)<0 && nx_ucsi_start(1)<0 && nx_usb_input_submit()<0 &&
           nx_power_sensor_submit(1)<0 && !guard.held);
    if (fault==9) {tick+=1000; pump(s); check("sensor=idle"); assert(!wire.pdrQueries); return;}
    if (fault==10) {edge(); assert(!wire.pdrQueries && !nxDomainPending); return;}
    if (fault==11) {nxSmp2pPaused=true; pump(s); assert(!wire.pdrQueries); return;}
    if (fault==12) gClients[0].count=1;
    pump(s);
    check("sensor=waiting");
    if (fault==12) {
        assert(!wire.pdrQueries);
        gClients[0].count=0; pump(s);
    }
    assert(wire.pdrQueries==1 && !wire.pdrClosed && nx_ucsi_start(1)<0 && nx_domain_submit(2)<0);
    assert(s.live.pollMs()<=20);
    if (fault==13) {
        edge(); check("sensor=failed"); assert(wire.pdrClosed==1); return;
    }
    if (fault==14) {
        nxBatteryInterrupted(); check("sensor=failed"); assert(!wire.pdrClosed); return;
    }
    if (fault==15) {
        gClients[0].count=1; s.notify(initialUp,0x5301); pump(s);
        check("sensor=failed audio=idle error=5/0 closed=0/0"); assert(!wire.pdrClosed); return;
    }
    if (fault==16) {
        s.notify(initialUp,0x5302); pump(s); check("sensor=waiting");
        s.notify(upEvent,0x5301); pump(s); check("sensor=failed");
        assert(!wire.pdrAcks && wire.pdrClosed==1); return;
    }
    if (fault==17 || fault==18) {
        uint8_t bad[sizeof initialUp]; memcpy(bad,initialUp,sizeof bad);
        if (fault==17) bad[10]=1;
        else bad[20]=0x6f;
        s.notify(bad,0x5301); pump(s); check("sensor=failed");
        assert(wire.pdrClosed==1); return;
    }
    if (fault>=4 && fault<=7) {
        s.notify(noState,0x5301); pump(s); check("sensor=waiting");
        if (fault!=4) {
            s.notify(sensorEvent,0x5301); pump(s); check("sensor=waiting");
            assert(wire.pdrAcks==1 && !wire.pdrClosed);
        }
        if (fault==4 || fault==5) {
            tick+=2000; pump(s); check("sensor=failed audio=idle error=2/0");
            assert(wire.pdrClosed==1); return;
        }
        if (fault==7) {
            s.notify(sensorEvent,0x5301); pump(s); check("sensor=waiting");
        }
        s.notify(ackOk,0x5301); pump(s);
    } else {
        uint8_t current[sizeof initialUp]; memcpy(current,initialUp,sizeof current);
        if (fault==1) current[20]=0x0f;
        if (fault==2) current[20]=0x2f;
        if (fault==3) current[20]=0x7f;
        s.notify(current,0x5301); pump(s);
    }
    check(fault==1?"sensor=down":fault==2?"sensor=early-down":fault==3?"sensor=uninitialized":"sensor=up");
    assert(wire.pdrClosed==1 && nx_domain_submit(1)==-EALREADY && !nx_domain_submit(2));
    pump(s); assert(wire.pdrQueries==3);
    s.notify(initialUp,0x5302); pump(s);
    check("audio=up error=0/0 closed=1/1 window_ms=0");
    assert(wire.pdrClosed==3 && nx_domain_submit(2)==-EALREADY && !s.sensorsOpened && !trials);
    tick+=30000; check("sensor=expired audio=expired");
    nxBatteryInterrupted(); check("sensor=failed audio=failed");
}

static void registerConnector() {
    for (unsigned scenario=0;scenario<160;++scenario) {
        const bool computer=scenario>=144;
        const bool edge=scenario>=104 && !computer;
        const bool desktop=scenario>=98 && !edge;
        const bool duplex=scenario>=102 && desktop;
        const bool usbMux=scenario>=94 && scenario<98;
        const bool pinClient=scenario>=90 && !usbMux;
        const bool paired=scenario>=76 && !pinClient;
        const unsigned fault=usbMux?17:pinClient?31:paired?scenario-76+17:scenario;
        Integration s(2);
        reset(s);
        nxGlinkState=NxActive;
        nxBatteryLock=&guard;
        s.notify(initialUp); s.complete(); pump(s);
        const uint8_t write[16]={0x0b,0x80,0,0,1,0,0,0,0x12};
        auto send=[&](const uint8_t *p,unsigned n) {
            assert(!qcom_glink_send(&s.remote,s.pmic,p,n)); pump(s);
        };
        auto read=[&](uint32_t cci,uint32_t word=0u,unsigned ports=0u) {
            assert(s.connectorBytes==12 && s.connectorPacket[8]==0x11);
            uint8_t frame[64]={0x0b,0x80,0,0,1,0,0,0,0x11,0,0,0,0x10,1};
            for (unsigned i=0;i<4;++i) {
                frame[16+i]=uint8_t(cci>>(8*i));
                frame[28+i]=uint8_t(word>>(8*i));
            }
            frame[32]=uint8_t(ports);
            if (ports) {
                frame[33]=0x2c; frame[34]=0x01; frame[36]=3;
                frame[37]=0xff; // reserved, not part of the adjacent BCD version
                frame[38]=0x20; frame[39]=0x01; frame[40]=0x10; frame[41]=0x03;
                frame[42]=0x20; frame[43]=0x02;
            } else if ((cci&~2u)==0x80000900) {
                // Distinct change-bearing and clean payloads. The first
                // status response cannot become the post-ACK snapshot.
                frame[32]=cci&2 ? 0x5a : 0x7b;
                frame[33]=0x56; frame[34]=0x34; frame[35]=0x12;
                frame[36]=cci&2 ? 0xfd : 0xfe;
                if (computer && word==0x202a0000) memset(frame+32,0,5);
                if ((fault==31 || fault>=56) && word==0x406b0000u) {
                    frame[32]=0x2c; frame[33]=0xb1; frame[34]=4; frame[35]=0x13;
                }
            }
            send(frame,sizeof frame);
        };
        auto cached=[&](const char *expected,bool payload=false) {
            char data[256];
            const unsigned packets=s.connectorPackets,w=wakes;
            const int n=nx_pd_contract_text(data,sizeof data);
            assert(n>0 && size_t(n)==strlen(data) && strstr(data,expected));
            assert(bool(strstr(data," rdo="))==payload && bool(strstr(data," bc="))==payload);
            assert(!strstr(data," uv=") && !strstr(data," ua=") && !strstr(data,"1234565a"));
            assert(!nx_pd_contract_text(data,size_t(n)) && !data[0]);
            assert(!nx_pd_contract_text(data,0) && !nx_pd_contract_text(nullptr,1));
            assert(!guard.held && packets==s.connectorPackets && wakes==w);
        };
        auto checkCommand=[&](uint32_t ctrl) {
            assert(s.connectorBytes==64 && s.connectorPacket[8]==0x12);
            for(unsigned i=0;i<4;++i) assert(s.connectorPacket[20+i]==uint8_t(ctrl>>(8*i)));
        };
        auto command=[&](uint32_t ctrl) {
            checkCommand(ctrl);
            send(write,sizeof write); tick+=20; pump(s);
        };
        constexpr uint32_t ack=0x20000000,done=0x80000000,status=done|0x900;
        assert(nx_ucsi_start(6)<0 && !s.connectorPackets);
        assert(!nx_ucsi_start(5)); pump(s);
        read(0); command(0x80010005); read(done); command(0x20004); read(ack);
        command(0x10012); read(status,0x202b0000); command(0x20004); read(ack);
        assert(nxPortView.events.basic && !nxPortView.events.enabled && nx_ucsi_start(6)<0);
        cached("rdo=1234567b bc=2 cap_gen=0",true);
        assert(!nx_pan_submit()); pump(s);
        const uint8_t response[16]={0x0c,0x80,0,0,1,0,0,0,0x15};
        send(response,sizeof response);
        assert(nx_ucsi_start(0)==3 && nxPanView.state==NxPan::Listening);
        assert(!nx_ucsi_start(6) && nxPortPending==6 && nx_ucsi_start(6)==-EBUSY);
        cached("pd_cache=pending");
        pump(s); read(ack);
        command(6);
        read(done|(fault==1 ? 0x0f00 : 0x1000),0x00404144,fault==2 ? 2 : 1);
        assert(!nxPortView.events.features && !nxPortView.events.altModes && !nxPortView.events.capGen);
        if (fault==1) {assert(nxPortView.error==nx_ucsi::Query::Rejected);continue;}
        command(0x20004); read(ack);
        if (fault==2) {assert(!nxPortView.events.enabled && nx_ucsi_start(0)==4);continue;}
        command(0xdbe70005);
        if (fault==3) {read(done|4); assert(nx_ucsi_start(0)==4);continue;}
        const unsigned ci=fault==4 || (fault>=10 && fault<=12) ? 0 : 2;
        const uint8_t bell[24]={0x0b,0x80,0,0,2,0,0,0,0x13,0,0,0,2,0,0,0,1};
        read(done|ci); command(0x20004); read(ack|ci);
        assert(nxPortView.events.enabled && !nxPortView.events.confirmed);
        command(0x10012);
        if (computer) {
            // PC USB-A. Replay a real change, clean follow-up, independent
            // GET and USBIN pair, then renew using the actual GLINK pump.
            read(status|2,0x202a0800); command(0x30004); read(ack);
            tick+=100; pump(s); command(0x10012);
            read(status,0x202a0000); command(0x20004); read(ack);
            assert(!nx_pc_input(2) && !nx_pc_begin(2,1));
            tick+=Sample::refreshMs; pump(s); s.complete(); pump(s);
            assert(!nx_ucsi_start(1)); pump(s); read(ack); command(0x10012);
            read(status,0x202a0000); command(0x20004); read(ack);
            assert(!nx_pc_input(3) && !nx_usb_input_submit()); pump(s);
            s.property(1,4870000,true); pump(s); s.property(3,831000,true); pump(s);
            const auto port=nxPortView;
            const auto pair=nxInputView;
            const auto alt=nxAltReading;
            const auto pan=nxPanView;
            const auto packets=s.connectorPackets;
            auto blocked=[&]() {
                assert(!nx_pc_input(3) && !nx_pc_begin(3,1) && !guard.held);
                assert(s.connectorPackets==packets && nxHidWatch.phase==nx_hid_watch::Off);
                nxPortView=port; nxInputView=pair; nxAltReading=alt; nxPanView=pan;
            };
            const uint32_t badWords[]={0x002a0000u,0x202b0000u,0x202a0800u,0x402b0000u,0x406b0000u,
                                      0x403d0000u,0x203a0000u,0x206a0000u,0u};
            for (auto word:badWords) {
                nxPortView.status=nxPortView.events.lastStatus=word; blocked();
            }
            nxPortView.version=0x120; blocked();
            nxPortView.trace.cci|=2; blocked();
            nxPortView.events.lastGen=3; blocked();
            nxPortView.events.lastStatus=0x406b0800; blocked();
            nxPortView.events.capGen=3; blocked();
            ++nxPortView.events.indications; blocked();
            nxPortView.events.enabled=false; blocked();
            nxPortView.contract.generation=2; blocked();
            nxPortView.contract.rdo=1; blocked();
            nxPortView.contract.bc=1; blocked();
            nxAltReading.received=tick; blocked();
            nxAltReading.orientation=1; blocked();
            nxAltReading.events=nxPanView.notices=nxPanView.confirmed=1; blocked();
            nxPanView.waiting=true; blocked();
            nxInputView.sampled=port.sampled; blocked();
            nxInputView.uv=4749999; blocked();
            nxInputView.uv=5250001; blocked();
            nxInputView.ua=-1; blocked();
            nxTrialView.uncertain=true; blocked(); nxTrialView.uncertain=false;
            assert(!nx_hid_input(3) && !nx_host_input(3) && !nx_host_audit_input(3) &&
                   !nx_ss_input(3) && !nx_aux_input(3) && nx_hid_watch_submit(3)<0);
            assert(nx_pc_input(3)==1 && !nx_pc_input(4) && !nx_pc_begin(3,0) &&
                   !nx_pc_begin(3,2) && !nx_pc_begin(4,1) && !nx_desktop_begin(3,1) &&
                   !nx_hid_watch_begin(3,1,nx_hid_watch::Peripheral));
            assert(nx_pc_begin(3,1) && !nx_pc_input(3) && !nx_pc_begin(3,1));
            assert(nxHidWatch.mode==8 && !nxHidWatch.paired && nx_hid_watch_live(3)==1 &&
                   nx_pc_stop(2)==-EINVAL && nx_pc_stop(4)==-EALREADY &&
                   nx_hid_watch_submit(0)==-EBUSY && nx_desk_stop_submit(3)==-EALREADY &&
                   nx_ucsi_start(1)==-EBUSY && nx_usb_input_submit()==-EBUSY);
            unsigned change=scenario-144;
            if (change && change<=10) {
                if (change==1) tick+=500;
                if (change==2) nxBatteryReading.usb=0;
                if (change==3) nxBatteryReading.deciC=421;
                if (change==4) ++nxPanView.notices;
                if (change==5) ++nxPortView.events.indications;
                if (change==6) nxBatteryInterrupted();
                if (change==7) --tick;
                if (change==8) nxBatteryReading.percent=19;
                if (change==9) nxAltReading.orientation=0;
                if (change==10) nxStagedAbort();
                assert(!nx_hid_watch_live(3) && nxHidWatch.phase==nx_hid_watch::Lost);
                continue;
            }
            for (unsigned r=1;r<=512;++r) {
                for (unsigned j=0;!nxPortPending;++j) {
                    assert(j<40 && nx_hid_watch_live(3)==1);
                    tick+=125; pump(s);
                    if (s.gets%6) {s.complete(); pump(s);}
                }
                assert(nxHidQueued && nx_hid_watch_live(3)==1);
                if (change==11) {
                    assert(!nx_pc_stop(3)); pump(s);
                    assert(!nxPortPending && !nxHidQueued && s.connectorPackets==packets);
                    break;
                }
                pump(s); read(ack); command(0x10012);
                read(status,change==12?0x002a0000u:change==13?0x402b0000u:0x202a0000u);
                command(0x20004); read(ack);
                if (change==12 || change==13) {assert(!nxInputPending); break;}
                assert(nxInputPending && nxHidQueued && nx_hid_watch_live(3)==1);
                pump(s); s.property(1,change==14?4749999:change==15?5250001:4870000,true); pump(s);
                s.property(3,831000,true); pump(s);
                if (change>=14) break;
                assert(nx_hid_watch_live(3)==1 && nxHidWatch.rounds==r && s.connectorPackets==packets+5*r);
            }
            if (change>=12) {
                assert(!nx_hid_watch_live(3) && nxHidWatch.phase==nx_hid_watch::Lost);
                continue;
            }
            if (!change) assert(nxHidWatch.rounds==512 && !nx_pc_stop(3));
            assert(nx_pc_stop(3)==-EALREADY && nx_hid_watch_live(3)==2);
            nx_hid_watch_end(3,true,nx_hid_watch::Cancel);
            assert(!nx_hid_watch_live(3) && !nx_pc_input(3) && !nx_ucsi_start(1));
            continue;
        }
        if (fault==5) {read(0xc0000902); assert(nx_ucsi_start(0)==4);continue;}
        if (fault==10 || fault==12) send(bell,sizeof bell);
        read(status|(fault==12 ? 2 : ci),fault==10 || fault==11 ? 0x402b0000 : 0x402b5a44);
        if (fault==11) send(bell,sizeof bell);
        if (fault==10 || fault==11) {
            command(0x20004); read(ack);
            assert(!nxPortView.status && !nxPortView.fresh(tick) &&
                   !nxPortView.events.confirmed && !nx_host_input(2) && !nx_host_audit_input(2));
            continue;
        }
        command(ci || fault==12 ? 0x30004 : 0x20004);
        read(ack|(fault==6 ? 2u : 0u));
        if (fault==6) {assert(nx_ucsi_start(0)==4 && !nxPortView.events.confirmed);continue;}
        if (fault==4) {
            // Sticky status bits alone must never trigger an event ACK.
            assert(nx_ucsi_start(0)==3 && nxPortView.status==0x402b5a44 &&
                   !nxPortView.events.confirmed && !nxPortView.sameAttachment());
            continue;
        }
        assert(!nxPortView.status && !nxPortView.fresh(tick) && nxPortView.events.confirmed==1);
        cached("pd_cache=running");
        const unsigned sent=s.connectorPackets;
        tick+=99; pump(s); assert(sent==s.connectorPackets);
        ++tick; pump(s); command(0x10012);
        if (fault==7) {
            tick+=nx_ucsi::Query::budgetMs; pump(s);
            assert(nx_ucsi_start(0)==4 && !nxPortView.status && nx_ucsi_start(1)<0);
            continue;
        }
        read(status|(fault==8 ? 2 : 0),fault==9 ? 0x402b5a44 : 0x402b0000);
        command(0x20004); read(ack);
        if (fault==8) {assert(!nxPortView.status && nx_ucsi_start(0)==4);continue;}
        assert(nx_ucsi_start(0)==3 && nxPortView.generation==2 && nxPortView.events.lastGen==2 &&
               nxPortView.events.lastStatus==0x402b5a44 && nxPortView.events.indications==1);
        assert(nxPortView.status==(fault==9 ? 0x402b5a44u : 0x402b0000u));
        assert(nxPortView.sameAttachment()==(fault!=9));
        cached("rdo=1234567b bc=2 cap_gen=2 attributes=00404144 ports=1 features=012c "
               "am_count=3 bc_ver=0120 pd_ver=0310 typec_ver=0220",true);
        assert(nx_ucsi_start(6)<0 && !nxPortPending && nxBatteryReading.phase!=Sample::Complete);
        char line[256];
        assert(nx_ucsi_events_text(line,sizeof line)>0 && strstr(line,"basic=1 ports=1 enabled=1") &&
               strstr(line,"indications=1 confirmed=1 last_gen=2 last_status=402b5a44") &&
               strstr(line,"features=012c am_count=3"));
        assert(s.enables==1 && !s.acks && !s.sensorsOpened);
        if (fault>=32 && fault<56) {stagedDomains(s,fault-32);continue;}
        if (fault==31 || fault>=56) {
            // The monitor keeps Pin C assigned for an extended period.
            // Do not refresh that PAN or its age with connector queries.
            tick+=Sample::refreshMs; pump(s); s.complete(); pump(s);
            assert(!nx_ucsi_start(1)); pump(s); read(ack|2); command(0x10012);
            read(status|2,0x406b0a44); command(0x30004); read(ack);
            tick+=100; pump(s); command(0x10012);
            read(status,0x406b0000); command(0x20004); read(ack);
            uint8_t dp[32]={12,128,0,0,2,0,0,0,0x16,0,1,255,0,0,2,0,0,0,0,0,3};
            if (pinClient) dp[20]=67;
            if (scenario>=92 && (!desktop || (scenario&1)) && (!edge || scenario>=114)) {dp[14]=3;dp[20]=68;}
            if (edge && scenario>=124 && scenario<134) dp[20]^=64;
            if (desktop && scenario>=100 && !duplex) dp[20]|=128;
            ++tick; send(dp,sizeof dp); send(response,sizeof response);
            const auto eventTime=tick;
            assert(nxPanView.notices==1 && nxPanView.confirmed==1 && nxAltReading.received==tick);
            const unsigned cycles=pinClient || fault==72 || fault==73 ? 1u : 4u;
            for (unsigned i=0;i<cycles;++i) {
                tick+=Sample::refreshMs; pump(s); s.complete(); pump(s);
            }
            if (edge) {
                // One HPD transition on C or D during the next registered
                // GET. Deliver the separate PAN receipt before or after
                // the last UCSI packet, including both ACK directions.
                const unsigned which=scenario-104, step=which%5;
                const bool early=which&1, broken=which>=30;
                const unsigned base=s.connectorPackets;
                assert(!nx_ucsi_start(1)); pump(s);
                auto hotplug=[&](unsigned n) {
                    if (n!=step) return;
                    ++tick;
                    dp[20]^=64;
                    if (which==30) dp[14]=0;
                    if (which==31) dp[13]=1;
                    if (which==32) dp[20]=0x84;
                    if (which==33) dp[20]=0xc4;
                    if (which==34) dp[20]=3;
                    if (which==35) dp[20]^=64;
                    if (which==36) dp[20]=6;
                    if (which==37) dp[14]=1;
                    send(dp,sizeof dp);
                    if (early || which==38) send(response,sizeof response);
                    if (which==38) {
                        ++tick; dp[20]^=64;
                        send(dp,sizeof dp); send(response,sizeof response);
                    }
                    assert(!nxPortView.fresh(tick) && !nx_screen_hid_input(4) && !nx_aux_input(4));
                };
                hotplug(0);
                read(ack);
                if (step) {
                    hotplug(1);
                    command(0x10012);
                    hotplug(2);
                    read(status,0x406b0000);
                    hotplug(3);
                    command(0x20004);
                    hotplug(4);
                    if (which==39) tick+=nx_ucsi::Query::budgetMs;
                    read(ack);
                }
                if (which==33) {
                    // An uninterrupted high-HPD IRQ is not an HPD edge.
                    assert(!nxPortView.drainedPan && nxPortView.fresh(tick) &&
                           nxAltReading.irqChain && nx_ucsi_start(0)==NxComplete);
                    assert(!nx_screen_hid_input(4) && !nx_dpair_input(4));
                    continue;
                }
                if (broken) {
                    assert(!nxPortView.drainedPan && !nxPortView.fresh(tick) && !nxPortView.contract.rdo);
                    assert(nx_ucsi_start(0)==NxFailed && nx_ucsi_start(1)<0);
                    continue;
                }
                assert(nxPortView.generation==4 && nxPortView.drained(2) && !nxPortView.drained(1));
                assert(!nxPortView.status && !nxPortView.contract.generation && !nxPortView.sampled);
                if (!early) {
                    assert(nx_ucsi_start(0)==NxWaiting && nx_ucsi_start(1)<0 && s.acks==2);
                    send(response,sizeof response);
                }
                assert(nx_ucsi_start(0)==NxAvailable && s.connectorPackets==base+(step?5u:1u));
                assert(nx_usb_input_submit()<0 && nx_power_sensor_submit(8)<0 && nx_pan_submit()<0);
                assert(!nx_host_input(4) && !nx_screen_hid_input(4) && !nx_aux_input(4) && !nx_dpair_input(4));
                for (unsigned i=0;i<3;++i) {tick+=10; pump(s);}
                assert(s.connectorPackets==base+(step?5u:1u) && s.enables==1 && s.acks==2);
                assert(!nx_ucsi_start(1)); pump(s); read(ack); command(0x10012);
                read(status,0x406b0000); command(0x20004); read(ack);
                assert(nx_ucsi_start(0)==NxComplete && nxPortView.generation==5 &&
                       !nxPortView.drainedPan && nxPortView.fresh(tick) && !nx_screen_hid_input(5));
                continue;
            }
            if (fault==73) {
                // Reproduce a PAN invalidated by CCI at the first GET.
                assert(!nx_ucsi_start(1)); pump(s); read(ack|2); command(0x10012);
                read(status|2,0x406b0a44); command(0x30004); read(ack);
                tick+=100; pump(s); command(0x10012);
                read(status,0x406b0000); command(0x20004); read(ack);
                assert(nxAltReading.problem==nx_alt::Sample::Change);
                tick+=Sample::refreshMs; pump(s); s.complete(); pump(s);
            }
            auto retrieve=[&]() {
                pump(s); read(ack); command(0x10012);
                read(status,0x406b0000); command(0x20004); read(ack);
            };
            assert(!nx_ucsi_start(1)); retrieve();
            assert(!nx_usb_input_submit()); pump(s);
            s.property(1,4798000,true); pump(s);
            s.property(3,878000,true); pump(s);
            if (fault>=56) {
                const auto before=nxPortView.generation;
                auto info=[&](const char *what) {
                    char out[120];
                    const auto writes=s.enables+s.acks;
                    assert(nx_pan_refresh_text(out,sizeof out)>0 && strstr(out,what));
                    assert(!nx_pan_refresh_text(out,8) && !out[0] && writes==s.enables+s.acks && !guard.held);
                };
                assert(nx_pan_refresh_submit(before)<0 && !nxPanPending);
                info("pan_refresh=idle");
                tick+=30; assert(!nx_ucsi_start(1)); retrieve();
                assert(nx_pan_refresh_submit(before+1)<0 && !nxPanPending);
                assert(!nx_usb_input_submit()); pump(s);
                s.property(1,fault==66 ? 4734000 : 4771000,true); pump(s);
                s.property(3,872000,true); pump(s);
                const auto gen=before+1;
                assert(nxPortView.generation==gen && nxInputView.generation==2);
                assert(nx_pan_refresh_submit(before)<0 && !nxPanPending);
                if (fault==60) nxPortView.contract.rdo^=1;
                if (fault==61) ++nxPortView.events.indications;
                if (fault==62) nxBatteryReading.deciC=421;
                if (fault==63) nxPanView.rx.svid=0;
                if (fault==64) nxHidWatch.phase=nx_hid_watch::Armed;
                if (fault==65) tick+=nx_ucsi::View::validMs;
                if (fault==71) nxPanView.waiting=true;
                if ((fault>=60 && fault<=66) || fault==71 || fault==72) {
                    assert(nx_pan_refresh_submit(gen)<0 && !nxPanPending && s.enables==1);
                    continue;
                }
                info("pan_refresh=ready");
                assert(!nx_pan_refresh_submit(gen) && nxPanPending && !guard.held);
                info("pan_refresh=pending");
                assert(nx_pan_refresh_submit(gen)<0 && nx_ucsi_start(1)<0 && nx_usb_input_submit()<0);
                if (fault==67) {
                    tick+=1000; pump(s);
                    assert(!nxPanPending && !nxPanView.refreshBase && s.enables==1);
                    continue;
                }
                if (fault==68) {
                    ++tick; send(dp,sizeof dp); send(response,sizeof response);
                    assert(!nxPanPending && !nxPanView.refreshBase && s.enables==1 && s.acks==2);
                    continue;
                }
                if (fault==69) {
                    gSlave=kFatal; pump(s);
                    assert(!nxPanPending && s.enables==1);
                    continue;
                }
                s.expectRefresh=true;
                pump(s);
                assert(s.enables==2 && !nxPanPending && nxPanView.refreshBase==1 &&
                       nxPanView.waiting && nxPanView.notices==1 && nxPanView.confirmed==1 &&
                       nxAltReading.received==eventTime && !nxPortView.fresh(tick) && !nxInputView.fresh(tick));
                info("pan_refresh=enabling");
                if (fault==59) {
                    tick+=NxPan::timeoutMs; pump(s);
                    info("pan_refresh=failed");
                    send(response,sizeof response);
                    assert(nxPanView.state==NxPan::Failed && s.enables==2 && s.acks==1 && s.live.timed());
                    continue;
                }
                uint8_t next[32]; memcpy(next,dp,sizeof next); next[20]=fault==70?3:67;
                if (fault==74) next[14]=0;
                if (fault==75) next[20]=68; // mismatched assignment
                if (fault==57) {
                    ++tick; send(next,sizeof next);
                    assert(s.acks==1 && nxPanView.notices==2 && nxPanView.confirmed==1);
                }
                send(response,sizeof response);
                if (fault!=57) {
                    info("pan_refresh=quiet");
                    assert(nxAltReading.received==eventTime && !nxAltReading.fresh(tick) && s.acks==1);
                    if (fault==58) {
                        assert(nx_pan_refresh_submit(gen)<0 && s.enables==2);
                        continue;
                    }
                    ++tick; send(next,sizeof next);
                }
                info("pan_refresh=acking");
                assert(s.acks==2 && nxPanView.notices==2 && nxPanView.confirmed==1);
                send(response,sizeof response);
                info("pan_refresh=notified");
                assert(nxPanView.confirmed==2 && !nxPanView.waiting && nxAltReading.received>eventTime);
                assert(nx_pan_refresh_submit(gen)<0 && !nxPortView.fresh(tick) && !nx_screen_hid_input(gen));
                if (fault==74 || fault==75) {
                    assert(!nxAltReading.mux && !nxAltReading.hpd);
                    continue;
                }
                tick+=10;
                assert(!nx_ucsi_start(1)); retrieve();
                const auto route=nx_qmp::Route::select(nxAltReading,nxPanView,nxPortView,false,tick);
                const auto aux=nx_dp_switch::Target::select(nxAltReading,nxPanView,nxPortView,false,tick);
                assert(route.consistent() && aux.routed() && aux.hpd==(fault!=70) && s.enables==2 && s.acks==2);
                continue;
            }
            assert((desktop?nx_aux_input(4):pinClient?nx_screen_hid_input(4):nx_dpair_input(4))==1);
            assert(!(pinClient?nx_dpair_input(4):nx_screen_hid_input(4)));
            if (scenario>=92) assert(nx_aux_input(4) && !nx_ss_input(4));
            if (desktop) {
                assert(!nx_desktop_proof(4,1) && !nx_desktop_begin(4,2) && !nx_desktop_begin(3,1));
                assert(!nx_hid_watch_begin(4,1,nx_hid_watch::Desktop));
                assert(!nx_hid_watch_begin(4,1,nx_hid_watch::DesktopHid));
                assert(!nx_desktop_hid_begin(3,1) && !nx_desktop_hid_begin(4,2));
                const auto both=nx_hid_watch::DesktopHid;
                assert(!nx_native_watch_ready(4,2,both) && !nx_native_watch_ready(3,1,both));
                if (duplex) assert(nx_native_watch_ready(4,1,both) && nx_native_watch_ready(4,1,both));
                if (nxAltReading.irq) assert(!nx_native_watch_ready(4,1,both) && !nx_desktop_hid_begin(4,1));
                assert(nxHidWatch.phase==nx_hid_watch::Off);
                assert(duplex ? nx_desktop_hid_begin(4,1) : nx_desktop_begin(4,1));
                assert(nxHidWatch.mode==(duplex?nx_hid_watch::DesktopHid:nx_hid_watch::Desktop));
                assert(!nx_native_watch_ready(4,1,both));
                assert(!nx_desktop_begin(4,1) && !nx_desktop_hid_begin(4,1));
                assert(nx_desk_stop_submit(2)==-EINVAL && nx_desk_stop_submit(3)==-EALREADY);
                assert(nx_hid_watch_submit(0)==-EBUSY && nx_hid_watch_live(4)==1);
                assert(!nx_desktop_proof(3,1) && nx_hid_watch_submit(4)==-EBUSY);
                auto unproved=nxHidWatch;
                assert(unproved.route(nxAltReading,nxPanView,nxPortView,tick));
                assert(!unproved.route(nxAltReading,nxPanView,nxPortView,tick+2200));
            } else {
                assert(!nx_hid_watch_submit(4) && !nx_desktop_begin(4,1));
                assert(nx_hid_watch_begin(4,1,pinClient?nx_hid_watch::Screen:nx_hid_watch::Quiet));
                assert(nx_desk_stop_submit(4)==-EALREADY && nx_hid_watch_live(4)==1);
                assert(!nx_desktop_proof(4,1));
            }
            const auto start=tick;
            auto lastEdge=eventTime;
            const bool serviceIrqs=(scenario==98 || scenario==99 || scenario==102 || scenario==103);
            unsigned pulses=0;
            const auto race=[&](bool input) {
                // The PMIC receives an IRQ before taking the next ordinary
                // connector or input request off its local queue.
                const unsigned packets=s.connectorPackets,reads=s.inputs;
                const auto generation=nxPortView.generation;
                const auto measured=nxInputView.generation;
                assert(nxHidQueued && !nxHidWatch.pulseAt && nxHidWatch.displayProof);
                dp[20]^=128;
                ++tick;lastEdge=tick;
                send(dp,sizeof dp);
                unsigned serial=0;
                assert(nx_desktop_attention(4,&serial)==2 && !nxPortPending && !nxInputPending && !nxHidQueued);
                assert(nxPortView.generation==generation && nxInputView.generation==measured);
                assert(nxLinkRead(nxUcsiState)==NxComplete && nxExpectedPort==generation);
                assert(nxHidWatch.phase==(input?nx_hid_watch::PortWait:nx_hid_watch::Live));
                ++tick;send(response,sizeof response);
                assert(!nxHidQueued && nx_desktop_attention(4,&serial)==3);
                assert(nx_desktop_proof(4,serial));
                assert(s.connectorPackets==packets && s.inputs==reads);
                nxStagedProgress(tick);
                assert(nxHidQueued && bool(nxPortPending)==!input && nxInputPending==input);
                assert(nxPortView.generation==generation && nxInputView.generation==measured);
                assert(s.connectorPackets==packets && s.inputs==reads);
            };
            unsigned tapered=0;
            for (unsigned r=1;r<=512;++r) {
                for (unsigned n=0;!nxPortPending;++n) {
                    assert(n<25 && nx_hid_watch_live(4)==1);
                    if (desktop && tick-nxHidWatch.displayProof>=1000) {
                        unsigned serial=0;
                        assert(nx_desktop_attention(4,&serial)==1 && serial==nxAltReading.events);
                        assert(nx_desktop_proof(4,serial));
                    }
                    tick+=200+(r+n)%61; pump(s);
                    if (s.gets%6) {
                        assert(!nxInputPending && !nxPortPending && s.gets%6==1);
                        tick+=100;
                        if (scenario==90 && tapered<2) {
                            if (tapered++) {
                                const auto old=nxBatteryReading;
                                s.taper(-25000); pump(s);
                                assert(s.gets%6==1 && nxBatteryReading.phase==Sample::AwaitCapacity &&
                                       nxBatteryReading.sampledMs==old.sampledMs &&
                                       !nxInputPending && !nxPortPending && nx_hid_watch_live(4)==1);
                                tick+=25;
                            }
                            s.taper(0); pump(s);
                            assert(nxBatteryReading.publishable() && nxBatteryReading.percent==98 &&
                                   nxBatteryReading.phase==Sample::Complete && nx_hid_watch_live(4)==1);
                        } else {
                            s.complete(); pump(s);
                        }
                    }
                }
                assert(nxHidQueued && nx_hid_watch_live(4)==1);
                if (serviceIrqs && r==130) race(false);
                retrieve();
                assert(nxInputPending && nxHidQueued && nx_hid_watch_live(4)==1);
                if (serviceIrqs && r==130) { race(true); ++pulses; }
                pump(s);
                tick+=30;
                s.property(1,4798000,true); pump(s);
                tick+=30;
                s.property(3,878000,true); pump(s);
                assert(nxHidWatch.rounds==r && nx_hid_watch_live(4)==1 &&
                       nxHidWatch.port.generation==4+r && nxHidWatch.input.generation==1+r &&
                       nxHidWatch.port.contract.rdo==0x1304b12c && nxAltReading.received==lastEdge);
                if (serviceIrqs && !(r%60)) {
                    // Repeated Attention on the same live SST connection.
                    // The recorded PAN ceased being fresh long ago. The
                    // new IRQ cannot restart display or lend DMA ownership.
                    assert(tick-eventTime>30000 && !nxHidWatch.pulseAt);
                    const auto before=nxHidWatch;
                    const unsigned packets=s.connectorPackets;
                    for (unsigned high=1;;--high) {
                        const auto previous=nxAltReading.events;
                        dp[20]=uint8_t((dp[20]&0x7f)|(high<<7));
                        tick+=2;lastEdge=tick;
                        send(dp,sizeof dp);
                        unsigned serial=0;
                        assert(nxPanView.waiting && nxAltReading.irqChain && nxAltReading.irqSince==eventTime);
                        assert(nx_desktop_attention(4,&serial)==2 && serial==previous+1);
                        assert(!nx_desktop_proof(4,serial) && nxHidWatch.pulseAt);
                        assert(nxHidWatch.displayProof==before.displayProof || !high);
                        assert(!nx_desktop_attention(3,&serial) && !serial && !nx_desktop_attention(4,nullptr));
                        assert(nx_hid_watch_live(4)==1 && nxHidWatch.awaitingAck);
                        tick+=4;
                        send(response,sizeof response);
                        assert(nxPanView.confirmed==previous+1 && !nxPanView.waiting);
                        assert(nx_desktop_attention(4,&serial)==3 && serial==previous+1);
                        assert(!nx_desktop_proof(4,previous) && !nx_desktop_proof(4,0));
                        assert(!nxHidWatch.awaitingAck && nxHidWatch.pulseAt);
                        if (high) {
                            // A second transition cannot extend a stuck ACK
                            // or bypass service by advancing the event index.
                            auto blocked=nxHidWatch;
                            assert(!blocked.check(nxPortView,nxInputView,nxBatteryReading,nxAltReading,nxPanView,
                                                  blocked.pulseAt+60,true));
                            assert(blocked.phase==nx_hid_watch::Lost && blocked.reason==nx_hid_watch::Event);
                            for (unsigned fault=0;fault<18;++fault) {
                                auto w=before;
                                auto a=nxAltReading;
                                auto pan=nxPanView;
                                auto p=nxPortView;
                                if (fault==0) a.hpd=0;
                                if (fault==1) a.orientation^=1;
                                if (fault==2) a.irq=0;
                                if (fault==3) a.pin=5;
                                if (fault==4) a.mux^=1;
                                if (fault==5) a.svid=0;
                                if (fault==6) ++a.irqSince;
                                if (fault==7) a.irqChain=false;
                                if (fault==8) ++a.events;
                                if (fault==9) ++pan.confirmed;
                                if (fault==10) --pan.notices;
                                if (fault==11) ++p.events.indications;
                                if (fault==12) w.displayProof=0;
                                if (fault==13) w.ending=true;
                                if (fault==14) a.received=tick+1;
                                if (fault==15) a.received=tick-60;
                                if (fault==16) w.mode=nx_hid_watch::Screen;
                                if (fault==17) a.problem=nx_alt::Sample::Change;
                                assert(!w.check(p,nxInputView,nxBatteryReading,a,pan,tick,true) && !w.running());
                            }
                        }
                        ++tick;
                        assert(nx_desktop_proof(4,serial) && !nxHidWatch.pulseAt && nxHidWatch.displayProof==tick);
                        assert(nx_desktop_attention(4,&serial)==1 && serial==previous+1);
                        assert(nxHidWatch.alt.received==eventTime && nxHidWatch.root==4);
                        assert(nxHidWatch.port.generation==before.port.generation &&
                               nxHidWatch.port.sampled==before.port.sampled &&
                               nxHidWatch.input.sampled==before.input.sampled && nxHidWatch.rounds==r);
                        if (!high) break;
                    }
                    assert(!nx_aux_input(4) && !nx_screen_hid_input(4) && s.connectorPackets==packets);
                    ++pulses;
                }
                if (pinClient && r==40) {
                    assert(scenario!=90 || tapered==2);
                    assert(!nxAltReading.fresh(tick));
                    const auto &w=nxHidWatch;
                    assert(!nx_display_usb::assigned(w.alt,nxPanView,w.port,tick));
                    assert(!nx_qmp::Route::select(w.alt,nxPanView,w.port,false,tick).consistent());
                    assert(w.route(w.alt,nxPanView,w.port,tick));
                    auto invalid=w;
                    if (desktop) {
                        invalid.displayProof=tick-2200;
                        assert(!invalid.route(w.alt,nxPanView,w.port,tick));
                        invalid=w;
                        auto other=w.alt;
                        other.irq^=1;
                        assert(!invalid.route(other,nxPanView,w.port,tick));
                    }
                    invalid.rounds=0; assert(!invalid.route(w.alt,nxPanView,w.port,tick));
                    invalid=w; invalid.phase=nx_hid_watch::Armed;
                    assert(!invalid.route(w.alt,nxPanView,w.port,tick));
                    invalid=w; invalid.port.contract.rdo&=~(1u<<25);
                    assert(!invalid.route(w.alt,nxPanView,invalid.port,tick));
                }
            }
            assert(tick-start>700000);
            assert(pulses==(serviceIrqs?9u:0u));
            if (desktop && (scenario==101 || scenario==103)) {
                assert(!nx_desk_stop_submit(4) && nx_desk_stop_submit(4)==-EALREADY && nx_hid_watch_live(4)==2);
                nx_hid_watch_end(4,true,nx_hid_watch::Cancel);
                assert(nxHidWatch.phase==nx_hid_watch::Closed && nxHidWatch.reason==nx_hid_watch::Cancel);
                continue;
            }
            nx_hid_watch_report(4,2,5,11);
            assert(nx_hid_watch_text(line,sizeof line)>0 && strstr(line,"inputs=2 kbd_reports=5 mouse_reports=11"));
            // An asserted IRQ may be repeated. The new event needs its
            // own ACK and receiver proof. An actual drop always revokes.
            if (scenario==100) {
                unsigned serial=0;
                ++tick;send(dp,sizeof dp);
                assert(nx_desktop_attention(4,&serial)==2 && serial==2);
                ++tick;send(response,sizeof response);
                assert(nx_desktop_attention(4,&serial)==3 && !nx_desktop_proof(4,1));
                assert(nx_desktop_proof(4,serial) && nx_desktop_attention(4,&serial)==1);
                dp[20]&=0x3f;
                ++tick;
            }
            // A new non-IRQ PAN invalidates even an identical session.
            if (scenario==91) dp[20]=3;
            if (scenario==93) {dp[14]=2;dp[20]=67;}
            send(dp,sizeof dp);
            assert(!nx_hid_watch_live(4) && nxHidWatch.phase==nx_hid_watch::Lost);
            assert(!nx_desktop_proof(4,1));
            send(response,sizeof response);
            assert(!nx_hid_watch_live(4) && nxPanView.confirmed==2+2*pulses+(scenario==100));
            continue;
        }
        if (fault>=17) {
            // Keep the same powered, registered port over both the 4s
            // lifetime and many complete battery cycles. The worker must
            // originate every packet, including all five GLINK UCSI legs.
            tick+=Sample::refreshMs; pump(s); s.complete(); pump(s);
            uint8_t usb[32]={12,128,0,0,2,0,0,0,0x16,0,0,0,0,uint8_t(scenario&1),1};
            if (usbMux) {
                ++tick; send(usb,sizeof usb); send(response,sizeof response); ++tick;
                assert(nxPanView.confirmed==1 && nxAltReading.mux==1);
            }
            assert(!nx_ucsi_start(1)); pump(s); read(ack); command(0x10012);
            read(status,0x402b0000); command(0x20004); read(ack);
            assert(!nx_usb_input_submit()); pump(s);
            s.property(1,4802000,true); pump(s);
            s.property(3,1044000,true); pump(s);
            const auto sent0=s.connectorPackets;
            assert(nx_ss_input(3)==1 && !nx_ss_input(2) && !nx_ss_input(0));
            const auto inserted=nxPortView;
            const auto pair=nxInputView;
            const auto alt=nxAltReading;
            const auto pan=nxPanView;
            auto denyPipe=[&]() {
                assert(!nx_ss_input(3) && !guard.held && s.connectorPackets==sent0);
                nxPortView=inserted; nxInputView=pair; nxAltReading=alt; nxPanView=pan;
            };
            nxPortView.events.indications++; denyPipe();
            nxPortView.contract.rdo=0; denyPipe();
            nxPortView.contract.rdo&=~(1u<<25); denyPipe();
            nxPortView.contract.rdo|=1u<<31; denyPipe();
            nxPortView.status=0x406b0000; denyPipe();
            nxPortView.events.lastGen=3; denyPipe();
            nxPortView.contract.generation=2; denyPipe();
            nxInputView.uv=4749999; denyPipe();
            nxInputView.uv=5250001; denyPipe();
            nxInputView.ua=-1; denyPipe();
            nxInputView.sampled=nxPortView.sampled; denyPipe();
            nxAltReading.orientation=usbMux?2:0; denyPipe();
            nxPanView.notices=nxPanView.confirmed=usbMux?0:1; denyPipe();
            nxPanView.waiting=true; denyPipe();
            nxPortView.trace.cci|=2; denyPipe();
            nxAltReading.problem=nx_alt::Sample::Change; denyPipe();
            {
                // Passive replug authorization never touches GLINK or the
                // original watch. Only the identical USB2 mode may re-arm.
                using namespace nx_hid_watch;
                const auto none=nxHidWatch;
                assert(nx_hid_replug_arm(2,Dock,3,1,false,false)==!usbMux);
                assert(nxHidWatch.phase==Off && !nx_hid_replug_arm(2,Dock,3,1,true,true));
                for (unsigned m=2;m<=9;++m) assert(!nx_hid_replug_arm(2,m,3,1,false,true));
                assert(!nx_hid_replug_arm(3,Dock,3,1,false,true) &&
                       !nx_hid_replug_arm(2,Dock,3,2,false,true));
                if (!usbMux) {
                    assert(nx_hid_replug_arm(2,Dock,3,1,false,true));
                    assert(nxHidWatch.phase==Armed && !nx_hid_replug_arm(2,Dock,3,1,false,true));
                    nxHidWatch.phase=Closed; nxHidWatch.reason=Cancel;
                    nxPortView.generation=nxPortView.contract.generation=5;
                    nxInputView.generation=3;
                    const auto done=nxHidWatch;
                    assert(!nx_hid_replug_arm(3,Dock,5,3,false,false));
                    nxExpectedPort=5;
                    assert(nx_hid_replug_arm(3,Dock,5,3,false,false) && nxHidWatch.root==3);
                    assert(!nx_hid_replug_arm(3,Dock,5,3,true,true));
                    nxInputView.uv=4749999;
                    assert(!nx_hid_replug_arm(3,Dock,5,3,false,true));
                    nxInputView.uv=pair.uv;
                    nxHidWatch.phase=Lost;
                    nxHidWatch.reason=Event;
                    assert(!nx_hid_replug_arm(3,Dock,5,3,true,true));
                    ++nxPortView.events.indications; ++nxPortView.events.confirmed;
                    nxPortView.events.lastGen=4;
                    assert(!nx_hid_replug_arm(3,Dock,5,3,false,true));
                    for (unsigned why=0;why<=13;++why) {
                        nxHidWatch.reason=static_cast<Reason>(why);
                        assert(nx_hid_replug_arm(3,Dock,5,3,true,false)==
                               (why==Event || why==Change || why==Supply));
                    }
                    nxHidWatch=done;
                    assert(nx_hid_replug_arm(3,Dock,5,3,false,true) &&
                           nxHidWatch.phase==Armed && nxHidWatch.root==5 && nxHidWatch.first==3);
                }
                nxHidWatch=none;nxPortView=inserted;nxInputView=pair;nxExpectedPort=3;
                assert(!guard.held && s.connectorPackets==sent0);
            }
            assert(nx_hid_watch_submit(1)==-EINVAL && nx_hid_watch_submit(4)<0);
            assert(!nx_hid_watch_submit(3) && nx_hid_watch_submit(3)<0 && !nx_ss_input(3));
            assert(nx_native_watch_ready(3,1,1)==!usbMux && !nx_native_watch_ready(3,1,2) &&
                   !nx_native_watch_ready(2,1,1) && !nx_native_watch_ready(3,2,1));
            assert(!nx_hid_watch_begin(2,1,1) && !nx_hid_watch_begin(3,2,1) &&
                   !nx_hid_watch_begin(3,1,2) && !nx_hid_watch_live(3));
            assert(nx_hid_watch_text(line,sizeof line)>0 && strstr(line,"watch=armed root=3"));
            assert(!nx_hid_watch_submit(0) && !nx_hid_watch_submit(3));
            assert(nx_ss_hid_input(3)==1 && !nx_ss_hid_input(2) && !nx_ss_input(3));
            if (usbMux) {
                assert(!nx_hid_watch_begin(3,1,1));
                nxAltReading.orientation^=1;
                assert(!nx_ss_hid_input(3));
                nxAltReading.orientation^=1;
            }
            ++nxInputView.ua;
            assert(!nx_ss_hid_input(3)); --nxInputView.ua;
            assert(nx_hid_watch_begin(3,1,paired?5:1) && nx_hid_watch_live(3)==1);
            assert(nxHidWatch.paired==paired && !nx_ss_hid_input(3));
            assert(!nx_hid_watch_live(4) && nx_power_sensor_submit(1)==-EBUSY &&
                   nx_usb_input_submit()==-EBUSY && nx_ucsi_start(1)==-EBUSY);
            assert(nx_hid_watch_text(line,sizeof line)>0 && strstr(line,"watch=live"));
            assert(s.connectorPackets==sent0 && s.inputs==2 && s.gets==12);
            if (fault>=22) {
                if (fault==22) tick+=500;
                if (fault==23) {tick+=450; assert(nx_hid_watch_live(3)==1); tick+=400;}
                if (fault==24) nxBatteryReading.deciC=421;
                if (fault==25) ++nxPanView.notices;
                if (fault==26) nxBatteryInterrupted();
                if (fault==27) nxStagedAbort();
                if (fault==28) nxBatteryReading.percent=19;
                if (fault==29) --tick;
                if (fault==30) nxBatteryReading.usb=0;
                assert(!nx_hid_watch_live(3) && nxHidWatch.phase==nx_hid_watch::Lost);
                assert(!nxHidWatch.running() && s.connectorPackets==sent0);
                continue;
            }
            for (unsigned round=1;round<=128;++round) {
                for (unsigned n=0;!nxPortPending;++n) {
                    assert(n<40 && nx_hid_watch_live(3)==1);
                    tick+=125; pump(s);
                    if (s.gets%6) {
                        assert(s.gets%6==1 && !nxInputPending && !nxPortPending);
                        s.complete(); pump(s);
                    }
                }
                assert(nxHidWatch.phase==nx_hid_watch::PortWait && nxHidQueued);
                if (fault==18) {
                    assert(!nx_hid_watch_submit(0));
                    pump(s);
                    assert(!nxHidQueued && !nxPortPending && nx_hid_watch_live(3)==2 &&
                           nx_ucsi_start(0)==3 && s.connectorPackets==sent0);
                    const auto active=nxHidWatch;
                    for (unsigned reason=0;reason<14;++reason) {
                        nxHidWatch=active;
                        nx_hid_watch_end(4,true,reason);
                        assert(nxHidWatch.running());
                        nx_hid_watch_end(3,true,reason);
                        const auto expect=reason==1 || reason==9 || reason==11 || reason==12 ? reason : 10;
                        assert(nxHidWatch.phase==nx_hid_watch::Closed && nxHidWatch.reason==expect);
                        nxHidWatch=active;
                        nx_hid_watch_end(3,false,reason);
                        assert(nxHidWatch.reason==nx_hid_watch::Host);
                    }
                    break;
                }
                pump(s);
                if (fault==19) {
                    // Still-healthy clients cannot renew from an unanswered GET.
                    for (unsigned j=0;j<26 && nxHidWatch.running();++j) {
                        assert(nx_hid_watch_live(3)==1);
                        tick+=125; pump(s);
                    }
                    assert(!nx_hid_watch_live(3) && nxHidWatch.reason==nx_hid_watch::Aged);
                    break;
                }
                assert(nx_hid_watch_live(3)==1 && !nxHidQueued);
                read(ack); command(0x10012); read(status,fault==20 ? 0x202b0000u : 0x402b0000u);
                command(0x20004); read(ack);
                if (fault==20) {
                    assert(!nx_hid_watch_live(3) && !nxInputPending && s.inputs==2);
                    break;
                }
                assert(nxInputPending && nxHidQueued && nx_hid_watch_live(3)==1);
                pump(s);
                s.property(1,fault==21 ? 4734000 : 4802000,true); pump(s);
                if (fault==21) {
                    assert(!nx_hid_watch_live(3) && nxHidWatch.reason==nx_hid_watch::Supply);
                    // The client is stopped, the outstanding reply still drains.
                    s.property(3,1350000,true); pump(s);
                    assert(nxInputView.fresh(tick) && !nxHidWatch.running());
                    break;
                }
                assert(nx_hid_watch_live(3)==1);
                s.property(3,1044000,true); pump(s);
                assert(nx_hid_watch_live(3)==1 && nxHidWatch.rounds==round);
                assert(s.connectorPackets==sent0+round*5 && s.inputs==2+round*2 &&
                       nxHidWatch.port.generation==3+round && nxHidWatch.input.generation==1+round);
            }
            if (fault==17) {
                if (usbMux) {
                    assert(!nxAltReading.recent(tick) && nxHidWatch.paired && nxHidWatch.rounds==128);
                    assert(!nx_pipe::port(nxAltReading,nxPanView,nxPortView,tick));
                    if (scenario>=96) {
                        if (scenario==97) usb[13]^=1;
                        send(usb,sizeof usb);
                        assert(!nx_hid_watch_live(3) && nxHidWatch.phase==nx_hid_watch::Lost);
                        send(response,sizeof response);
                        assert(!nx_hid_watch_live(3));
                        continue;
                    }
                }
                assert(tick>200000 && s.gets>200 && !nx_hid_watch_submit(0) && nx_hid_watch_live(3)==2);
                nx_hid_watch_end(3,true,nx_hid_watch::Cancel);
                assert(!nx_hid_watch_live(3) && nx_hid_watch_text(line,sizeof line)>0 &&
                       strstr(line,"watch=closed") && strstr(line,"rounds=128"));
                assert(!nx_ucsi_start(1));
            }
            continue;
        }
        if (fault>=13) {
            // USB-A reinsertion, gen 5. The ACK+port doorbell can arrive
            // on either side of the WRITE_BUF receipt. Only a new GET can
            // tell us whether a second connector change is still pending.
            const bool beforeReceipt=fault<15, secondChange=(fault%2)==0;
            auto notify=[&](uint32_t cci) {
                uint8_t b[sizeof bell]; memcpy(b,bell,sizeof b);
                for (unsigned i=0;i<4;++i) b[12+i]=uint8_t(cci>>(8*i));
                send(b,sizeof b);
            };
            auto followUp=[&]() {
                assert(nx_ucsi_start(0)==2 && !nxPortView.status && !nxPortView.fresh(tick) &&
                       !nxPortView.contract.generation && !nx_host_input(5) && !nx_host_audit_input(5));
                cached("pd_cache=running");
                const unsigned packets=s.connectorPackets;
                tick+=99; pump(s); assert(s.connectorPackets==packets);
                ++tick; pump(s); assert(s.connectorPackets==packets+1);
                command(0x10012);
            };
            tick+=Sample::refreshMs; pump(s); s.complete(); pump(s);
            for (unsigned gen=3;gen<5;++gen) {
                assert(!nx_ucsi_start(1)); pump(s); read(ack); command(0x10012);
                read(status,0x202b0000); command(0x20004); read(ack);
                assert(nx_ucsi_start(0)==3 && nxPortView.generation==gen);
            }
            const unsigned start=s.connectorPackets;
            assert(!nx_ucsi_start(1)); pump(s); read(ack); command(0x10012);
            notify(2); notify(status|2); read(status|2,0x202b5a44);
            checkCommand(0x30004);
            if (beforeReceipt) notify(ack|2);
            send(write,sizeof write);
            if (!beforeReceipt) notify(ack|2);
            tick+=20; pump(s); read(ack|2);
            const auto &trace=nxPortView.trace;
            assert(trace.notify==3 && trace.reads==3 && trace.bellType==2 &&
                   trace.bellCci==(ack|2) && trace.cci==(ack|2));
            assert(nxPortView.events.indications==2 && nxPortView.events.confirmed==2);
            followUp();
            if (secondChange) {
                read(status|2,0x202b0800); command(0x30004); read(ack);
                followUp();
            }
            read(status,0x202b0000); command(0x20004);
            assert(!nxPortView.status && !nxPortView.contract.generation);
            read(ack);
            const auto &events=nxPortView.events;
            assert(s.connectorPackets==start+(secondChange ? 13u : 9u));
            assert(events.indications==2u+secondChange && events.confirmed==events.indications &&
                   events.lastGen==5 && events.lastStatus==(secondChange ? 0x202b0800u : 0x202b5a44u));
            assert(nx_ucsi_start(0)==3 && nxPortView.generation==5 && nxPortView.version==0x110 &&
                   nxPortView.status==0x202b0000 && nxPortView.fresh(tick));
            cached("rdo=1234567b bc=2 cap_gen=2",true);
            continue;
        }
        if (fault==12) {
            // 2aaa477 powered dock. The old connector ACK cannot revive
            // a PAN revoked by a later partner change (0x0800).
            uint8_t dp[32]={12,128,0,0,2,0,0,0,0x16,0,1,255,0,0,3};
            dp[20]=0xc4;
            auto interrupt=[&]() {
                ++tick; send(dp,sizeof dp); send(response,sizeof response);
                assert(nxPanView.confirmed==nxAltReading.events && !nxPanView.waiting);
            };
            interrupt();
            assert(!nxPortView.status && !nxAltReading.problem);
            cached("pd_cache=expired");
            tick+=Sample::refreshMs; pump(s); s.complete(); pump(s);
            assert(!nx_ucsi_start(1)); pump(s); read(ack|2); command(0x10012);
            read(status|2,0x406b0800); command(0x30004); read(ack);
            tick+=100; pump(s); command(0x10012);
            read(status,0x406b0000); command(0x20004); read(ack);
            assert(nx_ucsi_start(0)==3 && nxPortView.generation==3 && nxPortView.status==0x406b0000 &&
                   nxPortView.events.lastStatus==0x406b0800 && nxPortView.events.confirmed==2);
            assert(nxAltReading.problem==nx_alt::Sample::Change &&
                   nx_pan_cause_text(line,sizeof line)>0 &&
                   strstr(line,"events=1 reason=ucsi-read") &&
                   strstr(line,"gen=3 in_flight=1 cci=20000002"));
            interrupt();
            assert(!nxAltReading.irqChain && !nxPortView.status &&
                   nx_pan_cause_text(line,sizeof line)>0 && strstr(line,"events=2 reason=none"));
            tick+=Sample::refreshMs; pump(s); s.complete(); pump(s);
            assert(!nx_ucsi_start(1)); pump(s); read(ack); command(0x10012);
            read(status,0x406b0000); command(0x20004); read(ack);
            interrupt();
            assert(nxAltReading.irqChain && nxPortView.generation==4 && nxPortView.status==0x406b0000);
            // The next GET is queued but has not left the worker. Yielding
            // to another IRQ must not re-publish generation 4's role.
            const unsigned packets=s.connectorPackets;
            assert(!nx_ucsi_start(1));
            interrupt();
            assert(nx_ucsi_start(0)==3 && nxAltReading.irqChain && !nxPortPending &&
                   nxPortView.generation==4 && !nxPortView.status && s.connectorPackets==packets);
            cached("pd_cache=expired");
        }
        // Acknowledged changes invalidate the previous USB supply. Wait
        // for the normal refresh, perform a new GET, then two *later*
        // input measurements as on the phone. Never reuse an older pair.
        if (!fault) {
            assert(!nx_host_input(2) && !nx_host_audit_input(2));
            tick+=Sample::refreshMs; pump(s); s.complete(); pump(s);
            assert(nxBatteryReading.publishable() && !nx_host_input(2) && !nx_host_audit_input(2));
            assert(!nx_ucsi_start(1)); pump(s); read(ack); command(0x10012);
            read(status,0x402b0000); command(0x20004); read(ack);
            const auto denied=[]() {assert(!nx_host_input(3) && !nx_host_audit_input(3) && !guard.held);};
            assert(nxPortView.generation==3 && nxPortView.events.enabled);
            denied();
            cached("pd_cache=ready gen=3 version=0110 status=402b0000 age_ms=20 "
                   "rdo=1234567b bc=2 cap_gen=2",true);
            nxPanView.waiting=true;
            cached("pd_cache=pending");
            nxPanView.waiting=false;
            --nxPortView.contract.generation;
            cached("pd_cache=unavailable");
            ++nxPortView.contract.generation;
            assert(!nx_usb_input_submit()); pump(s);
            s.property(1,4802000,true); pump(s); denied();
            s.property(3,1044000,true); pump(s);
            assert(nx_host_input(3)==1 && !nx_host_input(2));
            assert(nx_host_audit_input(3)==1 && !nx_host_audit_input(2) && !nx_host_audit_input(0));
            const auto measured=nxInputView;
            const auto packets=s.connectorPackets, w=wakes, inputs=s.inputs;
            constexpr int limits[]={4499999,4500000,5500000,5500001,5600000,8502000,9500000,9500001};
            nxInputView.ua=0;
            for (const auto uv:limits) {
                nxInputView.uv=uv;
                assert(nx_host_input(3)==unsigned(uv>=4500000 && uv<=5500000));
                assert(nx_host_audit_input(3)==unsigned(uv>=4500000 && uv<=9500000));
            }
            nxInputView=measured; nxInputView.ua=-1; denied();
            nxInputView=measured; nxInputView.sampled=nxPortView.sampled; denied();
            nxInputView=measured; nxInputView.sampled=tick+1; denied();
            nxInputView=measured; nxInputView.phase=NxInputView::Expired; denied();
            nxInputView=measured; nxInputView.error=1; denied();
            nxInputView=measured; nxInputView.generation=0; denied();
            nxInputView=measured; nxPortView.status=0x202b0000; denied();
            nxPortView.status=0x402b5a44; denied();
            nxPortView.status=0x402b0000; assert(nx_host_input(3)==1 && nx_host_audit_input(3)==1);
            assert(!guard.held && s.connectorPackets==packets && s.inputs==inputs && wakes==w);

            // A new request withdraws the prior pair immediately. Deliver
            // the actual high-voltage dock values over the simulated wire.
            assert(!nx_usb_input_submit()); denied(); pump(s);
            s.property(1,8502000,true); pump(s); denied();
            s.property(3,1541000,true); pump(s);
            assert(!nx_host_input(3) && nx_host_audit_input(3)==2);
            const auto pd=nxInputView;
            nxInputView.ua=-1; denied(); nxInputView=pd;
            nxPortDiagnostic=true; denied(); nxPortDiagnostic=false;
            nxPortPending=1; denied(); nxPortPending=0;
            nxPortView.events.enabled=false; denied(); nxPortView.events.enabled=true;
            ++nxPortView.events.indications; denied(); --nxPortView.events.indications;
            nxPanView.waiting=true; denied(); nxPanView.waiting=false;
            const auto battery=nxBatteryReading;
            nxBatteryReading.usb=0; denied(); nxBatteryReading=battery;
            nxBatteryReading.sampledMs=tick+1; denied(); nxBatteryReading=battery;
            assert(!nx_host_input(3) && nx_host_audit_input(3)==2);
            const auto oldPan=nxPanView;
            const auto oldAlt=nxAltReading;
            nxPanView.notices=nxPanView.confirmed=271;
            nxAltReading.events=271;
            nxAltReading.received=nxPortView.sampled-10;
            nxAltReading.orientation=0; nxAltReading.svid=0xff01;
            nxAltReading.mux=3; nxAltReading.pin=4;
            nxPortView.status=0x406b0000;
            assert(!nx_host_input(3) && nx_host_audit_input(3)==2);
            nxInputView=measured;
            assert(nx_host_input(3)==1 && nx_host_audit_input(3)==1);
            nxAltReading.hpd=1; denied();
            nxAltReading.hpd=0; nxAltReading.irq=1; denied();
            nxAltReading.irq=0; --nxPanView.confirmed; denied();
            ++nxPanView.confirmed; nxPortView.status=0x406b0800; denied();
            nxPortView.status=0x406b0000; nxAltReading.received=nxPortView.sampled;
            denied();
            nxPanView=oldPan; nxAltReading=oldAlt; nxPortView.status=0x402b0000;
            // Distinct source-mode audit. Offline replay of a 27867a2
            // battery + GET + USBIN pair with a bus-powered hub. None
            // of these readings may authorize a live host request.
            const auto original=nxPortView;
            // fbbecf0 one-cable display, after the change-bearing GET.
            // The display observation never grants HID or host DMA.
            nxPortView.status=0x406b0000;
            nxPortView.trace.cci=0x20000000;
            nxPortView.events={true,true,1,6,6,0x406b0a44,2};
            nxPortView.events.capGen=2;
            nxPortView.contract={3,0x1304b12c,2};
            nxPanView.notices=nxPanView.confirmed=9;
            nxAltReading.events=9;
            nxAltReading.received=nxPortView.sampled-10;
            nxAltReading.mux=2; nxAltReading.pin=3; nxAltReading.orientation=0;
            nxAltReading.hpd=1; nxAltReading.svid=0xff01;
            nxBatteryReading={6,100,1,1,8745000,0,328,
                              nxPortView.sampled-200,nxPortView.sampled-10};
            nxInputView=measured;
            nxInputView.uv=4797000; nxInputView.ua=766000;
            const auto screenSample=[](bool allowed) {
                assert(nx_screen_audit_input(3)==unsigned(allowed) && !guard.held);
                assert(!nx_screen_audit_input(4) && !nx_screen_audit_input(2));
                assert(!nx_hid_input(3) && !nx_host_input(3) && !nx_host_audit_input(3));
            };
            screenSample(true);
            assert(nx_screen_hid_input(3)==1 && !nx_screen_hid_input(4) && !guard.held);
            {
                const auto irqBase=nxAltReading;
                assert(nx_aux_input(3)==1 && !nx_aux_input(4));
                nxAltReading.irq=1;
                assert(!nx_aux_input(3) && !nx_screen_hid_input(3));
                nxAltReading.received=nxPortView.sampled-80;
                assert(nx_aux_input(3)==1 && !nx_screen_hid_input(3) && !nx_screen_audit_input(3));
                for (unsigned j=0;j<16;++j) {
                    const auto prior=nxAltReading;
                    if (j==0) --nxAltReading.events;
                    if (j==1) nxAltReading.hpd=0;
                    if (j==2) nxAltReading.irq=2;
                    if (j==3) nxAltReading.pin=4;
                    if (j==4) nxAltReading.orientation=2;
                    if (j==5) nxAltReading.mux=3;
                    if (j==6) nxAltReading.svid=0;
                    if (j==7) ++nxAltReading.received;
                    if (j==8) nxAltReading.irqChain=true;
                    if (j==9) nxAltReading.irqSince=nxAltReading.received;
                    if (j==10) nxAltReading.problem=nx_alt::Sample::Change;
                    if (j==11) nxAltReading.listening=false;
                    if (j==12) nxAltReading.received=nxPortView.sampled;
                    if (j==13) nxAltReading.hpd=2;
                    if (j==14) nxAltReading.received=0;
                    if (j==15) {nxAltReading.irqChain=true;nxAltReading.irqSince=tick;}
                    assert(!nx_aux_input(3) && !nx_screen_hid_input(3) && !nx_dpair_input(3) && !guard.held);
                    nxAltReading=prior;
                }
                nxAltReading.irqChain=true;
                nxAltReading.irqSince=nxAltReading.received-1;
                assert(nx_aux_input(3)==1 && !nx_screen_hid_input(3));
                nxAltReading.irq=0;
                assert(nx_aux_input(3)==1 && !nx_screen_hid_input(3));
                nxInputView.uv=4734000; assert(!nx_aux_input(3)); nxInputView.uv=4797000;
                ++nxPanView.notices; assert(!nx_aux_input(3)); --nxPanView.notices;
                nxAltReading=irqBase;
            }
            {
                assert(!nx_dpair_input(3));
                const auto saveTick=tick;
                const auto savePort=nxPortView;
                const auto saveInput=nxInputView;
                const auto saveBattery=nxBatteryReading;
                tick+=4100000;
                nxPortView.sampled+=4100000;
                nxInputView.sampled+=4100000;
                nxBatteryReading.completedMs+=4100000;
                nxBatteryReading.sampledMs+=4100000;
                nxAltReading.hpd=0;
                assert(!nx_screen_hid_input(3) && nx_dpair_input(3)==1);
                assert(!nx_dpair_input(4) && !nx_dpair_input(2));
                nxPortView.contract.rdo^=1u<<25;
                assert(!nx_dpair_input(3));
                nxPortView.contract.rdo^=1u<<25;
                nxInputView.uv=4652000; assert(!nx_dpair_input(3));
                nxInputView.uv=4798000; assert(nx_dpair_input(3)==1);
                nxPortPending=1; assert(!nx_dpair_input(3)); nxPortPending=0;
                nxInputPending=true; assert(!nx_dpair_input(3)); nxInputPending=false;
                ++nxPanView.notices; assert(!nx_dpair_input(3)); --nxPanView.notices;
                nxAltReading.hpd=1; assert(nx_dpair_input(3)==1 && !nx_screen_hid_input(3));
                ++nxPortView.events.indications; assert(!nx_dpair_input(3));
                tick=saveTick; nxPortView=savePort; nxInputView=saveInput; nxBatteryReading=saveBattery;
                assert(!nx_dpair_input(3) && !guard.held);
            }
            const int screenUv[]={4652000,4749999,4750000,4797000,5250000,5250001,8502000};
            for (const auto uv:screenUv) {
                nxInputView.uv=uv;
                assert(nx_screen_hid_input(3)==unsigned(uv>=4750000 && uv<=5250000));
            }
            nxInputView=measured; nxInputView.uv=4797000;
            nxAltReading.hpd=0; assert(!nx_screen_hid_input(3)); nxAltReading.hpd=1;
            nxAltReading.irq=1; assert(!nx_screen_hid_input(3)); nxAltReading.irq=0;
            nxAltReading.pin=4; nxAltReading.mux=3;
            assert(nx_screen_hid_input(3)==1 && nx_aux_input(3)==1 && !nx_ss_input(3));
            nxPortView.contract.rdo^=1u<<25;assert(!nx_screen_hid_input(3) && !nx_aux_input(3));
            nxPortView.contract.rdo^=1u<<25;
            nxAltReading.irq=1; assert(!nx_screen_hid_input(3) && !nx_aux_input(3));
            nxAltReading.irq=0;
            nxAltReading.pin=6;assert(!nx_screen_hid_input(3));
            nxAltReading.pin=3; nxAltReading.mux=2;
            nxBatteryReading.deciC=421; assert(!nx_screen_hid_input(3)); nxBatteryReading.deciC=328;
            nxBatteryReading.percent=19; assert(!nx_screen_hid_input(3)); nxBatteryReading.percent=100;
            nxInputPending=true; assert(!nx_screen_hid_input(3)); nxInputPending=false;
            --nxPanView.confirmed; assert(!nx_screen_hid_input(3)); ++nxPanView.confirmed;
            assert(nx_screen_hid_input(3)==1);
            nxAltReading.withdraw(nx_alt::Sample::Change);
            assert(!nx_screen_hid_input(3));
            screenSample(true);
            for (const auto uv:limits) {
                nxInputView.uv=uv; screenSample(uv>=4500000 && uv<=9500000);
            }
            nxInputView.uv=4652000; screenSample(true);
            ++nxPanView.notices; screenSample(false); --nxPanView.notices;
            nxPanView.waiting=true; screenSample(false); nxPanView.waiting=false;
            nxInputPending=true; screenSample(false); nxInputPending=false;
            nxPortPending=1; screenSample(false); nxPortPending=0;
            nxPortView.trace.cci=0x20000002; screenSample(false); nxPortView.trace.cci=0x20000000;
            ++nxPortView.events.lastGen; screenSample(false); --nxPortView.events.lastGen;
            ++nxPortView.events.indications; screenSample(false); --nxPortView.events.indications;
            nxPortView.status|=4; screenSample(false); nxPortView.status&=~4u;
            nxPortView.contract.rdo=0; screenSample(false); nxPortView.contract.rdo=0x1304b12c;
            nxBatteryReading.deciC=421; screenSample(false); nxBatteryReading.deciC=328;
            nxInputView.sampled=nxPortView.sampled; screenSample(false);
            nxPanView=oldPan; nxAltReading=oldAlt; nxBatteryReading=battery;
            nxPortView=original;
            nxPortView.status=0x403d0000;
            nxPortView.events.lastStatus=0x403d5804;
            nxPortView.contract={3,0,0};
            nxInputView=measured;
            nxInputView.uv=5084000;
            nxInputView.ua=0;
            nxBatteryReading={6,85,0,2,8297000,-250000,302,
                              nxPortView.sampled-200,nxPortView.sampled-10};
            const auto liveSource=nxBatteryReading;
            assert(!nx_host_input(3) && nx_host_audit_input(3)==1 && !guard.held);
            assert(nx_hid_input(3)==1 && !nx_hid_input(4) && !guard.held);
            nxBatteryReading.deciC=421; assert(!nx_hid_input(3));
            nxBatteryReading=liveSource; nxBatteryReading.percent=19; assert(!nx_hid_input(3));
            nxBatteryReading=liveSource;
            assert(!nx_host_audit_input(2) && !nx_host_audit_input(4));
            for (const auto uv:limits) {
                nxInputView.uv=uv;
                assert(nx_hid_input(3)==unsigned(uv>=4750000 && uv<=5250000));
                assert(!nx_host_input(3) &&
                       nx_host_audit_input(3)==unsigned(uv>=4500000 && uv<=5500000));
            }
            nxInputView.uv=27000; denied();
            nxInputView.uv=5084000;
            nxInputView.ua=1; denied(); nxInputView.ua=0;
            nxPortView.contract.rdo=1; denied(); nxPortView.contract.rdo=0;
            nxInputPending=true; denied(); nxInputPending=false;
            nxPortPending=1; denied(); nxPortPending=0;
            nxAltReading.irqChain=true; denied(); nxAltReading=oldAlt;
            nxPanView.notices=nxPanView.confirmed=1; denied(); nxPanView=oldPan;
            nxAltReading.events=1; denied(); nxAltReading=oldAlt;
            nxBatteryReading=battery; denied();
            nxBatteryReading=liveSource;
            nxBatteryReading.completedMs=nxPortView.sampled+1; denied();
            nxBatteryReading=liveSource;
            nxInputView.sampled=nxPortView.sampled; denied();
            nxBatteryReading=battery; nxPortView=original;
            nxInputView=pd;
            tick+=4000; denied();
            cached("pd_cache=expired");
        }
    }
}

static void stagedPan() {
    for (unsigned fault=0;fault<16;++fault) {
        Integration s(2);
        reset(s);
        nxGlinkState=NxActive;
        nxBatteryLock=&guard;
        s.notify(initialUp); s.complete(); pump(s);
        nx_alt::Sample alt{};
        NxPan::View pan{};
        nx_ucsi::View port{};
        uint64_t at=0;
        auto snapshot=[&]() {return nx_port_evidence(&alt,&pan,&port,&at);};
        assert(!snapshot() && nx_pan_submit()<0);
        auto remote=[&](const uint8_t *p,unsigned n) {
            assert(!qcom_glink_send(&s.remote,s.pmic,p,n)); pump(s);
        };
        auto get=[&](uint32_t status) {
            assert(!nx_ucsi_start(1) && nx_pan_submit()<0 && !snapshot());
            pump(s);
            uint8_t read[64]={0x0b,0x80,0,0,1,0,0,0,0x11,0,0,0,0x10,1};
            const uint8_t write[16]={0x0b,0x80,0,0,1,0,0,0,0x12};
            remote(read,sizeof read);
            remote(write,sizeof write); tick+=20; pump(s);
            read[17]=9; read[19]=0x80;
            for (unsigned i=0;i<4;++i) read[28+i]=uint8_t(status>>(8*i));
            remote(read,sizeof read);
            remote(write,sizeof write); tick+=20; pump(s);
            read[17]=0; read[19]=0x20;
            remote(read,sizeof read);
            assert(nx_ucsi_start(0)==NxComplete && snapshot() && port.status==status && at==tick);
        };
        get(0x20290000);
        assert(!s.enables && !s.acks && !pan.notices && !alt.events && !nxPanPending);
        if (fault==1) tick=4000;
        if (fault==2) nxPortDiagnostic=true;
        if (fault==3) nxExpectedPort++;
        if (fault>=1 && fault<=3) {
            assert(nx_pan_submit()<0 && !nxPanPending); pump(s);
            assert(!s.enables); continue;
        }
        if (fault==11) {
            nxBatteryReading.status=0;
            assert(nx_pan_submit()<0 && !nxPanPending);
            pump(s); assert(!s.enables);
        }
        assert(!nx_pan_submit() && nxPanPending && !snapshot() && !s.enables);
        assert(nx_pan_submit()<0 && nx_ucsi_start(1)<0 && nx_usb_input_submit()<0);
        if (fault==4) tick+=1000;
        if (fault==5) nxSmp2pPaused=true;
        if (fault==6) nxStagedAbort();
        if (fault==9) workerDelay=1000;
        if (fault==10) {
            auto &intent=s.apps.channel[0].remote[0];
            assert(intent.valid && !intent.busy);
            intent.busy=1; pump(s);
            assert(!s.enables && nxPanView.state==NxPan::Off);
            intent.busy=0; tick+=1000;
        }
        if (fault==11) {
            nxBatteryReading.status=0;
            nxPortService(); s.pump();
            assert(!s.enables && !nxPanPending); continue;
        }
        pump(s);
        if ((fault>=4 && fault<=6) || fault==9 || fault==10) {
            assert(!s.enables && !nxPanPending); continue;
        }
        assert(s.enables==1 && !snapshot() && nx_ucsi_start(1)<0);
        uint8_t response[16]={0x0c,0x80,0,0,1,0,0,0,0x15};
        if (fault==7) response[12]=1;
        if (fault==8) tick+=NxPan::timeoutMs;
        remote(response,sizeof response);
        if (fault==7 || fault==8) {
            assert(nxPanView.state==NxPan::Failed && nx_pan_submit()<0 && nx_ucsi_start(1)<0);
            assert(!snapshot() && !s.acks && s.enables==1); continue;
        }
        assert(snapshot() && pan.state==NxPan::Listening && nx_pan_submit()<0);
        const uint8_t usb[32]={0x0c,0x80,0,0,2,0,0,0,0x16,0,0,0,0,1,1};
        remote(usb,sizeof usb);
        assert(!snapshot() && s.acks==1 && nx_ucsi_start(1)<0 && nx_power_sensor_submit(8)<0);
        remote(response,sizeof response);
        assert(!snapshot() && pan.confirmed==1 && pan.notices==1 && !pan.waiting);
        ++tick;
        get(0x402b0000);
        const auto route=nx_qmp::Route::select(alt,pan,port,false,at);
        assert(route.consistent() && route.data==nx_qmp::Data::Host && !route.source &&
               route.reverse && route.usb3() && route.generation==2 && route.event==1);
        assert(s.enables==1 && s.acks==1 && s.connectorPackets==10 && !s.inputs && !s.powerReads);
        if (fault>=12) {
            ++tick;
            // Queue against a settled view, then receive another same-
            // direction event in poll(), before the worker takes the slot.
            if (fault==13) assert(!nx_usb_input_submit());
            else if (fault==14) assert(!nx_power_sensor_submit(8));
            else assert(!nx_ucsi_start(1));
            if (fault==15) {
                remote(response,sizeof response); // unsolicited PAN reply
                assert(nxPanView.state==NxPan::Failed && nx_ucsi_start(0)==NxFailed);
                assert(s.acks==1 && s.connectorPackets==10 && !s.inputs && !s.powerReads);
                continue;
            }
            remote(usb,sizeof usb);
            assert(nxPanView.waiting && s.acks==2 && nx_ucsi_start(0)==NxComplete &&
                   nx_ucsi_start(1)<0 && !snapshot() && !nxPortPending && !nxPortView.status &&
                   nxPortView.generation==2 && s.connectorPackets==10 && !s.inputs && !s.powerReads);
            remote(response,sizeof response);
            assert(!snapshot() && pan.confirmed==2 && pan.notices==2 && !pan.waiting &&
                   s.connectorPackets==10 && !s.inputs && !s.powerReads);
            ++tick;
            get(0x402b0000);
            assert(s.connectorPackets==15 && port.generation==3 && alt.events==2);
        }
    }
}

static void connector() {
    for (unsigned fault=0;fault<7;++fault) {
        Integration s(2);
        reset(s);
        staged=false;
        assert(nx_glink_start(1)==-ENOTSUP && nx_ucsi_start(1)==-ENOTSUP);
        staged=true;
        assert(nx_glink_start(2)==-EINVAL && nx_ucsi_start(-1)==-EINVAL);
        nxGlinkState=NxActive;
        nxBatteryLock=&guard;
        s.notify(initialUp);
        if (fault==4) tick+=Sample::requestMs;
        else s.complete();
        pump(s);
        assert(nx_glink_start(0)==3 && nx_ucsi_start(0)==1 && !s.connectorPackets);
        assert(nxPortView.phase==nx_ucsi::View::Idle && nxCanReadPort(tick));
        assert(nxPortDiagnostic==(fault==4));
        assert(nx_ucsi_submit()==-ENOTSUP && nx_pan_submit()==-ENOTSUP && nx_sensors_submit()==-ENOTSUP);
        if (fault==4) assert(nx_usb_input_submit()==-ENOTSUP && nx_power_sensor_submit(8)==-ENOTSUP);
        awake=false;
        assert(nx_ucsi_start(1)<0 && !nxPortPending);
        awake=true;
        if (fault==4) assert(nx_ucsi_start(5)==-ENOTSUP && !nxPortPending);
        const int request=fault==5 ? 5 : 1;
        assert(!nx_ucsi_start(request) && nx_ucsi_start(0)==2 && nx_ucsi_start(1)==-EBUSY);
        assert(nx_ucsi_start(5)==-EBUSY && nxPortPending==unsigned(request));
        assert(!s.connectorPackets && nxPortPending && wakes==1);
        if (fault==1) tick+=1000;
        if (fault==2) nxStagedAbort();
        if (fault==6) workerDelay=1000;
        pump(s);
        if (fault==1 || fault==6) {
            assert(nx_ucsi_start(0)==1 && !s.connectorPackets && !nxPortPending && !nxPortUnsent);
            pump(s);
            assert(nx_ucsi_start(0)==1 && !s.connectorPackets && !nxPortView.generation);
            assert(!nx_ucsi_start(1) && nx_ucsi_start(1)==-EBUSY);
            pump(s);
        }
        if (fault==2) {
            assert(nx_ucsi_start(0)==4 && nx_ucsi_start(1)<0 && !s.connectorPackets);
            continue;
        }
        assert(nx_ucsi_start(0)==2 && s.connectorPackets==1 && s.connectorBytes==12);
        if (fault==3) {
            tick+=nx_ucsi::Query::budgetMs;
            pump(s);
            assert(nx_ucsi_start(0)==4 && nx_ucsi_start(1)<0 && s.connectorPackets==1);
            continue;
        }
        auto remote=[&](const uint8_t *frame,unsigned size) {
            assert(!qcom_glink_send(&s.remote,s.pmic,frame,size)); pump(s);
        };
        uint8_t read[64]={0x0b,0x80,0,0,1,0,0,0,0x11,0,0,0,0x10,1};
        uint8_t ack[16]={0x0b,0x80,0,0,1,0,0,0,0x12};
        remote(read,sizeof read);
        if (fault==5) {
            assert(s.connectorBytes==64 && s.connectorPacket[20]==5 &&
                   s.connectorPacket[22]==1 && s.connectorPacket[23]==0x80);
            remote(ack,sizeof ack); tick+=20; pump(s);
            read[19]=0x80;
            remote(read,sizeof read);
            assert(s.connectorPacket[20]==4 && s.connectorPacket[22]==2 && !s.connectorPacket[23]);
            remote(ack,sizeof ack); tick+=20; pump(s);
            read[19]=0x20;
            remote(read,sizeof read);
            assert(!nxPortView.status && nx_ucsi_start(0)==2);
        }
        assert(s.connectorBytes==64 && s.connectorPacket[20]==0x12 && s.connectorPacket[22]==1);
        remote(ack,sizeof ack); tick+=20; pump(s);
        read[17]=9; read[19]=0x80; read[30]=0x2b; read[31]=0x40;
        remote(read,sizeof read);
        assert(s.connectorBytes==64 && s.connectorPacket[20]==4 && s.connectorPacket[22]==2);
        remote(ack,sizeof ack); tick+=20; pump(s);
        assert(nx_ucsi_start(0)==2);
        read[17]=0; read[19]=0x20;
        remote(read,sizeof read);
        assert(nx_ucsi_start(0)==3 && nxPortView.generation==1 && nxPortView.status==0x402b0000);
        const unsigned packets=fault==5 ? 9 : 5;
        assert(s.connectorPackets==packets && !s.inputs && !s.powerReads && !s.enables && !s.sensorsOpened);
        if (fault==5) {
            assert(!nx_power_sensor_submit(7) && nx_ucsi_start(1)<0);
            pump(s);
            assert(s.powerReads==1 && s.powerOp==0x32 && s.powerId==15);
            s.property(15,1,true); pump(s);
            assert(nxPowerView.fresh(tick) && nxPowerView.raw==1 && nx_ucsi_start(0)==NxComplete);
        }
        assert(nx_ucsi_start(5)==-ENOTSUP && !nxPortPending);
        assert(!nx_ucsi_start(1) && nx_ucsi_start(0)==2);
        tick+=1000;
        pump(s);
        // A second missed local window must not expose the last role.
        assert(nx_ucsi_start(0)==1 && !nxPortView.fresh(tick) && nxPortView.generation==1 &&
               nxPortView.phase==nx_ucsi::View::Expired && !nxPortView.status && s.connectorPackets==packets);
        assert(nx_ucsi_start(5)==-ENOTSUP && !nxPortPending);
        assert(!nx_ucsi_start(1));
        pump(s);
        assert(nx_ucsi_start(0)==2 && nxPortView.generation==2 && s.connectorPackets==packets+1);
        tick+=nx_ucsi::Query::budgetMs;
        pump(s);
        assert(nx_ucsi_start(0)==4 && nx_ucsi_start(1)<0 && s.connectorPackets==packets+1);
    }
}
} // namespace bridge
} // namespace

int main() {
    batteryBasics();
    bridge::boundaries();
    bridge::missedWindowFaults();
    bridge::stagedPmic();
    bridge::stagedCycles();
    bridge::registerConnector();
    bridge::stagedPan();
    bridge::connector();
}
