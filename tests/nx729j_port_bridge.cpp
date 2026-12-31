// SPDX-License-Identifier: BSD-2-Clause-Patent
// Production port observer with synthetic mappings, SPMI and UCSI.
#include "NxUsbSense.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

using IOOptionBits=unsigned;
constexpr unsigned kIOMapInhibitCache=1, kIOMapReadOnly=2;
constexpr unsigned kSpmiCore=1, kSpmiCnfg=2, kSpmiObs=3, kTlmm=0xf100000;
enum Fault { Ok, Reversed, Unmapped, Short, Misaligned, Asleep, NoPowerHook, SleepDuring, DmaLoss,
             FlipDuring, DpInUse, Offline, NoTouch, FailedCore, FailedConfig, FailedObs };
static Fault fault;
enum Plug { Computer, PoweredHub, Source };
static Plug plug=Computer;
static uint32_t connectorWord=0x406b0000,connectorGen=42;
static bool noPanEvents;
enum DpFault { Stable, AckWait, UcsiAck, PanOld, UcsiOld, Edge, Irq, WrongDirection, Busy,
               Withdrawn, WithdrawnOld, ForeignRx };
static DpFault dpFault;
static unsigned dpAssignment,dpHpd;
static unsigned sampleCount() {return plug==Source ? 18u : 16u;}
static unsigned stopAt;
static unsigned nxWcnStackStarted=1, mapped, samples, requested;
static uint32_t pin[2], core[0x3000/4], config[0x4000/4], observer[0x6000/4];
static bool awake;
static bool (*nx_ac_awake)();
static auto nx_ac_profile=+[](){return true;};
static bool nx_touch_supply_ready(){return fault!=NoTouch;}
namespace nx_online { bool selected(){return false;} bool allowed(){return false;} }
namespace nx_wcn_dma { bool ready(){return fault!=DmaLoss || samples<stopAt;} }
static bool PE_parse_boot_argn(const char *key,unsigned *v,unsigned size) {
    assert(size==sizeof *v && (!strcmp(key,"wifi") || !strcmp(key,"usb")));
    *v=!strcmp(key,"wifi") ? 5u : 0u;
    return true;
}
static bool PE_parse_boot_arg_str(const char *key,char *v,unsigned size) {
    assert(!strcmp(key,"dp") && size>=2);
    *v=fault==DpInUse ? '1' : '0';
    v[1]=0;
    return true;
}
static auto nx_ucsi_connection=+[](uint32_t *gen,uint32_t *status) {
    *gen=connectorGen; *status=connectorWord;
    return fault!=Offline;
};
static bool (*qcom_ucsi_connection)(uint32_t *,uint32_t *);
static bool (*sheng_dp_is_active)();

