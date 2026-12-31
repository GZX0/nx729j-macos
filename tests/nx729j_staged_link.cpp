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
    nxPortView={}; nxInputView={}; nxPowerView={}; nxSensorsView={};
    nxPanView={}; nxTrialView={};
    nxPortDiagnostic=nxPortPending=nxInputPending=nxSensorsPending=nxPanPending=false;
    nxPortUnsent=false;
    nxTrialPending=nxPowerPending=nxExpectedPort=0;
    opens=pass=wakes=nxGlinkState=nxUcsiState=0;
    nxPortRequestedAt=nxPortVerifiedAt=0;
    assert(!guard.held && !s.connectorPackets);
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
    bridge::stagedPan();
    bridge::connector();
}