struct Map {
    unsigned length;
    unsigned getLength() const {return length;}
} maps[4];
static unsigned badMap=4, badKind;
struct Window {Map *map; volatile uint32_t *va;};
static bool mapWindow(Window &w,uint64_t base,uint64_t size,IOOptionBits mode) {
    constexpr unsigned bases[]={kSpmiCore,kSpmiCnfg,kSpmiObs,0xf10b000};
    constexpr unsigned sizes[]={0x3000,0x4000,0x6000,0x100};
    const unsigned i=requested++;
    assert(i<4 && base==bases[i] && size==sizes[i]);
    assert(mode==(kIOMapInhibitCache | (i==2 ? 0u : kIOMapReadOnly)));
    assert(i!=3 || (awake && fault!=NoTouch && fault!=DpInUse));
    // IOKit may return a map with no VA. The caller must release it too.
    w.map=&maps[mapped++];
    w.map->length=unsigned(size)-(i==3 && fault==Short);
    if ((i<3 && int(fault)==FailedCore+int(i)) || (i==3 && fault==Unmapped)) return false;
    uint32_t *pages[]={core,config,observer,pin};
    w.va=reinterpret_cast<uint32_t *>(uintptr_t(pages[i])+(i==3 && fault==Misaligned));
    if (i==badMap) {
        if (badKind==1) --w.map->length;
        if (badKind==2) w.va=nullptr;
        if (badKind==3) w.va=reinterpret_cast<uint32_t *>(uintptr_t(w.va)+1);
        if (badKind==4) w.va=reinterpret_cast<uint32_t *>(UINTPTR_MAX-3);
        if (badKind==5) awake=false;
    }
    return true;
}
static void release(Window &w) {
    if (w.map) {assert(mapped && w.map==&maps[mapped-1]); --mapped;}
    w={};
}
// Only replace the byte transaction. Keep the real SPMI channel validation,
// guard, power checks and both passes through the PMIC status registers.
static int dock(volatile uint32_t *obs,const br_arbiter *,int apid,uint8_t reg,
                uint8_t *value,uint32_t *failure) {
    constexpr uint8_t regs[]={4,5,4,5,11,6,10,11};
    // Source mode also reads SRC_STATUS (Rd) before each SM_STATUS.
    constexpr uint8_t sourceRegs[]={4,5,4,5,11,6,8,10,11};
    constexpr uint8_t bytes[][9]={
        {0x51,0x47,2,0xae,0xab,8,0x19,0xab},
        {0x51,0x47,2,0xae,0x29,2,0x39,0x29},
        {0x51,0x47,2,0xae,0x69,0,8,0x19,0x69}
    };
    assert(obs==observer && mapped>=3 && samples<sampleCount() && awake && nx_wcn_dma::ready());
    const unsigned i=samples++%(sampleCount()/2);
    assert(apid==(i<2 ? 0 : 767) && reg==(plug==Source ? sourceRegs[i] : regs[i]));
    *value=bytes[plug][i];
    if (dpAssignment && reg==11) *value=pin[1] ? 0xab : 0xa9;
    *failure=0;
    if (fault==SleepDuring && samples==stopAt) awake=false;
    if (fault==FlipDuring) pin[1]=0;
    return 0;
}
#define br_read8_status dock
#include "NxTypeC.h"
#undef br_read8_status
#include "NxHostPath.h"
#include "NxDisplayUsb.h"
static uint64_t pBootNs() { return 290000000; }
#include "NxDpUsbEvidence.h"
static unsigned evidenceStep, evidenceFault;
static auto nx_port_evidence=+[](nx_alt::Sample *alt,nx_alt::Subscription::View *pan,
                                  nx_ucsi::View *port,uint64_t *at) {
    const bool second=samples==sampleCount();
    if (evidenceFault || dpAssignment) {
        assert(samples==0 || second);
        assert(evidenceStep++==unsigned(second));
    }
    *at=second?300:290;
    alt->listening=true;
    pan->state=nx_alt::Subscription::Listening;
    if (!noPanEvents) {
        alt->received=100; alt->events=1;
        alt->mux=1; alt->orientation=1;
        pan->notices=pan->confirmed=1;
    }
    *port={nx_ucsi::View::Ready,connectorGen,connectorWord,0x110,0,200};
    if (dpAssignment) {
        port->events={true,true,1,2,2,connectorWord|0x5a44,connectorGen-1,0,2,2};
        port->contract={connectorGen,0x12340000,2};
        alt->svid=0xff01; alt->pin=dpAssignment; alt->mux=dpAssignment==3 ? 2 : 3;
        alt->orientation=pin[1]^(dpFault==WrongDirection);
        alt->hpd=dpHpd;
        if (dpFault==PanOld) { *at+=29800; port->sampled+=29800; }
        if (dpFault==UcsiOld) *at+=3900;
        if (dpFault==Withdrawn || dpFault==WithdrawnOld || dpFault==ForeignRx) {
            // The CCI at t=4177 invalidated the t=100 PAN. Gen 8 then
            // completed at t=4180 with no new assignment from the monitor.
            uint8_t msg[32]={12,128,0,0,2,0,0,0,0x16,0,1,255};
            msg[13]=alt->orientation; msg[14]=alt->mux; msg[20]=alt->pin|0x40;
            pan->rx.accepted=alt->events=8;
            assert(pan->rx.indication(msg,sizeof msg,100,true)==nx_alt::PanRx::Port0);
            assert(alt->observe(msg,sizeof msg,100));
            pan->notices=pan->confirmed=9;
            alt->withdraw(nx_alt::Sample::Change);
            const uint64_t delay=dpFault==WithdrawnOld ? 25900 : 0;
            port->sampled=4180+delay; *at=(second ? 4200 : 4190)+delay;
            if (dpFault==ForeignRx) {
                msg[12]=1;
                assert(pan->rx.indication(msg,sizeof msg,4178,true)==nx_alt::PanRx::Foreign);
            }
        }
        if (second) {
            if (dpFault==Busy) return false;
            if (dpFault==AckWait) pan->waiting=true;
            if (dpFault==UcsiAck) --port->events.confirmed;
            if (dpFault==Irq) alt->irq=1;
            if (dpFault==Edge) {
                alt->hpd^=1; ++alt->events; ++pan->notices; ++pan->confirmed;
                alt->received=290; port->phase=nx_ucsi::View::Expired;
            }
        }
        return port->fresh(*at);
    }
    if (second && evidenceFault==1) ++alt->events;
    if (second && evidenceFault==2) ++port->generation;
    if (second && evidenceFault==3) *at=289;
    if (second && evidenceFault==4) *at=1290;
    return !(second && evidenceFault==5);
};
uint32_t nx_usb::ObserverGuard::state=0;
#include "nx_port_impl.inc"

static void displayBridge() {
    plug=PoweredHub;
    char line[512]={};
    const auto run=[&](unsigned capacity) {
        requested=samples=evidenceStep=0;
        const int n=nx_port_status(line,capacity);
        assert(!mapped && requested==4 && samples==16 && evidenceStep==2);
        if (n>0) assert(unsigned(n)==strlen(line) && unsigned(n)<capacity);
        else assert(n<0 && !line[0]);
        return n;
    };
    for (dpAssignment=3;dpAssignment<=4;++dpAssignment)
    for (dpHpd=0;dpHpd<=1;++dpHpd)
    for (pin[1]=0;pin[1]<=1;++pin[1]) {
        const int n=run(sizeof line);
        assert(n>0 && strstr(line,"ucsi=1/406b0000"));
        assert(strstr(line,pin[1] ? "cc=cc2" : "cc=cc1"));
        assert(strstr(line,pin[1] ? "misc=ab" : "misc=a9"));
        assert(strstr(line,dpAssignment==3 ? " path=pd-host gate=ok usb2=1 usb3=0 dp_sig=" :
                                            " path=pd-host gate=ok usb2=1 usb3=1 dp_sig="));
        assert(strstr(line,dpHpd ? " dp_sig=high " : " dp_sig=low "));
        assert(strstr(line,dpAssignment==3 ? " dp_pin=c dp_dpair=independent dp_ss=occupied" :
                                            " dp_pin=d dp_dpair=independent dp_ss=shared"));
        assert(run(unsigned(n))<0 && run(unsigned(n)+1)==n);
    }
    dpAssignment=3; dpHpd=pin[1]=1;
    const struct {DpFault fault; const char *signal;} cases[]={
        {AckWait,"pan-ack"}, {UcsiAck,"ucsi-ack"}, {PanOld,"pan-expired"}, {UcsiOld,"ucsi-expired"},
        {Edge,"edge"}, {Irq,"irq"}, {WrongDirection,"contact"}, {Busy,"pending"}
    };
    for (const auto &c:cases) {
        dpFault=c.fault;
        assert(run(sizeof line)>0);
        const auto *suffix=strstr(line," dp_sig=");
        assert(suffix && !strncmp(suffix+8,c.signal,strlen(c.signal)));
        assert(!strcmp(suffix+8+strlen(c.signal)," dp_pin=unknown dp_dpair=unknown dp_ss=unknown"));
    }
    connectorGen=8;
    for (dpAssignment=3;dpAssignment<=4;++dpAssignment)
    for (pin[1]=0;pin[1]<=1;++pin[1]) {
        for (unsigned stale=0;stale<=1;++stale) {
            dpFault=stale ? WithdrawnOld : Withdrawn;
            const int n=run(sizeof line);
            assert(n>0 && strstr(line,"ucsi_gen=8 path=blocked gate=alt usb2=0 usb3=0"));
            assert(strstr(line,stale ? " dp_sig=pan-expired " : " dp_sig=pan-invalid "));
            assert(strstr(line," dp_pin=unknown dp_dpair=unknown dp_ss=unknown"));
            assert(run(unsigned(n))<0 && run(unsigned(n)+1)==n);
        }
        dpFault=ForeignRx;
        assert(run(sizeof line)>0 && !strstr(line," dp_sig="));
        dpFault=Withdrawn; connectorWord=0x402b0000;
        assert(run(sizeof line)>0 && !strstr(line," dp_sig="));
        connectorWord=0x406b0000;
    }
    connectorGen=42; pin[1]=1;
    dpAssignment=0; dpFault=Stable; plug=Computer;
}

static void noEventBridge() {
    // A quiet subscription can supply no SuperSpeed or DP evidence.
    // Exercise the production formatter and the same two-pass observer.
    noPanEvents=true;
    const struct {Plug plug; uint32_t status; const char *path;} cases[]={
        {Computer,0x202b0000," path=device gate=usb2-only usb2=1 usb3=0"},
        {PoweredHub,0x402b0000," path=pd-host gate=usb2-only usb2=1 usb3=0"},
        {Source,0x40390000," path=source-host gate=usb2-only usb2=1 usb3=0"}
    };
    for (const auto &c:cases) {
        plug=c.plug;
        pin[1]=plug==Computer;
        connectorWord=c.status;
        for (evidenceFault=0;evidenceFault<=5;++evidenceFault) {
            requested=samples=evidenceStep=0;
            char line[512]={};
            const int n=nx_port_status(line,sizeof line);
            assert(n>0 && unsigned(n)==strlen(line) && !mapped && requested==4 && samples==sampleCount());
            assert(strstr(line,"dp=inactive") && strstr(line,"cc_match=1 ucsi_gen=42"));
            if (!evidenceFault) {
                assert(strstr(line,c.path) && strlen(strstr(line,c.path))==strlen(c.path));
                assert(strstr(line,plug==Computer ? "data=device" : "data=host"));
            }
            else assert(evidenceStep==2 && strstr(line," path=blocked gate=") && strstr(line," usb2=0 usb3=0"));
            requested=samples=evidenceStep=0;
            assert(nx_port_status(line,unsigned(n))<0 && !line[0] && !mapped);
        }
        evidenceFault=0;
        // In particular, 202b5a44 and 402b5a44 still carry changes.
        constexpr uint32_t flags[]={0x5a44,1,1u<<22};
        for (const auto flag:flags) {
            connectorWord=c.status|flag;
            requested=samples=0;
            char line[512]={};
            assert(nx_port_status(line,sizeof line)>0 && !mapped && samples==sampleCount());
            assert(strstr(line," path=blocked gate=") && strstr(line," usb2=0 usb3=0"));
            if (flag==0x5a44) assert(strstr(line,"data=unknown"));
        }
        sheng_dp_is_active=+[](){return true;};
        connectorWord=c.status;
        requested=samples=0;
        char line[512]={};
        assert(nx_port_status(line,sizeof line)>0 && !mapped && samples==sampleCount());
        assert(strstr(line,"dp=active") && strstr(line," path=blocked gate=") && strstr(line," usb2=0 usb3=0"));
        sheng_dp_is_active=nullptr;
    }
    plug=Computer; pin[1]=1; connectorWord=0x406b0000; noPanEvents=false;
}

int main() {
    core[0]=0x70000001;
    core[BR_FEATURES/4]=768;
    core[BR_APID_MAP/4]=0x170100;
    core[BR_APID_MAP/4+767]=0x1072b00;
    fault=Ok;
    nx_ac_awake=+[](){return awake;};
    for (badMap=0;badMap<4;++badMap) for (badKind=1;badKind<=5;++badKind) {
        awake=true; requested=samples=0;
        char line[512]={};
        const int rc=nx_port_status(line,sizeof line);
        assert(!mapped && requested==badMap+1 && !strstr(line,"data=host"));
        if (badMap<3 || badKind==5) assert(!samples);
        else assert(rc>0 && samples==16 && strstr(line,"data=unknown"));
    }
    for(int f=Ok;f<=FailedObs;++f)
    for(stopAt=1;stopAt<=((f==SleepDuring || f==DmaLoss) ? 16u : 1u);++stopAt) {
        fault=Fault(f);
        nx_ac_awake=fault==NoPowerHook ? nullptr : +[](){return awake;};
        awake=fault!=Asleep;
        requested=samples=0;
        pin[0]=1; pin[1]=fault!=Reversed;
        char line[512]={};
        const int rc=nx_port_status(line,sizeof line);
        assert(!mapped && pin[0]==1 && pin[1]==unsigned(fault!=Reversed && fault!=FlipDuring));
        assert(!strstr(line,"data=host") || fault==Ok);
        if (fault>=FailedCore) {assert(!samples && requested==unsigned(f-FailedCore+1)); continue;}
        if (fault==Asleep || fault==NoPowerHook) {assert(!requested && !samples && !rc); continue;}
        if (fault==SleepDuring || fault==DmaLoss) {
            assert(samples==stopAt && !rc && !strstr(line,"power=sink"));
            continue;
        }
        if (fault==NoTouch || fault==DpInUse) assert(requested<=3);
        else assert(requested==4);
        assert(samples==16 && rc>0 && strstr(line,"power=sink vbus=present"));
        assert(!strstr(line," dp_sig="));
        assert(strstr(line,fault==Ok ? "data=host" : "data=unknown"));
        assert(strstr(line,fault==Ok ? " path=pd-host gate=ok usb2=1 usb3=1" : " path=blocked gate="));
        assert(strstr(line,(fault==Ok || fault==Offline) ? "in11=1 cc_match=1" :
                           fault==Reversed ? "in11=0 cc_match=0" : "in11=na cc_match=na"));
    }
    fault=Ok; awake=true; nx_ac_awake=+[](){return awake;};
    pin[0]=pin[1]=1;
    for (evidenceFault=1;evidenceFault<=5;++evidenceFault) {
        requested=samples=evidenceStep=0;
        char line[512]={};
        const int n=nx_port_status(line,sizeof line);
        assert(n>0 && evidenceStep==2 && !mapped && strstr(line," path=blocked gate="));
        assert(strstr(line," usb2=0 usb3=0"));
        requested=samples=evidenceStep=0;
        assert(nx_port_status(line,unsigned(n))<0 && !line[0] && !mapped);
    }
    noEventBridge();
    displayBridge();
    nx_port_evidence=nullptr;
    requested=samples=0;
    char legacy[512]{};
    assert(nx_port_status(legacy,sizeof legacy)>0 && !strstr(legacy," path="));
}
