// SPDX-License-Identifier: BSD-2-Clause-Patent
// Run the production submit/worker/status entry points. The simulated
// boundaries are XNU, mapped hardware, SPMI, the GLINK snapshots and time.
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "nx729j_host_wire.h"
#include "BootResetCore.h"

using M=HostWire;
static const char *replay;
static bool rp(const char *tag) {return replay && strstr(replay,tag);}
static unsigned rpAt,rpResets,rpChanges,rpArmed,rpExpected;
static bool rpLost;
static int thermalResult;
static unsigned trips;
extern "C" int nx_usb_thermals() { assert(!M::locked); ++trips; return thermalResult; }
extern "C" { volatile int32_t nx_wifi_dma_status=2, nx_acm_status[7]; }
extern "C" int nx_host_submit(unsigned);
extern "C" unsigned nx_host_worker_state(void);
extern "C" int nx_host_rearm(unsigned);
extern "C" int nx_host_text(char *,size_t);
extern "C" int nx_host_audit_submit(unsigned);
extern "C" int nx_screen_audit_submit(unsigned);
extern "C" int nx_dpair_check_submit(unsigned);
extern "C" int nx_dpair_submit(unsigned);
extern "C" int nx_screen_check_submit(unsigned);
extern "C" int nx_screen_hid_submit(unsigned);
static bool screenFixture, withdrawn, screenMode, changeContract, changePan;
static bool splitLanes,highRate;
extern "C" int nx_host_audit_text(char *,size_t);
static bool passive, highVoltage, superFixture, losePipe;
static const char *pcCase;
static bool pcQuit,pcLost,pcEvent;
static bool pcIs(const char *tag) {return pcCase && !strcmp(pcCase,tag);}
static unsigned flipAfter;
static bool attention,irqChain;
extern "C" int nx_host_rails_text(char *,size_t);
static bool railResult(const char *s) {
    char out[512];
    const int n=nx_host_rails_text(out,sizeof out);
    return n>0 && unsigned(n)==strlen(out) && strstr(out,s);
}
static bool auditResult(const char *s) {
    char out[256];
    const int n=nx_host_audit_text(out,sizeof out);
    return n>0 && unsigned(n)==strlen(out) && strstr(out,s);
}
static unsigned generation=2, pairId=33, negotiated=0x402b0000;
static bool idleDock=false, hpd=false, missingAck=false;
static bool bootOk=true, createFails=false, reenter=true, unplug=false, rejectRepeater=false;
static unsigned created, exits, released, mapped, closed, failMap, calls, writes, fences;
static unsigned elapsed;
static unsigned epoch=5000;
static bool power=true;
static char line[512];
static bool reports(const char *expected) {
    const int n=nx_host_text(line,sizeof line);
    assert(n>0 && unsigned(n)==strlen(line) && unsigned(n)<sizeof line);
    return strstr(line,expected);
}

// The real profile parser is used. Only the values it reads are synthetic.
static bool PE_parse_boot_argn(const char *name,unsigned *out,unsigned len) {
    assert(len==4);
    if (!bootOk) return false;
    const char *const absent[]={"nx-batt-ps","adsp-fw","nx-lfw","nx-kiwi","nx-rails",
        "nx-acm","nx-acm-preflight","bluetooth","nx-rsc-owner","fingerprint","keyboard",
        "backlight","dp","data-reset","autoreset","native-ufs-probe"};
    for (const auto *s:absent) if (!strcmp(name,s)) return false;
    const char *const one[]={"nx-co","nx-dma","nx-wcn-power","ethernet","native-ufs-root",
                             "gpu-addon","log","log-audio"};
    const char *const two[]={"adsp","battery","data-persist","nx-touch","buttons"};
    *out=!strcmp(name,"nx-panel")?4:!strcmp(name,"wifi")?5:0;
    for (const auto *s:one) if (!strcmp(name,s)) *out=1;
    for (const auto *s:two) if (!strcmp(name,s)) *out=2;
    return true;
}
static bool PE_parse_boot_arg_str(const char *name,char *dst,unsigned len) {
    unsigned n;
    if (len<2 || !PE_parse_boot_argn(name,&n,4)) return false;
    dst[0]=char('0'+n); dst[1]=0; return true;
}
using wait_result_t=int;
using thread_t=void *;
using Entry=void (*)(void *,wait_result_t);
static Entry pending;
static thread_t context;
constexpr int KERN_SUCCESS=0;
static int kernel_thread_start(Entry entry,void *p,thread_t *thread) {
    assert(!pending && reports("host=busy"));
    if (createFails) return 1;
    ++created; pending=entry; context=*thread=p; return KERN_SUCCESS;
}
static void thread_deallocate(thread_t t) { assert(t==context); ++released; }
static thread_t current_thread() { return context; }
static void thread_set_thread_name(thread_t t,const char *n) {
    assert(t==context && !strcmp(n,"nx_host") && reports(passive?"host=busy":"host=running"));
}
static void thread_terminate(thread_t t) { assert(t==context); ++exits; }
static void IODelay(unsigned us);
static void IOSleep(unsigned ms) { IODelay(1000*ms); }
static uint64_t mach_continuous_time() { return epoch+elapsed/1000; }
static void absolutetime_to_nanoseconds(uint64_t now,uint64_t *ns) { *ns=now*1000000; }
enum { kIOMapAnywhere=1, kIOMapInhibitCache=2, kIOMapReadOnly=4 };
struct IOMemoryMap {
    uint32_t *regs;
    unsigned length;
    bool owned;
    uintptr_t getVirtualAddress() { return uintptr_t(regs); }
    unsigned getLength() { return length; }
    void release() { assert(owned && !M::locked && !M::writes); owned=false; ++closed; }
};
#include "nx729j_aux_board.h"
#include "nx729j_dpu_wire.h"
static model::Board *displayModel;
static bool scanHeating=false,dockFixture,parking;
static bool failParkGate,loseDuringPark;
static unsigned gated,switchTime;
static void advanceUsb(unsigned);
static void IODelay(unsigned us) {
    elapsed+=us;
    if (dockFixture) advanceUsb(us);
    if (scanModel) {
        scanModel->delayUs(us);
        if (scanHeating && scanModel->fetching) thermalResult=1;
    } else if (displayModel) displayModel->delayUs(us);
}
static bool displayWriting;
static bool coldFixture,coldBusy,coldVeto,coldDp,coldClk,coldBrownout,coldGateFault,coldPan;
static unsigned coldSeen,coldAt,coldScratch=13;
static uint32_t regions[26][0x8000/4];
static constexpr uint32_t bases[]={0xc400000,0xc42c000,0xc440000,0xf108000,0xc500000,
    0x138000,0x150000,0x110000,0x1fd4000,0xa600000,0xa60c000,0xa6f8000,0x88e0000,0x88e8000,0xf158000,0xaf08000,0xae90000,
    0xae00000,0xae14000,0xae18000,0xae2c000,0xae34000,0xae38000,0xae48000,0xae50000,0xae6c000};
static constexpr unsigned sizes[]={0x4000,0x8000,0x8000,0x4000,0x4000,0x4000,0x4000,
                                  0x4000,0x4000,0x8000,0x4000,0x4000,0x4000,0x4000,0x4000,0x4000,0x4000,
                                  0x4000,0x4000,0x4000,0x4000,0x4000,0x4000,0x4000,0x4000,0x4000};
static uint32_t &word(unsigned pa) {
    for (unsigned i=0;i<26;++i) if (pa-bases[i]<sizes[i]) return regions[i][(pa-bases[i])/4];
    assert(false); return regions[0][0];
}
struct IODeviceMemory {
    unsigned index;
    static IODeviceMemory *withRange(uint64_t base,unsigned n) {
        static IODeviceMemory dev;
        assert(!M::locked);
        if (reenter) {
            reenter=false;
            assert(nx_host_rearm(generation)==-EBUSY);
            assert(nx_host_audit_submit(generation)==-EBUSY);
            assert(nx_host_submit(generation)==(highVoltage?-EAGAIN:-EBUSY) &&
                   reports(passive?"host=busy":"host=running"));
        }
        for (unsigned i=0;i<26;++i) if (base==bases[i]) {
            assert(n==sizes[i]); dev.index=i; return &dev;
        }
        assert(false); return nullptr;
    }
    IOMemoryMap *map(unsigned mode) {
        static IOMemoryMap pages[26];
        assert(!passive || (index!=4 && index!=9 && index!=12));
        if (index>=17) assert(scanModel && (passive || (dockFixture && displayWriting)));
        const bool scanWrite=index==18 || index==20 || index==21 || index==23 || index==25;
        const bool ro=parking ? index!=2 && index!=5 && index!=11 && index!=13 :
            passive || (dockFixture && index>=13) ?
            index!=2 && !(displayWriting && ((index>=13 && index<17) || scanWrite)) :
            index==0 || index==1 || index==3 || index==6 || index==8 || index==15 || (!coldFixture && (index==5 || index==13));
        assert(index<13 || (index==13 && superFixture) || (index==15 && coldFixture) || displayModel);
        assert(mode==unsigned(ro?7:3) && !pages[index].owned);
        if (++calls==failMap) return nullptr;
        pages[index]={regions[index],sizes[index],true};
        ++mapped;
        return &pages[index];
    }
    void release() {}
};

static uint8_t bytes[9][256];
static unsigned smCase,smReads,railTransfers;
static void railCmd(volatile uint32_t *channel,uint32_t cmd) {
    assert(!M::locked && (cmd>>27)==BR_OP_EXT_READL);
    const auto offset=channel-regions[2];
    assert(offset>=0 && !(offset%(BR_OBS_APID_STRIDE/4)));
    const auto apid=offset/(BR_OBS_APID_STRIDE/4);
    const uint8_t reg=(cmd>>4)&255;
    const unsigned width=(cmd&7)+1;
    assert(apid>=3 && apid<((superFixture || displayModel)?9:8) && cmd==br_cmd(BR_OP_EXT_READL,reg,width-1));
    assert((reg==4 && width==2) || (reg==0x40 && width==4) ||
           ((reg==8 || reg==0x46 || (apid==3 && reg>=0x40 && reg<=0x43)) && width==1));
    uint32_t value=0;
    for (unsigned j=0;j<width;++j) value|=uint32_t(bytes[apid][reg+j])<<(8*j);
    channel[BR_RDATA0/4]=value;
    channel[BR_STATUS/4]=BR_STATUS_DONE;
    ++railTransfers;
}
#define BC_COMMAND(ch,cmd) railCmd(ch,cmd)
static int observation(volatile uint32_t *obs,const br_arbiter *arb,int apid,uint8_t reg,
                       uint8_t *out,uint32_t *status=nullptr) {
    assert(!M::locked && obs==regions[2] && arb->core==regions[0] && arb->ee==0);
    assert(apid>=0 && apid<8);
    if (status) *status=0;
    *out=bytes[apid][reg];
    if (apid==1 && reg==10 && smCase) {
        const unsigned n=smReads++;
        // One 39/19 edge then alternating *complete* 19 and 39 pairs.
        *out=(!n || (n>=4 && !(n&2u)))?0x39:0x19;
        if (smCase==2 && n==3) *out=0x39;
        if (smCase==3 && n>=2) *out=0x59;
        if (smCase==4 && n==1) word(0xf10b004)=1;
    }
    return 0;
}
static int repeater(volatile uint32_t *window,int id,uint8_t addr,uint8_t v) {
    assert(!M::locked && M::writes==16 && window==regions[4] && id==2);
    assert(v==0x40 && (addr==0xe8 || addr==0xed));
    ++writes;
    if (rejectRepeater) return 2;
    bytes[id][addr]=v; return 0;
}
static void barrier() {
    ++fences;
    if (parking) {
        assert(!M::locked && !M::writes && !writes && !displayWriting && !word(0xa600040));
        if (!gated) {
            if (fences>1) assert(elapsed>=switchTime+5);
            switchTime=elapsed;
            constexpr unsigned seq[]={0x104,0x10d,13};
            assert(fences<=3 && word(0xa6f8808)==seq[fences-1]);
            if (loseDuringPark && fences==1) highVoltage=true;
        } else assert(word(0x139068)==0x80000000 && word(0xa6f8808)==13);
        return;
    }
    if (displayModel && !dockFixture) {assert(displayWriting && !M::locked && !M::writes);return;}
    assert(!M::locked && M::writes==16 && !unplug);
    if (coldFixture) {
        const auto scratch=word(0xa6f8808);
        if (scratch!=coldScratch) {
            constexpr unsigned expected[]={0x10d,0x104,4,0x104,0x10d,13};
            assert(coldSeen<6 && scratch==expected[coldSeen]);
            assert(word(0x139068)==1 && !word(0x13906c));
            assert(word(0x88e9c44)==3 && word(0x88e801c)==3 && !word(0x88e9c14));
            if (coldSeen%3) assert(elapsed>=coldAt+5);
            coldAt=elapsed; coldScratch=scratch; ++coldSeen;
        }
        if (fences==20) {
            if (coldVeto) highVoltage=true;
            if (coldDp) word(0xaf08040)=1;
            if (coldBrownout) word(0x15001c)=0;
        }
        if (coldBusy && word(0x88e9c44)==3) word(0x88e9c14)=64;
    }
    if ((word(0xa60c110)&0x3800)==0x1000) word(0xa60c118)=0x7e800001;
}
static auto sheng_dp_is_active=+[](){return false;};
static void xhcWrite(uint64_t pa,uint32_t v);
static void checkBudget(uint32_t,unsigned,bool);
#define br_read8_status observation
#define br_read8 observation
#define br_write8 repeater
#include "entry.cpp"
namespace monitor {
#include "nx729j_input_hub.h"
}
static monitor::InputHub *inputHub;
static monitor::InputHub *afterReset;
static unsigned attachedHid,detachedHid,reportedHid,renewals,watchKeys,watchMouse;
static unsigned duringDisplay,inputsSent;
static unsigned ownershipLost;
static void advanceUsb(unsigned us) {
    if (inputHub && inputHub->running && !inputHub->handoff) inputHub->delayUs(us);
}
static void checkBudget(uint32_t id,unsigned ma,bool external) {
    if (!inputHub) return;
    assert(dockFixture && external && ma<=500 && id==0x55010042);
    ++inputHub->checked;
}
static const char *desktopCase;
static unsigned attached,watch,proofs,beats,submitted,accepted,signals,ended;
static unsigned serviceHold,serviceChecked,servicePoll,serviceReads;
static bool cleanEnd;
extern "C" bool nx_hid_replug_arm(unsigned prior,unsigned mode,unsigned gen,unsigned pair,bool pulled,bool install) {
    assert(replay && !M::locked && mode==rpExpected && gen==generation && pair==pairId && gen>prior);
    if (pulled && !rpChanges) return false;
    if (rp("-deny") || (install && rp("-late"))) return false;
    if (install) {
        assert(rpResets && !rpArmed);
        rpArmed=gen;
    }
    return true;
}
extern "C" bool nx_hid_watch_begin(unsigned gen,unsigned pair,unsigned mode) {
    if (!replay || rpArmed!=gen) return false;
    assert(!M::locked && mode==rpExpected && pair==pairId && inputHub && inputHub->running);
    rpArmed=0;
    watch=gen;rpAt=elapsed;
    watchKeys=watchMouse=0;
    return true;
}
static bool deskCase(const char *tag) {return desktopCase && strstr(desktopCase,tag);}
static bool stopCompositor() {return deskCase("-vacant-long")?elapsed>=32000000u:beats>=200;}
static const char *deskGeometry() {
    return highRate?"lanes=2 width=1920 height=1080":splitLanes?"lanes=2 width=1280 height=720":
           "lanes=4 width=1920 height=1080";
}
static bool deskRead(const char *text) {
    char buf[344];
    const auto k=nx_desk_text(buf,sizeof buf);
    return k>0 && unsigned(k)==strlen(buf) && strstr(buf,text);
}
extern "C" void *nx_external_prepare() {
    assert(desktopCase && !attached && mapped==closed && !watch && deskRead("desk=preparing"));
    ++attached;
    if (deskCase("-attach")) return nullptr;
    if (deskCase("-expired")) hpd=false;
    return &attached;
}
extern "C" bool nx_desktop_begin(unsigned gen,unsigned pair) {
    assert(!dockFixture && attached && !watch && generation==gen && pairId==pair && !M::locked && !scanModel->mem);
    if (deskCase("-lease")) return false;
    watch=gen;
    return true;
}
extern "C" bool nx_desktop_hid_begin(unsigned gen,unsigned pair) {
    assert(attached && !watch && generation==gen && pairId==pair && !M::locked && !scanModel->mem);
    assert(dockFixture && inputHub && inputHub->running && inputHub->handoff && !detachedHid);
    assert((deskCase("-vacant") || deskCase("-native"))?!attachedHid:bool(attachedHid));
    assert(!scanModel->writes && !scanModel->stores && !M::frees && M::writes==16);
    if (deskCase("-lease")) return false;
    testXhcSimultaneous=true;
    watch=gen;
    return true;
}
extern "C" void nx_hid_watch_report(unsigned g,unsigned n,unsigned k,unsigned m) {
    assert(watch==g && !M::locked && inputHub && inputHub->running && n<=2 && k>=watchKeys && m>=watchMouse);
    ++renewals;watchKeys=k;watchMouse=m;
}
extern "C" int nx_desktop_attention(unsigned gen,unsigned *serial) {
    assert(watch==gen && watch && !M::locked && serial);
    if (dockFixture && deskCase("-pulse") && beats>=35) {
        *serial=2;
        if (serviceChecked) return 1;
        if (!serviceHold) {
            servicePoll=inputHub->nwrite;
            serviceReads=scanModel->wire.serviceReads;
        }
        assert(beats==35 && servicePoll==inputHub->nwrite && serviceReads==scanModel->wire.serviceReads);
        if (++serviceHold<=4) return 2;
        if (deskCase("-pulse-vector")) scanModel->wire.serviceAt=serviceReads+2;
        return 3;
    }
    *serial=1;
    return 1;
}
extern "C" bool nx_desktop_proof(unsigned gen,unsigned serial) {
    if (serviceHold) {
        assert(serial==2 && serviceHold==5);
        if (!serviceChecked) {
            assert(beats==35 && servicePoll==inputHub->nwrite && scanModel->wire.serviceReads==serviceReads+2);
            if (deskCase("-pulse-race")) return false;
            ++serviceChecked;
        }
    } else assert(serial==1);
    assert(watch==gen && watch && !M::locked);
    ++proofs;
    return proofs==1 || !deskCase("-proof");
}
extern "C" int nx_hid_watch_live(unsigned gen) {
    assert(watch && watch==gen && !M::locked && !ended);
    if (replay) {
        if (rp("-keys") && elapsed-rpAt>=440000 && inputsSent==rpResets*2) {
            auto &children=inputHub->children;
            memcpy(children.data,data,sizeof children.data);
            children.report(1,0x81,8,0,0,4+rpResets);
            children.report(2,0x82,5,7,rpResets+1,0xf8);
            memcpy(data,children.data,sizeof children.data);
            inputsSent+=2;
        }
        if (elapsed-rpAt<(rp("-keys")?530000u:330000u)) return 1;
        if (rpLost) return 0;
        return 2;
    }
    if (pcCase) return pcLost?0:pcQuit?2:1;
    if (deskCase("-loss") && beats>=8) return 0;
    return stopCompositor() && submitted==accepted ? 2 : 1;
}
extern "C" void nx_hid_watch_end(unsigned gen,bool clean,unsigned) {
    assert(watch && gen==watch && !ended && !M::locked);
    ++ended;cleanEnd=clean;
    if (dockFixture) assert(inputHub && inputHub->running==bool(ownershipLost) && attachedHid==detachedHid);
}
extern "C" bool nx_external_signal(void *p) {
    assert(watch && p==&attached && proofs && !M::locked && !ended);
    auto &port=*nx_desktop_portal();
    ++signals;
    if (port.halted()) {
        assert(!scanModel->fetching && (port.state()==nx_desk::Pinned || !scanModel->mapped));
        port.leave();return true;
    }
    if (port.state()==nx_desk::Publishing) {
        assert(deskRead("desk=publishing") && scanModel->fetching && scanModel->running && !beats);
        ShengDpTiming mode{};
        if (deskCase("-notify"))return false;
        assert(port.mode(&mode) && port.join(mode));
        assert(deskRead("desk=waiting"));
    }
    assert(port.state()==nx_desk::Showing && port.visible());
    ++beats;port.heartbeat();
    if (dockFixture && beats==15) {
        if (deskCase("-xclock")) word(0x139068)=1;
        if (deskCase("-context")) M::reg(M::cb+0x58)=0x401;
        if (deskCase("-xowner")) word(0xa6f8808)=4;
        if (deskCase("-xport")) word(0xa6f8810)=1u<<28;
        if (deskCase("-xid")) word(0xa60c120)^=1;
        if (deskCase("-xlink")) word(0xa60c118)=0;
        if (deskCase("-xclock") || deskCase("-xowner") || deskCase("-xport") ||
            deskCase("-xid") || deskCase("-xlink")) ownershipLost=inputHub->nwrite;
    }
    if (dockFixture && deskCase("-swap") && (beats==30 || beats==60)) {
        auto &children=inputHub->children;
        if (beats==30) {
            assert(attachedHid==2 && !detachedHid && scanModel->fetching);
            memcpy(children.data,data,sizeof children.data);
            children.unplug(1);
            children.transaction(children.device[1].slot,0,8);
            memcpy(data,children.data,sizeof children.data);
        } else {
            assert(attachedHid==2 && detachedHid==1 && scanModel->fetching);
            children.attach(1,nx_usb::xhci::hid::Keyboard,nx_usb::xhci::hid::Full);
        }
    }
    if (dockFixture && deskCase("-native")) {
        assert(inputHub->handoff && inputHub->running && !attachedHid && !reportedHid);
        if (beats%12==4 && beats<=180) {
            auto &children=inputHub->children;
            memcpy(children.data,data,sizeof children.data);
            children.report(1,0x81,8,0,0,4+beats/12);
            children.report(2,0x82,5,7,beats/12+1,0xf8);
            memcpy(data,children.data,sizeof children.data);
            inputsSent+=2;
        }
    } else if (dockFixture && deskCase("-vacant")) {
        assert(inputHub->handoff && inputHub->running);
        auto &children=inputHub->children;
        if (deskCase("-arrive")) {
            if (beats==12) {
                assert(!attachedHid && scanModel->fetching);
                children.attach(1,nx_usb::xhci::hid::Keyboard,nx_usb::xhci::hid::Low);
                children.attach(2,nx_usb::xhci::hid::Mouse,nx_usb::xhci::hid::Full);
            }
            if (beats==144) {
                assert(attachedHid==2 && !detachedHid);
                memcpy(children.data,data,sizeof children.data);
                children.report(1,0x81,8,0,0,11);
                children.report(2,0x82,3,0,11,10);
                memcpy(data,children.data,sizeof children.data);
                inputsSent+=2;
            }
        } else assert(!attachedHid && !children.assigned && !children.resets);
    } else if (dockFixture && beats%12==4 && beats<=180) {
        assert(inputHub->handoff && inputHub->running);
        auto &children=inputHub->children;
        memcpy(children.data,data,sizeof children.data);
        if (!deskCase("-swap") || beats<30 || beats>=124) {
            assert(attachedHid-detachedHid==2);
            children.report(1,0x81,8,0,0,4+beats/12);
            ++inputsSent;
        }
        children.report(2,0x82,3,0,beats/12+1,0xf8);
        memcpy(data,children.data,sizeof children.data);
        ++inputsSent;
    }
    const auto view=port.view();
    if (view.images && beats>3) assert(deskRead("desk=presenting"));
    if (submitted && port.latched(submitted)) accepted=submitted;
    if (beats==12 && deskCase("-reject")) { port.reject();return true; }
    if (stopCompositor() || submitted!=accepted) return true;
    if (deskCase("-no-latch") && submitted==8)scanModel->stuckSwap=true;
    submitted=port.offer(4+accepted%4,view.width*4,view.width,view.height,view.width*4*view.height);
    assert(submitted==accepted+1);
    return true;
}
static unsigned revoked;
extern "C" bool nx_usb_hid_attach(uint64_t gen,unsigned port,unsigned proto) {
    assert(dockFixture && inputHub->running && generation==gen && port==proto && port && port<=2);
    ++attachedHid;
    return true;
}
extern "C" bool nx_usb_hid_report(uint64_t gen,unsigned port,unsigned proto,const uint8_t *buf,unsigned n) {
    assert(dockFixture && inputHub->running && generation==gen && port==proto && buf && n==(port==1?8:3));
    if (nx_desktop_portal()->state()==nx_desk::Showing && (buf[1] || buf[2])) ++duringDisplay;
    ++reportedHid;
    return true;
}
extern "C" void nx_usb_hid_detach(uint64_t gen,unsigned port,unsigned proto) {
    assert(dockFixture && inputHub->running && generation==gen && port==proto);
    assert(replay || !scanModel->fetching || nx_desktop_portal()->state()==nx_desk::Pinned ||
           (deskCase("-swap") && port==1 && !detachedHid && beats>=30 && beats<60));
    ++detachedHid;
}
extern "C" void nx_usb_hid_revoke(uint64_t g) {assert(g==generation); ++revoked;}

// Use the same xHC and DMA bytes as the controller tests, but let the
// real worker install its own mapping, drive the PHY and ring each bell.
namespace worker_xhc {
using namespace nx_usb::xhci;
#include "xhc.inc"
}
#include "nx729j_media_wire.h"
static worker_xhc::Bus *controller;
static bool raiseHpd;
static void xhcWrite(uint64_t pa,uint32_t v) {
    assert((controller || inputHub) && !M::locked && M::writes==16);
    assert(pa>=bases[9] && pa<bases[9]+sizes[9] && word(unsigned(pa))==v);
    if (inputHub) {
        assert(!ownershipLost);
        if (replay && pa==bases[9]+inputHub->op && v==2) {
            assert(!inputHub->running && afterReset && !afterReset->running && !rpArmed);
            ++rpResets;
            if (rp("-timeout")) return;
            inputHub=afterReset;
            afterReset=nullptr;
            memcpy(regions[9],inputHub->regs,sizeof inputHub->regs);
            if (rp("-stale")) word(bases[9]+inputHub->ir+8)=1;
            if (rp("-owner")) M::reg(0x804)^=1;
            if (rp("-lost")) power=false;
            return;
        }
        inputHub->barriers=fences;
        inputHub->elapsed=elapsed;
        assert(inputHub->store32(unsigned(pa-bases[9]),v));
        memcpy(regions[9],inputHub->regs,sizeof inputHub->regs);
        return;
    }
    controller->barriers=fences;
    controller->elapsed=elapsed;
    if (mediaWire) mediaWire->write(unsigned(pa-bases[9]),v);
    else assert(controller->store32(unsigned(pa-bases[9]),v));
    memcpy(regions[9],controller->regs,sizeof controller->regs);
    // The link changes after the final descriptor, before revalidation.
    if (raiseHpd && controller->bells==7) hpd=true;
    if (losePipe && controller->bells==3) word(0x88e9c14)=64;
}

uint32_t nx_usb::ObserverGuard::state=0;
extern "C" bool nx_port_evidence(nx_alt::Sample *a,nx_alt::Subscription::View *pan,
                                  nx_ucsi::View *port,uint64_t *ms) {
    assert(!M::locked);
    *a={}; a->listening=true;
    *pan={nx_alt::Subscription::Listening,nx_alt::Subscription::None,0,0,false};
    if (idleDock) {
        uint8_t dp[32]={12,128,0,0,2,0,0,0,0x16,0,1,255,0,0,3};
        dp[20]=hpd ? 0x44 : 4;
        assert(a->observe(dp,sizeof dp,epoch-100));
        a->events=271+unsigned(raiseHpd && hpd);
        pan->notices=a->events; pan->confirmed=pan->notices-unsigned(missingAck);
    }
    *port={nx_ucsi::View::Ready,generation,negotiated,0x110,0,epoch-5};
    if (pcCase) {
        port->trace.cci=0x20000000;
        port->events={true,true,1,5,5,0x202a0800,6};
        if (pcEvent) ++port->events.indications,++port->events.confirmed;
        port->events.capGen=2;
        port->contract={generation,0,0};
    }
    if (screenFixture) {
        a->mux=splitLanes?3:2; a->pin=splitLanes?4:3; a->orientation=unsigned(word(0xf10b004)&1);
        if (screenMode) {
            a->received=4900;
            a->irq=attention;
            if (irqChain) {a->irqChain=true;a->irqSince=4700;}
            if (changePan) { ++a->events; ++pan->notices; ++pan->confirmed; }
        }
        if (withdrawn) a->withdraw(nx_alt::Sample::Change);
        port->trace.cci=0x20000000;
        port->events={true,true,1,6,6,0x406b0a44,generation-1};
        port->events.capGen=2;
        port->contract={generation,0x1304b12c+unsigned(changeContract),2};
        if (screenMode) port->events.lastGen=7;
    }
    if (superFixture) {
        if (coldPan) {
            a->mux=1; a->events=3; a->received=4800; a->orientation=word(0xf10b004)&1;
            pan->notices=pan->confirmed=3;
        }
        port->trace.cci=0x20000000;
        port->events={true,true,1,2,2,0x402b0a44,3};
        port->events.capGen=2;
        port->contract={generation,0x1304b12c+unsigned(changeContract),2};
    }
    if (negotiated==nx_otg::sourceWord) {
        port->events={true,true,1,9,9,0x403d5804,generation-1};
        port->contract={generation,0,0};
        if (flipAfter && !--flipAfter) {
            bytes[1][0xb]^=2;
            word(0xf10b004)^=1;
        }
    }
    if (replay) {
        port->trace.cci=0x20000000;
        port->events={true,true,1,6+rpChanges,6+rpChanges,negotiated|0xa44,7+rpChanges};
        port->events.capGen=2;
        port->contract={generation,rpExpected==2?0u:0x1304b12c+unsigned(changeContract),uint8_t(rpExpected==2?0:2)};
    }
    *ms=mach_continuous_time(); return true;
}
extern "C" bool nx_ucsi_connection(uint32_t *g,uint32_t *s) {
    assert(!M::locked); *g=generation; *s=negotiated; return true;
}
extern "C" uint32_t nx_host_input(uint32_t g) {
    assert(!M::locked);
    return (!highVoltage && g==generation && !(unplug && M::writes))?pairId:0;
}
extern "C" uint32_t nx_host_audit_input(uint32_t g) {
    assert(!M::locked);
    return g==generation ? pairId : 0;
}
extern "C" uint32_t nx_screen_audit_input(uint32_t g) {
    assert(!M::locked);
    return screenFixture && g==generation ? pairId : 0;
}
extern "C" uint32_t nx_dpair_input(uint32_t g) {
    return screenFixture && !withdrawn && !missingAck && epoch>35000 ? nx_host_input(g) : 0;
}
extern "C" uint32_t nx_screen_hid_input(uint32_t g) {
    return !attention && !irqChain && screenFixture && !withdrawn && hpd && !missingAck ? nx_host_input(g) : 0;
}
extern "C" uint32_t nx_aux_input(uint32_t g) {
    return screenFixture && !withdrawn && hpd && !missingAck ? nx_host_input(g) : 0;
}
extern "C" uint32_t nx_hid_input(uint32_t g) { return nx_host_input(g); }
extern "C" uint32_t nx_ss_input(uint32_t g) {return superFixture ? nx_host_input(g) : 0;}
extern "C" uint32_t nx_ss_hid_input(uint32_t g) {return nx_ss_input(g);}
extern "C" bool nx_ac_awake() { return power; }
extern "C" bool nx_touch_supply_ready() { return true; }
extern "C" bool sm8550_gcc_update32(volatile uint32_t *p,uint32_t clear,uint32_t set) {
    if (parking) {
        assert(!M::locked && !M::writes && !writes && !gated && p==&word(0x139068) && clear==1 && !set);
        assert(*p==1 && word(0xa6f8808)==13 && word(0x88e9c44)==3);
        ++gated;
        if (failParkGate) return false;
        *p=0x80000000;
        return true;
    }
    if (coldFixture && p!=&word(0x112000)) {
        assert(!M::locked && M::writes==16 && word(0xa6f8808)==13);
        if (p==&word(0x13906c)) {
            assert((clear|set)==2 && word(0x139068)==0x80000000);
            *p=(*p&~clear)|set;
        } else {
            assert(p==&word(0x139068) && (clear|set)==1 && word(0x13906c)==0);
            if (set && coldGateFault) return false;
            *p=set?(coldClk?0x80000001:1):0x80000000;
        }
        return true;
    }
    assert(!M::locked && M::writes==16 && p==&word(0x112000) && (clear|set)==1);
    *p=(*p&~clear)|set; return true;
}
static void setup() {
    M::reset();
    regions[0][0]=0x70000001; regions[0][1]=768;
    const unsigned ppid[]={0x701,0x72b,0x7fd,0x6aa,0x1cf,0x4c1,0x4c3,0x1c5,0x5c3};
    const unsigned type[]={0x5147,0x02ae,0x0b0e,0x1c11,0x04ae,0x04ad,0x04ad,0x04b3,0x04ad};
    const unsigned mv[]={0,0,0,1856,1800,896,1200,3104,912};
    for (unsigned i=0;i<9;++i) {
        regions[0][BR_APID_MAP/4+i]=0x1000000|(ppid[i]<<8);
        auto &r=bytes[i];
        r[4]=uint8_t(type[i]>>8); r[5]=uint8_t(type[i]);
        r[8]=i==3?0x87:0x80; r[0x46]=0x80;
        r[0x40]=r[0x42]=uint8_t(mv[i]); r[0x41]=r[0x43]=uint8_t(mv[i]>>8);
    }
    bytes[1][6]=2; bytes[1][0xa]=0x39; bytes[1][0xb]=0xa9;
    bytes[2][0x51]=8; bytes[2][0x54]=3; bytes[2][0x57]=5;
    word(0xf10b000)=1;
    word(0x139008)=word(0x15001c)=0x10000;
    word(0x139060)=word(0x139064)=word(0x139068)=1;
    word(0x1fd5108)=word(0x1fd5118)=1;
    word(0x139030)=0x105;
    word(0xa60c120)=0x33313130; word(0xa60c110)=0x102001; word(0xa60c140)=0x4020400a;
    word(0xa60c704)=0xf00000; word(0xa60c70c)=0xd24a74; word(0xa60c118)=0x7e800000;
    word(0xa60c14c)=0x10420086; word(0xa60c1a0)=0x3138302a; word(0xa60c200)=0x140;
    word(0xa6f8808)=4; word(0xa6f8810)=0x10000000;
    word(0xa600000)=0x01100040; word(0xa600044)=1;
}
static void queue() {
    reenter=true;
    assert(nx_host_submit(generation)==0 && reports("host=running"));
    assert(nx_host_worker_state()==1);
    assert(pending && nx_host_submit(generation)==-EBUSY && created==released);
    assert(nx_host_rearm(generation)==-EBUSY);
}
static void run() {
    assert(pending);
    const auto f=pending; pending=nullptr; f(context,0);
    assert(!reenter && !M::locked && exits==created);
}
#include "nx729j_pc_wire.h"
// No sysctl may bridge to the system without the exact measurement
// pair. The physical controller model stays the same as the HID worker.
namespace natMock {
using namespace nx_usb::xhci::native;
static Service bus{};
static Mailbox nativeMail{};
static unsigned opened=0,ended=0;
static Work desc{},portPower{};
static bool blocked=false;
static unsigned priorGen=0,reopens=0;
static Counts totals{};
#include "nx729j_native_dock.h"
}
extern "C" bool nx_native_watch_ready(unsigned g,unsigned input,unsigned mode) {
    if (desktopCase) return deskCase("-native") && !M::locked && !watch && !(deskCase("-busy") && g==9) &&
        g==generation && input==pairId && mode==nx_hid_watch::DesktopHid;
    return rp("-native") && !M::locked && rpArmed==g && g==generation &&
        input==pairId && mode==rpExpected && mode!=2;
}
extern "C" nx_usb::xhci::native::Service *nx_native_open(unsigned g) {
    using namespace natMock;
    assert((desktopCase?deskCase("-native"):rp("-native")) && g==generation && !M::locked && !opened && inputHub);
    if (desktopCase && deskCase("-used")) return nullptr;
    ++opened;
    bus.portal={&nativeMail,
        [](void *,const Route &r){
            if (desktopCase || rp("-keys")) return client.publish(r);
            assert(r.slot==1 && r.speed==3);
            Work irq{};
            return nativeMail.publish(r) && nativeMail.post({1,0x81,2,{}},irq) &&
                nativeMail.post({1,0,18,{0x80,6,0x100,0,18}},desc) &&
                (!rp("-outlets") || nativeMail.post({1,0,0,{0x23,3,8,1,0}},portPower));
        },
        [](void *,uint64_t){assert(false);return false;},
        [](void *){return nativeMail.online();},
        [](void *,uint64_t t,Work &w){
            if (desktopCase || rp("-keys")) client.poll(t);
            return nativeMail.take(t,w);
        },
        [](void *,const Work &w,Result rc,const uint8_t *p,unsigned n){
            return nativeMail.finish(w,rc,p,n);
        },
        [](void *){
            if (desktopCase || rp("-keys")) {nativeMail.stop();return;}
            Reply out{};
            assert(nativeMail.pop(desc,out) && out.status==Result::Done && out.bytes==18 && out.data[8]==0x42);
            if (rp("-outlets"))
                assert(nativeMail.pop(portPower,out) && out.status==Result::Done && !out.bytes);
            nativeMail.stop();
        },
        [](void *,const Counts &s){totals=s;}
    };
    return &bus;
}
extern "C" void nx_native_end(unsigned g) {
    assert((desktopCase?deskCase("-native"):rp("-native")) && g==generation && !natMock::nativeMail.online() && !natMock::ended);
    ++natMock::ended;
    natMock::priorGen=g;
    nx_usb::xhci::native::Work w{};
    nx_usb::xhci::native::Reply reply{};
    while (natMock::nativeMail.ready(w)) {
        assert(natMock::nativeMail.pop(w,reply) && reply.status==nx_usb::xhci::native::Result::Gone);
    }
}
extern "C" bool nx_native_drained(unsigned prior) {
    assert(rp("-native") && !rp("-outlets") && !M::locked);
    return !natMock::blocked && natMock::ended && prior==natMock::priorGen && !natMock::nativeMail.count();
}
extern "C" nx_usb::xhci::native::Service *nx_native_reopen(unsigned prior,unsigned g) {
    assert(nx_native_drained(prior) && g==generation && prior<g && rpResets==1+natMock::reopens);
    assert(natMock::nativeMail.restart() && !natMock::nativeMail.cancel(natMock::desc));
    natMock::opened=natMock::ended=0;
    natMock::bus.state.clear();
    natMock::client={};
    natMock::totals={};
    ++natMock::reopens;
    return nx_native_open(g);
}
#include "nx729j_replug_wire.h"
static void retry(const char *step) {
    queue(); run();
    assert(reports("host=retry") && reports(step) && reports("pinned=0"));
    assert(mapped==closed && !M::writes && nx_host_submit(generation)==-EALREADY);
    ++generation;
}
static void hub(bool changed) {
    worker_xhc::Bus bus(changed?worker_xhc::changedConfig:worker_xhc::ok,3);
    controller=&bus;
    static_assert(sizeof regions[9]==sizeof bus.regs);
    memcpy(regions[9],bus.regs,sizeof bus.regs);
    queue(); run();
    controller=nullptr;
    assert(reports("pinned=1") && !M::frees && mapped==13 && !closed);
    assert(M::writes==16 && M::locks==3 && writes==2 && elapsed<1800000);
    assert(bus.resets==1 && !bus.running);
    if (changed) {
        assert(bus.bells==6 && reports("host=stopped") &&
               reports("result=13 completions=6 halted=1 mbps=0 config=0"));
    } else if (raiseHpd) {
        assert(hpd && bus.bells==7 && !bus.active && reports("host=stopped") &&
               reports("result=4 completions=7 halted=1 mbps=0 config=0"));
    } else {
        assert(bus.bells==7 && !bus.active &&
               reports("host=hub gen=2 step=hub input=33 rail=2 page=000 dma=2 pinned=1") &&
               reports("result=15 completions=7 halted=1 mbps=480 config=3"));
    }
    ++generation;
    assert(nx_host_submit(generation)==-EALREADY && !pending && !closed);
}
// Fail each individual USB tuning, PIPE, glue and isolation write. In
// one pass the write never arrives, in another it reaches the register
// but its completion is lost. An explicit owner loss forbids recovery.
struct ColdFaultBus {
    unsigned number=0,failAt=0,us=0,selectorAt=0;
    bool committed=false,denyOwner=false,owner=true;
    bool coldOwned() {return owner;}
    bool coldLive() {return owner;}
    void delayUs(unsigned v) {us+=v;}
    bool coldRead(unsigned pa,unsigned &v) {
        assert(owner && !(pa&3));
        assert(pa<0xa600000 || pa>=0xa610000);
        v=word(pa); return true;
    }
    bool coldStore(unsigned pa,unsigned v) {
        assert(owner && !(pa&3));
        assert((pa>=0x88e8000 && pa<0x88ea000) || pa==0xa6f8808);
        if (pa==0xa6f8808 && word(pa)&256) assert(us-selectorAt>=5);
        if (pa==0xa6f8808) selectorAt=us;
        const bool lost=++number==failAt;
        if (!lost || committed) word(pa)=v;
        if (lost && denyOwner) owner=false;
        return !lost;
    }
    bool coldGate(unsigned pa,unsigned clear,unsigned set) {
        assert(owner && word(0xa6f8808)==13 && !(clear&set));
        assert((pa==0x139068 && (clear|set)==1) || (pa==0x13906c && (clear|set)==2));
        if (pa==0x13906c) assert(word(0x139068)==0x80000000);
        const bool lost=++number==failAt;
        if (!lost || committed) word(pa)=pa==0x139068?(set?1:0x80000000):set;
        if (lost && denyOwner) owner=false;
        return !lost;
    }
};
static void eachColdWrite() {
    nx_pipe::ColdState state{};
    const auto runOnce=[&](unsigned fail,bool post,bool transfer,unsigned &launch) {
        memset(regions[13],0,sizeof regions[13]);
        word(0x139068)=0x80000000; word(0x13906c)=2;
        word(0xa6f8808)=13;
        word(0x88e8004)=1; word(0x88e801c)=15; word(0x88e9c00)=1;
        ColdFaultBus test{};
        test.failAt=fail; test.committed=post; test.denyOwner=transfer;
        nx_pipe::Failure failure{};
        nx_pipe::Cold<ColdFaultBus> phy(test,failure);
        assert(phy.inspect(0x203,true,state) && !test.number);
        const bool ready=phy.start(state,kQmpUsb3Init);
        if (!fail) launch=test.number;
        assert(ready==(!fail || fail>launch));
        if (ready) assert(phy.running() && word(0x88e8010)==3);
        const bool safelyOff=phy.isolate();
        if (transfer) {
            assert(!safelyOff && !test.owner && test.number==fail);
        } else if (fail>launch) {
            assert(!safelyOff && test.number==fail);
        } else {
            assert(safelyOff && !phy.usingPipe() && !phy.isolate());
            assert(word(0xa6f8808)==13 && word(0x139068)==0x80000000 && word(0x13906c)==2);
            assert(word(0x88e8004)==1 && word(0x88e801c)==15 && word(0x88e9c00)==1);
            assert(!word(0x88e8000) && !word(0x88e8008) && !word(0x88e8010));
            assert(!word(0x88e9c40) && !word(0x88e9c44));
        }
        assert(test.number==phy.writes);
        return test.number;
    };
    unsigned launch=0;
    const auto total=runOnce(0,false,false,launch);
    assert(launch==180 && total>launch);
    for (unsigned i=1;i<=total;++i) {
        runOnce(i,false,false,launch);
        runOnce(i,true,false,launch);
        runOnce(i,true,true,launch);
    }
    printf("NX729J USB3 cold: %u launch and %u shutdown writes, %u injected failures\n",
           launch,total-launch,total*3);
}
static void superSpeed(const char *mode) {
    superFixture=true;
    coldFixture=strstr(mode,"-cold");
    coldPan=strstr(mode,"-mux");
    coldBusy=strstr(mode,"-timeout");
    coldVeto=strstr(mode,"-veto");
    coldDp=strstr(mode,"-takeover");
    coldClk=strstr(mode,"-clockfail");
    coldBrownout=strstr(mode,"-brownout");
    coldGateFault=strstr(mode,"-gatefault");
    const bool xo=strstr(mode,"-xo");
    generation=4; pairId=8;
    passive=true;
    const bool reverse=strstr(mode,"-reverse");
    const bool paired=strstr(mode,"-hid-other");
    const bool disk=strstr(mode,"-read");
    assert(nx_ss_read_submit(3)==-EINVAL && nx_ss_cold_read_submit(0)==-EINVAL);
    assert(nx_ss_read_submit(4)<0 && nx_ss_cold_read_submit(4)<0 && !pending);
    const bool badPrefix=!strcmp(mode,"ss-bos-prefix"), missingRate=!strcmp(mode,"ss-bos-rate");
    const bool shortRead=!strcmp(mode,"ss-bos-short"), bosChanged=!strcmp(mode,"ss-bos-change");
    const bool gen2=strstr(mode,"-10") || missingRate || shortRead;
    const bool loss=strstr(mode,"-drop");
    const bool refused=!strcmp(mode,"ss-refuse");
    const bool mismatch=!strcmp(mode,"ss-mismatch");
    const bool badConfig=!strcmp(mode,"ss-descriptor");
    const bool wrongSpeed=!strcmp(mode,"ss-speed");
    const bool capped=!strcmp(mode,"ss-cap");
    word(0x88e8000)=1; word(0x88e8008)=1; word(0x88e8010)=reverse?3:2;
    word(0x88e801c)=3; word(0x88e9c40)=1; word(0x88e9c44)=3;
    if (coldFixture) {
        word(0x139068)=0x80000000;
        word(0x13906c)=xo?2:0;
        word(0xa6f8808)=13;
        word(0x88e8004)=1; word(0x88e801c)=15; word(0x88e9c00)=1;
        word(0x88e8000)=word(0x88e8008)=word(0x88e8010)=word(0x88e9c40)=word(0x88e9c44)=0;
        for (unsigned pa=0xaf08040;pa<=0xaf08054;pa+=4) word(pa)=0x80000000;
        word(0xaf080a4)=1; word(0xaf09000)=0x80000000;
    }
    if (reverse) { word(0xf10b004)=1; bytes[1][0xb]=0xab; }
    if (capped) word(0xa60c14c)=0x10420085;
    if (!strcmp(mode,"ss-cold-all-writes")) {eachColdWrite();return;}
    assert(nx_ss_submit(generation)==-EAGAIN && !pending);
    assert(nx_ss_hid_submit(generation)==-EAGAIN && !pending);
    auto audit=[&](bool success) {
        reenter=true;
        assert(!(coldFixture?nx_ss_cold_check_submit(generation):nx_ss_check_submit(generation)) && pending);
        run();
        assert(auditResult(success?(coldFixture?"audit=cold":"audit=pipe"):"audit=blocked") && auditResult("writes=0 dma=0"));
        assert(!M::writes && !M::locks && !writes && !fences && mapped==closed && !pending);
        assert(nx_ss_submit(generation)<0);
        ++generation; ++pairId; epoch+=500;
    };
    if (!strcmp(mode,"ss-cold-deny")) {
        const unsigned cases[][2]={{0x88e8000,1},{0x88e8000,2},{0x88e8004,0},{0x88e800c,3},
            {0x88e801c,0},{0x88e801c,3},{0x88e9c44,1},{0x88e9c00,0},{0x139068,1},
            {0x139068,0x80000002},{0x13906c,1},{0x139070,1},{0x139074,2},
            {0x139060,0},{0x139064,0},{0x13905c,1},{0x150008,1},{0x150000,1},
            {0xaf08000,1},{0xaf08054,1},{0xaf08040,1},{0xaf09000,1},{0xaf080a4,0},
            {0xa60c2c0,1u<<17},{0xa6f8808,4},{0xa6f8808,0x10d},{0xa60c14c,0}};
        for (const auto &c:cases) {
            auto &r=word(c[0]); const auto old=r;
            r=c[1]; audit(false); r=old;
            assert(nx_ss_cold_submit(generation)==-EAGAIN && !pending);
        }
        bytes[8][0x40]=bytes[8][0x42]=0x80; audit(false);
        assert(auditResult("step=rails") && auditResult("page=5c3"));
        idleDock=true; negotiated=0x406b0000;
        assert(nx_ss_cold_check_submit(generation)==-EAGAIN && !pending);
        return;
    }
    if (refused) {
        // A legacy USB 2 preflight is never authority to consume PIPE.
        assert(!nx_host_audit_submit(generation)); run();
        assert(auditResult("audit=pass"));
        ++generation; ++pairId; epoch+=500;
        assert(nx_ss_submit(generation)==-EAGAIN);
        const unsigned cases[][2]={{0x88e8000,2},{0x88e8000,3},{0x88e8004,1},{0x88e8008,0},
            {0x88e800c,1},{0x88e8010,3},{0x88e8010,0},{0x88e801c,1},{0x88e801c,12},
            {0x88e9c00,1},{0x88e9c14,64},{0x88e9c14,~0u},{0x88e9c40,0},{0x88e9c44,1},
            {0x139068,0},{0x13906c,2},{0x15001c,0},{0xa60c2c0,1u<<17},
            {0xa60c2c0,1u<<31},{0xa60c14c,0x10420084},{0xa60c14c,0x10420087}};
        for (const auto &c:cases) {
            auto &r=word(c[0]); const auto old=r;
            r=c[1]; audit(false); r=old;
            assert(nx_ss_submit(generation)==-EAGAIN);
        }
        bytes[8][0x46]=0; audit(false);
        assert(auditResult("step=rails") && auditResult("page=5c3"));
        bytes[8][0x46]=0x80;
        idleDock=true; negotiated=0x406b0000;
        assert(nx_ss_check_submit(generation)<0 && !pending);
        idleDock=false; negotiated=0x402b0000;
        audit(true); assert(auditResult("step=pipe") && nx_hid_submit(generation)==-EAGAIN);
        epoch+=30000; assert(nx_ss_submit(generation)==-EAGAIN && !pending);
        return;
    }
    audit(true);
    if (coldFixture) {
        assert(nx_ss_submit(generation)==-EAGAIN && nx_ss_hid_submit(generation)==-EAGAIN && !pending);
        if (strstr(mode,"-change")) {
            word(0x13906c)^=2; passive=false; reenter=true;
            assert(!nx_ss_cold_submit(generation)); run();
            assert(reports("host=retry") && reports("step=clock-change") && !M::writes && !fences && mapped==closed);
            return;
        }
    } else assert(nx_ss_cold_submit(generation)==-EAGAIN && nx_ss_cold_hid_submit(generation)==-EAGAIN && !pending);
    assert(nx_hid_submit(generation)==-EAGAIN && !pending);
    assert(nx_host_rearm(1)==-EINVAL && nx_host_rearm(generation)==-EALREADY);
    if (mismatch) {
        changeContract=true; assert(nx_ss_submit(generation)==-EAGAIN && !pending); changeContract=false;
        ++pairId; assert(nx_ss_submit(generation)==-EAGAIN && !pending);
        assert(nx_ss_hid_submit(generation)==-EAGAIN && !pending); --pairId;
        word(0xf10b004)=1; bytes[1][0xb]=0xab; word(0x88e8010)=3;
        passive=false; reenter=true;
        assert(!nx_ss_submit(generation)); run();
        assert(reports("host=retry") && reports("step=dock") && !M::writes && !writes && mapped==closed);
        return;
    }
    unsigned saved[0x4000/4]; memcpy(saved,regions[13],sizeof saved);
    worker_xhc::Bus bus(badConfig?worker_xhc::changedConfig:wrongSpeed?worker_xhc::wrongSpeed:worker_xhc::ok,
                        gen2||capped?5:4,false,strstr(mode,"-ctx32")?32:64,
                        strstr(mode,"-pads")?18:2);
    MediaWire drive(bus,mode);
    if (disk) {
        bus.mediaSlots=true;
        mediaWire=&drive;
        assert((coldFixture?nx_ss_read_submit:nx_ss_cold_read_submit)(generation)==-EAGAIN && !pending);
        ++pairId;assert((coldFixture?nx_ss_cold_read_submit:nx_ss_read_submit)(generation)==-EAGAIN && !pending);--pairId;
    }
    bus.addressedBos=true;
    if (paired) {bus.pairedSlots=true;bus.fault=worker_xhc::notHub;}
    if (badPrefix) bus.fault=worker_xhc::bosPrefix;
    if (missingRate) bus.fault=worker_xhc::bosRate;
    if (shortRead) bus.fault=worker_xhc::bosShort;
    if (bosChanged) bus.fault=worker_xhc::bosChange;
    controller=&bus; losePipe=loss;
    memcpy(regions[9],bus.regs,sizeof bus.regs);
    passive=false; reenter=true;
    const auto submit=disk?(coldFixture?nx_ss_cold_read_submit:nx_ss_read_submit):
                                 coldFixture?(paired?nx_ss_cold_hid_submit:nx_ss_cold_submit):
                                  (paired?nx_ss_hid_submit:nx_ss_submit);
    assert(!submit(generation) && pending);
    run(); controller=nullptr;
    if (disk) {
        mediaWire=nullptr;
        assert(!pending && M::writes==16 && !M::frees && !bus.running && !bus.resets);
        assert(reports("pinned=1") && !revoked && !attachedHid);
        assert(nx_host_rearm(generation)==-EALREADY && nx_ss_read_submit(generation)<0);
        if (drive.is("-pads")) {assert(!bus.bells && reports("host=stopped"));return;}
        assert(reports("halted=1"));
        if (coldFixture) assert(reports("isolated=1") && word(0xa6f8808)==13 && !word(0x88e9c44));
        for (unsigned i=0x1b000;i<0x20000;++i) assert(!data[i]);
        if (!strstr(mode,"-ok")) {
            if (!reports("verified=0") || reports("host=hub")) fprintf(stderr,"%s %s\n",mode,line);
            assert(!reports("host=hub") && reports("verified=0"));
            if (drive.is("-tag") || drive.is("-short") || drive.is("-residue") ||
                drive.is("-line") || drive.is("-previous") || drive.is("-pipe") ||
                drive.is("-timeout") || drive.is("-hot")) assert(drive.drive.tag==6);
            if (drive.is("-badfile") || drive.is("-stale")) assert(drive.disables==2 && reports("unresolved=0"));
            if (drive.is("-disc") || drive.is("-uasp") || drive.is("-budget") || drive.is("-stream") ||
                drive.is("-unsafe")) assert(!drive.drive.tag);
            if (drive.is("-disc") || drive.is("-uasp") || drive.is("-stream") ||
                drive.is("-maxep") || drive.is("-childbos") || drive.is("-budget"))
                assert(drive.disables==2 && !drive.hub && !drive.config && !drive.drive.tag &&
                       reports("unresolved=0"));
            return;
        }
        if (!reports("verified=1")) fprintf(stderr,"%s %s\n",mode,line);
        assert(reports("host=hub") && reports("step=marker") && reports("xhc=26 result=23") &&
               reports("matched=65536 verified=1 unresolved=0") && reports("media=10 port=3"));
        assert(reports(gen2?"mbps=10000 config=3":"mbps=5000 config=3") &&
               reports(drive.child==5?"downstream=10000":"downstream=5000") &&
               drive.drive.disk.payload==128 && drive.resets==1 && drive.disables==2 &&
               !drive.config && !drive.hub && drive.events>80 && bus.event==bus.bells+2);
        return;
    }
    if (coldFixture) {
        assert(!pending && M::writes==16 && !M::frees && mapped-closed==15 && !bus.running);
        assert(nx_host_rearm(generation)==-EALREADY);
        if (coldDp || coldBrownout) {
            assert(reports("host=retained") && reports("isolated=0") && fences==20 && !bus.bells);
            return;
        }
        if (loss) {
            assert(reports("host=retained") && reports("isolated=0") && bus.bells==3 && coldSeen==3);
            return;
        }
        assert(reports("isolated=1") && word(0xa6f8808)==13 && word(0x139068)==0x80000000 &&
               word(0x13906c)==(xo?2u:0u) && !memcmp(saved,regions[13],0x1000) &&
               word(0x88e9c44)==0 && word(0x88e9c40)==0 && word(0x88e9c00)==1);
        if (coldBusy || coldVeto || coldClk || coldGateFault) {
            assert(!coldSeen && !bus.bells && !writes && reports("host=stopped") && reports("step=qmp"));
            if (coldBusy) assert(reports("reg=088e9c14") && reports("qmp=6"));
            return;
        }
        assert(coldSeen==6 && reports("cold=1 qmp=0 isolated=1") && reports("halted=1") &&
               writes==2 && !bus.resets && revoked==unsigned(paired));
        if (paired) assert(reports("host=stopped") && bus.bells==5);
        else assert(reports("host=hub") && bus.bells==9 &&
                    reports(gen2?"mbps=10000 config=3":"mbps=5000 config=3"));
        return;
    }
    // A trained SuperSpeed port must never receive a USB2 reset.
    assert(M::writes==16 && writes==2 && !bus.resets && !bus.running && word(0xa6f8808)==4 &&
           reports("pinned=1") && reports("halted=1") && mapped-closed==14 && !M::frees);
    if (paired) {
        assert(bus.bells==5 && !bus.active && reports("host=stopped") && reports("mbps=0 config=0") &&
               reports("hid=1 inputs=0 input_err=0 unresolved=0") && reports("ss_mbps=0"));
    } else if (badPrefix || missingRate || shortRead || bosChanged) {
        assert(reports("host=stopped") && reports("mbps=0 config=0") && bus.bells==8);
        assert(reports(shortRead?"result=10 ":bosChanged?"result=7 ":"result=21 "));
    } else if (loss || badConfig || wrongSpeed || capped) {
        assert(reports("host=stopped") && reports("mbps=0 config=0"));
        if (loss) assert(bus.bells==3);
        if (capped || wrongSpeed) assert(!bus.bells && reports("result=9 "));
    } else {
        for (unsigned i=0;i<256;++i) assert(!bus.mem.p[0x6000+i]);
        assert(bus.bells==9 && !bus.active && reports("host=hub") && reports("result=15 completions=9") &&
               reports(gen2?"mbps=10000 config=3":"mbps=5000 config=3"));
    }
    if (!loss) assert(!memcmp(saved,regions[13],sizeof saved));
    assert(revoked==unsigned(paired) && !pending);
}
static void duplexProbe(const char *arg,model::Screen &hw) {
    const unsigned original=fences;
    desktopCase=arg;
    scanModel=&hw;
    displayModel=&hw;
    dockFixture=true;
    hw.desktop=true;
    const auto next=[](){++generation; ++pairId; epoch+=100;};
    assert(nxHostQueue(generation,true,true,13)==-EINVAL && nxHostQueue(generation,true,false,14)==-EINVAL);
    assert(nxHostQueue(generation,false,true,13)==-EINVAL && nxHostQueue(generation,false,true,30)==-EINVAL);
    const bool system=deskCase("-native");
    auto submit=system ? nx_dock_native_submit : nx_dock_submit;
    assert(nxHostQueue(generation,true,true,38)==-EINVAL && nxHostQueue(generation,false,false,38)==-EINVAL);
    assert(submit(generation)==-EAGAIN && !pending);
    if (attention) {
        assert(nx_dock_check_submit(generation)==-EAGAIN && !pending && !mapped);
        return;
    }
    // Neither the desktop-only nor the keyboard-only audit may authorize both.
    if (deskCase("-mixed")) {
        assert(!nx_desk_check_submit(generation));run();next();
        assert(deskRead("desk=checked") && submit(generation)==-EAGAIN);
        assert(!nx_screen_check_submit(generation));run();next();
        assert(submit(generation)==-EAGAIN && !pending && !attached);
    }
    assert(!nx_dock_check_submit(generation) && pending && submit(generation)==-EBUSY);
    run();next();
    assert(!hw.writes && !hw.maps && !hw.stores && fences==original && !writes && !M::writes && !M::locks && mapped==closed);
    if (deskCase("-deny")) {
        assert(deskRead("desk=blocked") && submit(generation)==-EAGAIN && !pending);
        return;
    }
    assert(deskRead("desk=checked") && !attached && !watch);
    assert(nx_scan_submit(generation)==-EAGAIN && nx_desk_submit(generation)==-EAGAIN &&
           nx_screen_hid_submit(generation)==-EAGAIN && !pending);
    if (deskCase("-busy") || deskCase("-stale") || deskCase("-contract") || deskCase("-event") || deskCase("-irqafter")) {
        if (deskCase("-stale")) ++pairId;
        changeContract=deskCase("-contract");
        changePan=deskCase("-event");
        attention=deskCase("-irqafter");
        assert(submit(generation)==-EAGAIN && !pending && !attached);
        return;
    }
    monitor::InputHub bus(deskCase("-small")?32:64,monitor::upstream::Defect::None,generation);
    if (system) {
        bus.children.nativeMode();
        bus.children.boardNative=true;
        bus.children.attach(1,nx_usb::xhci::hid::Keyboard,nx_usb::xhci::hid::Low);
        bus.children.attach(2,nx_usb::xhci::hid::Mouse,nx_usb::xhci::hid::Full);
        bus.children.device[2].wheel();
    }
    if (deskCase("-vacant")) {
        for (unsigned j=1;j<=2;++j) {
            bus.children.device[j]={};
            bus.children.inserted[j]=deskCase("-unpowered")?0:0x100;
            bus.children.changes[j]=0;
        }
    }
    inputHub=&bus;
    memcpy(regions[9],bus.regs,sizeof bus.regs);
    if (deskCase("-change")) word(0x13906c)^=2;
    if (deskCase("-heat")) scanHeating=true;
    if (deskCase("-pin")) hw.fault=11;
    if (deskCase("-sink")) hw.wire.serviceAt=2;
    passive=false; displayWriting=true;
    assert(!submit(generation) && pending && deskRead("desk=preparing"));
    assert(nx_desk_submit(generation)==-EBUSY && submit(generation)==-EBUSY);
    run();
    assert(!pending && attached==1 && !M::locked && bus.running==bool(ownershipLost));
    if (deskCase("-change") || deskCase("-attach") || deskCase("-expired")) {
        assert(!attachedHid && !hw.writes && !hw.maps && !M::writes && !fences && !watch && deskRead("desk=blocked"));
        return;
    }
    if (system && (deskCase("-used") || deskCase("-vacant-unpowered"))) {
        assert(!attachedHid && !reportedHid && !hw.firstFrame && !hw.maps && !hw.stores && !cleanEnd);
        assert(!bus.children.enabledOutlets && !bus.children.resets);
        if (deskCase("-used")) assert(!natMock::opened && !watch);
        else assert(natMock::opened && natMock::ended && watch && ended);
        return;
    }
    if (deskCase("-vacant-unpowered")) {
        assert(!attachedHid && !watch && !signals && !hw.writes && !hw.maps && !cleanEnd);
        assert(!bus.children.assigned && !bus.children.resets && !bus.children.enabledOutlets);
        return;
    }
    if (system) {
        assert(!revoked && !attachedHid && !detachedHid && !reportedHid);
        assert(natMock::opened==1 && natMock::ended==1 && !natMock::nativeMail.online());
    } else assert(revoked==1 && (attachedHid || deskCase("-vacant")) && detachedHid==attachedHid);
    assert(bus.handoff && M::writes==16 && writes==2);
    if (deskCase("-lease")) {
        assert(!watch && !signals && !hw.writes && !hw.maps && !ended && !cleanEnd);
    } else if (deskCase("-xclock") || deskCase("-context") || deskCase("-xowner") || deskCase("-xport") ||
        deskCase("-xid") || deskCase("-xlink")) {
        assert(watch && ended && !cleanEnd && !deskRead("desk=stopped") && beats>=15 && beats<50);
        if (ownershipLost) assert(reports("host=retained") && bus.nwrite==ownershipLost &&
                                  !hw.fetching && !hw.mem && !hw.mapped && !M::frees);
    } else if (deskCase("-pulse-race") || deskCase("-pulse-vector")) {
        assert(watch && ended && !cleanEnd && serviceHold==5 && !serviceChecked && beats==35);
        assert(!hw.fetching && !hw.mem && !hw.mapped && hw.release==1);
    } else if (deskCase("-loss") || deskCase("-reject") || deskCase("-notify") || deskCase("-sink") ||
        deskCase("-proof") || deskCase("-heat") || deskCase("-no-latch") || deskCase("-pin")) {
        assert(watch && ended && !cleanEnd && !deskRead("desk=stopped"));
    } else {
        assert(watch && ended && cleanEnd && accepted>=190 && accepted==submitted && proofs>=4);
        if (deskCase("-pulse")) assert(serviceHold==5 && serviceChecked==1);
        assert(deskRead("desk=stopped") && deskRead("detached=1 reason=1"));
        assert(deskRead(deskGeometry()) && deskRead(highRate?"khz=270000":"khz=162000"));
        if (system) {
            assert(inputsSent==30 && natMock::client.during==inputsSent);
            assert(natMock::client.keys==15 && natMock::client.motion==15 && !bus.children.enabledOutlets);
            assert(natMock::totals.keys==15 && natMock::totals.mouse==15 && natMock::totals.selected==2);
            assert(bus.children.assigned==2 && bus.children.closes==2 && !bus.children.statusPending);
        } else if (deskCase("-vacant")) {
            if (deskCase("-arrive")) {
                assert(attachedHid==2 && inputsSent==2 && reportedHid==4 && watchKeys==1 && watchMouse==1);
            } else {
                assert(!attachedHid && !inputsSent && !reportedHid && !watchKeys && !watchMouse);
                assert(beats>1500 && elapsed>=32000000u && renewals>140);
            }
            assert(!bus.children.enabledOutlets);
        } else if (deskCase("-swap")) {
            assert(attachedHid==3 && inputsSent==23 && reportedHid==28 && watchKeys>=9 &&
                   bus.children.closes==3 && bus.children.assigned==3);
        } else assert(attachedHid==2 && inputsSent==30 && reportedHid>=34 && watchKeys>=16);
        assert(renewals>10 && (system ? (watchMouse==15 && watchKeys==15) :
               (watchMouse>=16 || deskCase("-vacant")) && duringDisplay==inputsSent) &&
               (bus.children.consumed>256 || deskCase("-vacant-arrive")));
        assert(bus.disabled && bus.releases==1 && bus.sets==1 && !bus.devConfig && !hw.fetching);
        assert(!hw.mem && !hw.mapped && !wired && !acquired && hw.release==1);
        assert(reports("host=hub") && reports("step=dp-dock") && reports("halted=1 mbps=480 config=3"));
    }
    next();
    assert(submit(generation)<0 && nx_dock_check_submit(generation)<0 &&
           nx_desk_check_submit(generation)<0 && nx_host_rearm(generation-1)<0 && !pending);
}
static void parkProbe(const char *arg,model::Screen &hw) {
    using namespace nx_pipe::park;
    const bool utmi=strstr(arg,"-utmi");
    const auto next=[](){++generation;++pairId;epoch+=100;};
    auto result=[](const char *what){
        return nx_park_text(line,sizeof line)>0 && strstr(line,what);
    };
    word(0x139000)=0;
    word(branch)=1;word(mux)=0;word(scratch)=utmi?13:4;
    word(nx_pipe::base)=1;word(nx_pipe::base+4)=0;word(nx_pipe::base+8)=1;
    word(nx_pipe::base+0x10)=2|(word(0xf10b004)&1);
    word(hold)=splitLanes?0:3;
    word(pcs)=0;word(pcs+0x40)=1;word(pcs+0x44)=3;word(pcs+0x14)=0;
    if (strstr(arg,"-owner")) word(nx_pipe::base)=3;
    if (strstr(arg,"-video")) word(0xaf08050)=1;
    if (strstr(arg,"-busy")) word(global+0x40c)=4;
    if (strstr(arg,"-power")) word(nx_pipe::base+0x2a18)=0x7d;
    if (strstr(arg,"-mode")) word(nx_pipe::base+0x10)^=1;
    if (strstr(arg,"-sleep")) power=false;
    assert(result("pipe=idle") && !nx_park_text(nullptr,0));
    assert(nxHostQueue(generation,false,false,15)==-EINVAL && nxHostQueue(generation,true,true,32)==-EINVAL);
    assert(nx_park_submit(generation)==-EAGAIN && !pending);
    if (attention) {
        assert(nx_park_check_submit(generation)==-EAGAIN && !mapped && !pending);
        return;
    }
    assert(!nx_park_check_submit(generation) && result("pipe=running") &&
           nx_park_submit(generation)==-EBUSY);
    run();next();
    assert(!fences && !writes && !hw.writes && !M::writes && !M::locks && mapped==closed);
    if (strstr(arg,"-deny")) {
        assert(result("pipe=blocked") && nx_park_submit(generation)==-EAGAIN && !pending);
        return;
    }
    assert(result("pipe=checked") && result("writes=0") && result("retained=0"));
    assert(nx_dock_submit(generation)==-EAGAIN && nx_desk_submit(generation)==-EAGAIN &&
           nx_screen_hid_submit(generation)==-EAGAIN && !pending);
    if (strstr(arg,"-pair") || strstr(arg,"-event") || strstr(arg,"-contract")) {
        if (strstr(arg,"-pair")) ++pairId;
        if (strstr(arg,"-event")) changePan=true;
        if (strstr(arg,"-contract")) changeContract=true;
        assert(nx_park_submit(generation)==-EAGAIN && !pending && !writes && !fences);
        return;
    }
    if (strstr(arg,"-other")) word(0x139030)=0x104;
    failParkGate=strstr(arg,"-gate");
    loseDuringPark=strstr(arg,"-loss");
    parking=true;
    assert(!nx_park_submit(generation) && result("pipe=running") && pending);
    run();next();
    parking=false;
    assert(!writes && !hw.writes && !M::writes && !M::locks && !attached && !controller && !inputHub);
    assert(!nx_park_text(line,6) && !line[0]);
    if (strstr(arg,"-other")) {
        assert(result("pipe=blocked") && !fences && !gated && mapped==closed);
        return;
    }
    assert(word(scratch)==13);
    if (failParkGate || loseDuringPark) {
        assert(result("pipe=retained") && mapped>closed && reports("host=retained") &&
               word(branch)==1 && word(nx_pipe::base)==1 && word(pcs+0x44)==3 &&
               gated==unsigned(failParkGate) && fences==3);
        assert(nx_park_submit(generation)<0 && nx_dock_check_submit(generation)<0);
        return;
    }
    assert(result("pipe=isolated") && result(utmi?"writes=7":"writes=10") &&
           result("retained=0") && gated==1 && fences==(utmi?6:9));
    assert(mapped==closed && word(branch)==0x80000000 && word(pcs)==1 && word(hold)==15);
    assert(!word(nx_pipe::base) && !word(pcs+0x44) && !word(pcs+0x40) && word(nx_pipe::base+4)==1);
    assert((word(global+0x110)&0x3800)==0x2000 && word(scratch+8)==0x10000000 && !word(scratch+0x28));
    assert(nx_park_check_submit(generation)==-EALREADY && nx_park_submit(generation)==-EALREADY);
    assert(nx_dock_submit(generation)==-EAGAIN && !pending);
    if (strstr(arg,"-launch")) {
        // Continue with the actual registers, not a second initial handoff.
        for (const unsigned pa:changed) hw.word(pa)=word(pa);
        const unsigned keep[]={branch,mux,0x139000,nx_pipe::base+8,nx_pipe::base+0x10};
        for (unsigned pa:keep) hw.word(pa)=word(pa);
        duplexProbe(arg,hw);
    }
}
static void desktopProbe(const char *arg,model::Screen &hw) {
    if (strstr(arg,"-park")) return parkProbe(arg,hw);
    if (strstr(arg,"-dock")) return duplexProbe(arg,hw);
    desktopCase=arg;
    scanModel=&hw;
    displayModel=&hw;
    const auto next=[](){ ++generation; ++pairId; epoch+=100; };
    assert(deskRead("desk=idle") && !nx_desk_text(nullptr,0));
    assert(nx_desk_submit(generation)==-EAGAIN && !pending && !hw.writes);
    assert(!nx_scan_check_submit(generation));run();next();
    assert(nx_desk_submit(generation)==-EAGAIN && !pending && !fences);
    if (deskCase("-advance")) {
        displayWriting=true;
        assert(!nx_scan_submit(generation));run();next();
        assert(nx_scan_text(line,sizeof line)>0 && strstr(line,"plane=scanned"));
        assert(hw.release==1 && hw.maps==1 && hw.unmaps==1 && !hw.fetching && !hw.mem && !hw.mapped);
        hw.stores=hw.release=hw.cleaned=0; // a new allocation, preserve hardware registers
        displayWriting=false;
    }
    hw.desktop=true;
    const auto before=fences;
    assert(!nx_desk_check_submit(generation) && pending && nx_desk_submit(generation)==-EBUSY);
    run();next();
    assert(deskRead("desk=checked") && !attached && !watch && !hw.mem && fences==before && mapped==closed);
    assert(nx_scan_submit(generation)<0 && nx_chart_submit(generation)<0 && !pending);
    if (deskCase("-stale") || deskCase("-contract") || deskCase("-event")) {
        if (deskCase("-stale")) ++pairId;
        changeContract=deskCase("-contract");
        changePan=deskCase("-event");
        assert(nx_desk_submit(generation)<0 && !pending && !attached);
        return;
    }
    if (deskCase("-heat"))scanHeating=true;
    if (deskCase("-pin")) hw.fault=11;
    if (deskCase("-sink")) hw.wire.serviceAt=2;
    displayWriting=true;
    assert(!nx_desk_submit(generation) && pending && deskRead("desk=preparing"));
    run();next();
    assert(!writes && !M::writes && !M::locks && !pending && attached==1);
    assert(!nx_desk_text(line,16) && !line[0] && !nx_desk_text(line,0));
    if (deskCase("-attach") || deskCase("-expired") || deskCase("-lease")) {
        assert(!watch && !ended && !signals && !hw.maps && !hw.stores && !fences && deskRead("desk=blocked"));
    } else {
        assert(watch && ended);
        if (hw.fault || hw.stuckSwap) {
            assert(!cleanEnd && deskRead("desk=retained") && deskRead("detached=1"));
            assert(wired && mapped>closed && reports("host=retained"));
        } else if (scanHeating || deskCase("-reject") || deskCase("-loss") ||
                   deskCase("-notify") || deskCase("-proof") || deskCase("-sink")) {
            assert(!cleanEnd && !deskRead("desk=stopped"));
            if (deskCase("-proof")) assert(proofs==2 && beats>40);
            if (deskCase("-reject")) assert(deskRead("fault=1") && deskRead("reason=3"));
            if (deskCase("-notify")) assert(deskRead("reason=3"));
        } else {
            assert(cleanEnd && proofs>=4 && accepted>=190 && accepted==submitted && beats>=200);
            assert(deskRead("desk=stopped") && deskRead("detached=1 reason=1") && !deskRead("images=0"));
            assert(deskRead(deskGeometry()) && deskRead(highRate?"khz=270000":"khz=162000"));
            assert(mapped==closed && !hw.mem && !hw.fetching && !wired && !acquired && !hw.running);
            assert(nx_aux_text(line,sizeof line)>0 && strstr(line,"aux=desktop"));
            assert(nx_chart_text(line,sizeof line)>0 && strstr(line,"chart=desktop"));
        }
    }
    assert(nx_desk_submit(generation)<0 && nx_desk_check_submit(generation)<0 &&
           nx_scan_check_submit(generation)<0 && nx_aux_check_submit(generation)<0 && !pending);
}
static void scanProbe(const char *arg,model::Screen &hw) {
    scanModel=&hw;
    displayModel=&hw;
    auto plane=[](const char *what) {
        assert(nx_scan_text(line,sizeof line)>0 && strstr(line,what));
    };
    const auto next=[](){ ++generation; ++pairId; epoch+=100; };
    plane("plane=idle");
    assert(nx_scan_submit(generation)==-EAGAIN && !pending && !hw.writes);
    assert(!nx_aux_check_submit(generation));
    run(); next();
    assert(nx_scan_submit(generation)==-EAGAIN && !fences && !pending);
    if (strstr(arg,"-advance")) {
        hw.externalPlane=false;
        displayWriting=true;
        assert(!nx_chart_submit(generation));
        run(); next();
        assert(nx_chart_text(line,sizeof line)>0 && strstr(line,"chart=sent"));
        assert(nx_aux_check_submit(generation)<0 && !pending);
        hw.externalPlane=true;
        displayWriting=false;
    }
    if (strstr(arg,"-conflict")) hw.reg(0x180fc)=16;
    if (strstr(arg,"-no-provider")) native_ufs_dpu_state=0xdead0001;
    if (strstr(arg,"-missing")) native_ufs_dpu_map=nullptr;
    if (strstr(arg,"-heat")) thermalResult=1;
    const auto prior=fences;
    assert(!nx_scan_check_submit(generation) && pending && nx_scan_submit(generation)==-EBUSY);
    plane("plane=running");
    run(); next();
    assert(!hw.stores && !hw.mem && fences==prior && mapped==closed && !M::writes);
    if (thermalResult || hw.reg(0x180fc) || !native_ufs_dpu_map || !word(0xaf0800c) ||
        native_ufs_dpu_state==0xdead0001) {
        plane("plane=blocked");
        assert(nx_scan_submit(generation)<0 && !pending);
        return;
    }
    plane("plane=checked"); plane("phase=2"); plane("stores=0");
    assert(nx_chart_submit(generation)<0 && nx_aux_submit(generation)<0 && !pending);
    if (strstr(arg,"-stale")) {
        ++pairId;
        assert(nx_scan_submit(generation)<0 && !pending && !fences);
        return;
    }
    if (strstr(arg,"-handoff")) hw.reg(0x160f4)=4;
    if (strstr(arg,"-pin")) hw.fault=11;
    if (strstr(arg,"-drop-frame")) hw.fault=15;
    if (strstr(arg,"-underrun")) hw.fault=17;
    if (strstr(arg,"-midheat")) scanHeating=true;
    if (auto *f=strstr(arg,"-fault")) descriptorFault=unsigned(f[6]-'0');
    displayWriting=true;
    assert(!nx_scan_submit(generation) && pending);
    run(); next();
    assert(!writes && !M::writes && !M::locks && !pending && !hw.fetching);
    if (hw.fault==11 || descriptorFault==8) {
        plane("plane=retained"); plane("retained=1");
        assert(acquired && wired && mapped>closed && !hw.shutdowns && reports("host=retained"));
    } else {
        assert(!wired && !acquired && !hw.mapped && !hw.mem && !cleanTo);
        if (scanHeating) {
            assert(trips>=3 && hw.stores && hw.release && hw.unmaps && thermalResult);
            plane("released=1");
        } else if (hw.fault || descriptorFault || strstr(arg,"-handoff")) {
            plane("plane=blocked");
            if (!hw.fault) assert(!hw.maps && !hw.stores);
        } else {
            plane("plane=scanned");plane("phase=7");plane("ticks=120 active=0 released=1 retained=0");
            assert(mapped==closed && hw.maps==1 && hw.unmaps==1 && hw.release==1 && hw.stores==82);
            assert(fences==hw.writes+hw.stores && !hw.running);
            assert(nx_aux_text(line,sizeof line)>0 && strstr(line,"aux=scanout") && strstr(line,"step=dp-scan"));
            assert(nx_chart_text(line,sizeof line)>0 && strstr(line,"chart=scanout") &&
                   strstr(line,splitLanes && !highRate?"width=1280 height=720":"width=1920 height=1080"));
        }
    }
    assert(!nx_scan_text(line,16) && !line[0]);
    assert(nx_scan_check_submit(generation)<0 && nx_aux_check_submit(generation)<0 &&
           nx_scan_submit(generation)<0 && !pending);
}
static void monitorProbe(const char *arg) {
    const bool chart=!strncmp(arg,"aux-chart",9);
    attention=strstr(arg,"-irq")!=nullptr;
    irqChain=!strcmp(arg,"aux-chain");
    const bool train=chart || !strncmp(arg,"aux-rbr",7);
    const bool reverse=strstr(arg,"-reverse")!=nullptr;
    splitLanes=strstr(arg,"-split")!=nullptr;
    const bool utmi=strstr(arg,"-utmi")!=nullptr;
    const bool warm=strstr(arg,"-warm")!=nullptr;
    const bool deny=strstr(arg,"-deny")!=nullptr;
    const bool changed=strstr(arg,"-changed")!=nullptr;
    const bool advance=!strncmp(arg,"aux-advance",11);
    generation=8;
    passive=idleDock=hpd=screenFixture=screenMode=true;
    negotiated=0x406b0000;
    bytes[1][0xa]=0x19;
    if (reverse) {word(0xf10b004)=1; bytes[1][0xb]=0xab;}
    model::Screen hw(reverse,!warm,splitLanes);
    model::Board plain(reverse,!warm);
    const bool desktop=!strncmp(arg,"aux-desk",8);
    const bool scan=desktop || !strncmp(arg,"aux-scan",8);
    model::Board &b=scan?static_cast<model::Board &>(hw):plain;
    if (splitLanes) b.split();
    highRate=strstr(arg,"-hbr")!=nullptr;
    if (highRate) b.wire.hbr(reverse?10:30);
    else if (splitLanes && !scan && !train) b.wire.rateCode=30;
    if (!strcmp(arg,"aux-rbr-irq-first")) b.wire.serviceAt=1;
    if (!strcmp(arg,"aux-rbr-irq-second")) b.wire.serviceAt=2;
    if (warm) {b.word(0x139000)=0; b.word(0x139068)=1;}
    if (utmi) {
        b.word(0x139000)=0;
        b.word(0x139068)=strstr(arg,"-live")?1:0x80000000;
        b.word(0x13906c)=strstr(arg,"-xo")?2:0;
        word(0xa6f8808)=strstr(arg,"-scratch")?4:13;
        if (strstr(arg,"-divider")) word(0x13905c)=1;
        if (strstr(arg,"-active")) word(0xa60c704)|=0x80000000;
    }
    if (advance) b.prepareChart();
    if (train) {
        if (chart) b.prepareChart(); else b.prepareLink();
        if (!strcmp(arg,"aux-chart-no-frame")) b.videoFault=6;
        if (!strcmp(arg,"aux-rbr-busy")) b.word(0xaf08068)=1;
        if (!strcmp(arg,"aux-rbr-noeq")) b.wire.channel=AuxWire::NoAlignment;
    }
    displayModel=&b;
    for (unsigned i=0;i<b.size;++i) word(b.regs[i].addr)=b.regs[i].value;
    if (scan) {
        word(0xaf0800c)=strstr(arg,"-no-clock")?0:1;
        if (desktop) desktopProbe(arg,hw); else scanProbe(arg,hw);
        return;
    }
    if (!strcmp(arg,"aux-rail")) bytes[8][0x40]=bytes[8][0x42]=128;
    if (!strcmp(arg,"aux-nack")) b.wire.fault=AuxWire::Nack;
    if (!strcmp(arg,"aux-missing")) b.word(0xf15a004)=0;
    auto result=[](const char *what) {
        assert(nx_aux_text(line,sizeof line)>0 && strstr(line,what));
    };
    result("aux=idle");
    assert(!nx_aux_text(nullptr,sizeof line) && !nx_aux_text(line,0));
    assert(nx_chart_submit(generation)==-EAGAIN && nx_rbr_submit(generation)==-EAGAIN && nx_aux_submit(generation)==-EAGAIN);
    assert(!nx_aux_check_submit(generation) && pending && nx_screen_audit_submit(generation)==-EBUSY);
    result("aux=running");
    run();
    assert(!M::locks && !M::writes && !fences && !b.writes && mapped==closed);
    assert(nx_aux_submit(generation)<0 && !pending);
    ++generation; ++pairId; epoch+=100;
    if (deny) {
        result("aux=blocked");
        assert(nx_chart_submit(generation)<0 && !pending && !fences && !M::writes);
        return;
    }
    if (!strcmp(arg,"aux-rail") || !strcmp(arg,"aux-missing")) {
        result("aux=blocked");
        result(!strcmp(arg,"aux-rail")?"page=5c3":"reg=0f15a004");
        assert(nx_aux_submit(generation)<0 && !pending);
        return;
    }
    result("aux=checked");result("writes=0");
    assert(nx_screen_hid_submit(generation)<0 && !pending);
    if (!strcmp(arg,"aux-irq-lost")) {
        attention=false;
        assert(nx_aux_submit(generation)<0 && !pending && !fences);
        return;
    }
    if (!strcmp(arg,"aux-event")) changePan=true;
    if (!strcmp(arg,"aux-contract")) changeContract=true;
    if (!strcmp(arg,"aux-old")) epoch+=4000;
    if (changePan || changeContract || epoch>=9000) {
        assert(nx_aux_submit(generation)<0 && !pending && !fences);
        return;
    }
    displayWriting=true; reenter=true;
    assert(!(chart?nx_chart_submit(generation):train?nx_rbr_submit(generation):nx_aux_submit(generation)) && nx_host_submit(generation)==-EBUSY);
    assert(nx_rbr_submit(generation)==-EBUSY && nx_aux_submit(generation)==-EBUSY);
    if (!strcmp(arg,"aux-drop")) hpd=false;
    if (changed) b.word(0x13906c)=word(0x13906c)=2;
    run();
    assert(!writes && !M::writes && !M::locks && mapped==closed && !pending);
    if (utmi) assert(word(0xa6f8808)==13 && word(0x13906c)==b.word(0x13906c) &&
                     word(0x139068)==b.word(0x139068) && !word(0x139000));
    if (!hpd || changed) {result("aux=blocked"); assert(!fences);}
    else if (b.wire.serviceAt) {
        assert(b.wire.serviceReads==b.wire.serviceAt && !b.wire.linkWrites && !b.firstFrame);
        result("aux=blocked");result("restored=1");result("err=10 edid=0");
    }
    else if (chart) {
        assert(b.wire.serviceReads==(attention?2u:0u));
        assert(nx_chart_text(line,sizeof line)>0 && strstr(line,"restored=1"));
        if (b.videoFault) {
            assert(strstr(line,"chart=blocked") && !strstr(line,"chart=sent"));
            result("aux=blocked");
        } else {
            assert(strstr(line,"chart=sent") && strstr(line,"ticks=120") && strstr(line,"idle=1"));
            assert(strstr(line,splitLanes && !highRate?"width=1280 height=720":"width=1920 height=1080"));
            result("aux=pattern");result("step=dp-chart");
        }
        assert(b.firstFrame && b.pushes==1 && b.shutdowns==1 && !b.running);
    }
    else if (train) {
        assert(nx_rbr_text(line,sizeof line)>0);
        if (!strcmp(arg,"aux-rbr-busy") || !strcmp(arg,"aux-rbr-noeq")) {
            assert(strstr(line,"rbr=blocked") && !strstr(line,"stable=1"));
            result("aux=blocked");
        } else {
            assert(strstr(line,"rbr=trained") && strstr(line,"stable=1") && strstr(line,"source_idle=1"));
            assert(strstr(line,splitLanes?"tx_lanes=2":"tx_lanes=4"));
            assert(strstr(line,highRate?"khz=270000":"khz=162000"));
            result("aux=trained");result("step=dp-rbr");
            assert(b.wire.commands>66 && b.shutdowns==1 && b.writes==fences);
        }
        result("restored=1");
        assert(!nx_rbr_text(line,16) && !line[0]);
    }
    else if (b.wire.fault==AuxWire::Nack) {result("aux=blocked");result("restored=1");result("edid=0");}
    else {
        result("aux=read");
        result("restored=1");result("edid=256");result("width=1920 height=1080 hz=60");
        assert(b.wire.serviceReads==((attention || irqChain)?2u:0u));
        assert(b.wire.commands==66+b.wire.serviceReads && b.writes && fences==b.writes);
        assert(!nx_aux_text(line,32) && !line[0]);
    }
    assert(reports("host=idle") && !M::writes);
    ++generation; ++pairId; hpd=true;
    if (!b.wire.serviceAt && !b.wire.fault && !changed && !chart &&
        !strstr(arg,"-drop") && !strstr(arg,"-busy") && !strstr(arg,"-noeq")) {
        // No new generation can directly reuse a restored stage.
        epoch+=5000;
        assert(nx_chart_submit(generation)<0 && !pending);
        changeContract=true;
        assert(nx_aux_check_submit(generation)<0 && !pending);
        changeContract=false;changePan=true;
        assert(nx_aux_check_submit(generation)<0 && !pending);
        changePan=false;
        if (!advance) return;
        for (unsigned stage=6;stage<=7;++stage) {
            displayWriting=false;
            const auto before=fences;
            assert(!nx_aux_check_submit(generation) && pending);
            run();
            result("aux=checked");result("writes=0");
            assert(before==fences && !M::writes);
            ++generation;++pairId;epoch+=100;
            assert(nx_aux_submit(generation)<0 && !pending);
            if (stage==7) assert(nx_rbr_submit(generation)<0 && !pending);
            displayWriting=true;
            if (strstr(arg,"-caps")) b.wire.lanes=2;
            if (strstr(arg,"-fail")) b.wire.channel=AuxWire::NoAlignment;
            assert(!(stage==6?nx_rbr_submit(generation):nx_chart_submit(generation)));
            run();
            assert(before<fences && !M::writes && !M::locks && mapped==closed);
            ++generation;++pairId;epoch+=100;
            if (strstr(arg,"-caps") || strstr(arg,"-fail")) {
                result("aux=blocked");
                if (strstr(arg,"-caps")) {
                    // AUX bias also uses the DP PHY power register.
                    // The link must not begin any DPCD configuration.
                    result("err=8 edid=0");
                    assert(!b.wire.linkReads && !b.wire.linkWrites &&
                           !b.shutdowns && !b.firstFrame);
                }
                break;
            }
            result(stage==6?"aux=trained":"aux=pattern");
            result("restored=1");
            assert(b.shutdowns==stage-5 && b.pushes==stage-6);
        }
    }
    assert(nx_aux_check_submit(generation)<0 && !pending);
}

static void guardTimes() {
    using namespace nx_hid_watch;
    for (unsigned test=0;test<7;++test) {
        Thermal t;
        uint64_t now=0;
        unsigned calls=0;
        auto clock=[&](){return now;};
        auto sample=[&](){
            if (++calls==1) return 0;
            if (test==2) now+=100;
            if (test==3) --now;
            if (test==4) now+=99;
            return test==0?1:test==1?-1:0;
        };
        assert(t.check(clock,sample)==Ok && calls==1);
        now=999; assert(t.check(clock,sample)==Ok && calls==1);
        now=test==5?1500:1000;
        const auto expected=test==0?Heat:test==4 || test==6?Ok:Sensor;
        assert(t.check(clock,sample)==expected && calls==(test==5?1u:2u));
        if (test==6) { now=999; assert(t.check(clock,sample)==Sensor); }
        else { now+=3000; assert(t.check(clock,sample)==(test==0?Heat:Sensor)); }
        assert(calls==(test==5?1u:2u));
    }
}
int main(int argc,char **argv) {
    guardTimes();
    assert(argc==2);
    setup();
    assert(nx_host_text(nullptr,8)==0 && !nx_host_text(line,0) && reports("host=idle gen=0"));
    assert(nx_host_worker_state()==0);
    assert(nx_host_submit(0)==-EINVAL && nx_host_submit(1)==-EINVAL);
    assert(nx_native_submit(2)==-EINVAL && nx_native_submit(3)==-EAGAIN);
    assert(nxHostQueue(3,true,true,35)==-EINVAL && nxHostQueue(3,false,false,36)==-EINVAL);
    assert(nxHostQueue(3,false,true,42)==-EINVAL && nx_dock_native_submit(2)==-EINVAL);
    assert(nx_native_outlet_submit(2)==-EINVAL && nx_native_outlet_submit(3)==-EAGAIN);
    assert(nxHostQueue(3,true,true,39)==-EINVAL && nxHostQueue(3,false,false,41)==-EINVAL);
    assert(nx_hid_outlet_submit(1)==-EINVAL && nx_hid_outlet_submit(2)==-EAGAIN);
    assert(nxHostQueue(2,false,false,16)==-EINVAL && nxHostQueue(2,true,true,17)==-EINVAL);
    assert(nxHostQueue(2,false,true,19)==-EINVAL && nxHostQueue(2,true,false,20)==-EINVAL);
    bootOk=false; assert(nx_host_submit(2)==-EINVAL); bootOk=true;
    assert(nx_host_submit(8)==-EAGAIN);
    createFails=true; assert(nx_host_submit(2)==-ENOMEM && reports("host=idle gen=0"));
    assert(nx_host_worker_state()==0);
    createFails=false; assert(!created && !mapped && !pending);
    assert(nx_hid_submit(generation)==-EAGAIN && !pending);
    if (!strncmp(argv[1],"rp-",3)) {testReplug(argv[1]);return 0;}
    if (!strncmp(argv[1],"pc-",3)) {testComputer(argv[1]);return 0;}
    if (!strncmp(argv[1],"aux-",4)) {monitorProbe(argv[1]);return 0;}
    if (!strncmp(argv[1],"ss-",3)) { superSpeed(argv[1]);return 0; }
    const bool utmi=strstr(argv[1],"-utmi")!=nullptr;
    const bool changeRoute=utmi && strstr(argv[1],"change");
    if (utmi) {
        word(0x139068)=strstr(argv[1],"running")?1:0x80000000;
        word(0x13906c)=strstr(argv[1],"xo")?2:0;
        word(0xa6f8808)=13;
    }
    if (!strncmp(argv[1],"hid-",4)) {
        assert(nx_hid_diag_text(line,sizeof line)==8 && !strcmp(line,"hid=idle"));
        const bool flip=!strcmp(argv[1],"hid-flip");
        const bool outlets=!strcmp(argv[1],"hid-outlets");
        const bool source=!outlets && strncmp(argv[1],"hid-pd",6)!=0;
        if (source) {
            negotiated=0x403d0000; bytes[1][6]=0; bytes[1][8]=8;
            bytes[1][0xa]=0xb9; bytes[1][0xb]=0xc9;
        }
        passive=true;
        assert(!nx_host_audit_submit(generation)); run();
        assert(auditResult("audit=pass") && !M::writes && !trips);
        if (!strcmp(argv[1],"hid-sensor")) thermalResult=-EIO;
        if (!strcmp(argv[1],"hid-heat")) thermalResult=1;
        passive=false;
        assert(nx_hid_submit(generation)==-EALREADY);
        ++generation;
        assert(nx_hid_submit(generation)==-EAGAIN);
        ++pairId;
        if (flip) {bytes[1][0xb]=0xcb;word(0xf10b004)=1;}
        if (changeRoute) word(0x13906c)=2;
        reenter=true;
        if (source) assert(nx_hid_outlet_submit(generation)==-EAGAIN && !pending);
        assert(!(outlets?nx_hid_outlet_submit(generation):nx_hid_submit(generation)));
        assert(nx_hid_diag_text(line,sizeof line)==8 && !strcmp(line,"hid=busy"));
        run();
        assert(nx_hid_diag_text(line,sizeof line)>8 && strstr(line,"hid=done gen=3 ") &&
               strstr(line,"ports=0 powered=00000000 connected=00000000"));
        assert(reports(" hid=1 inputs=0 input_err=0 unresolved=0"));
        assert(trips==1);
        if (thermalResult) {
            assert(!writes && !M::writes && !revoked && reports("host=retry") &&
                   reports(thermalResult>0?"step=heat":"step=tsens") && reports("dma=0 pinned=0"));
            const auto attempts=created;
            assert(nx_host_rearm(generation-1)==-EALREADY && reports("host=retry"));
            assert(!nx_host_rearm(generation) && reports("host=idle gen=0") && auditResult("audit=idle"));
            assert(nx_host_rearm(generation)==-EALREADY && created==attempts);
            assert(nx_host_audit_submit(generation)==-EALREADY && nx_hid_submit(generation)==-EALREADY);
            ++generation;
            assert(nx_host_audit_submit(generation)==-EALREADY);
            ++pairId;
            assert(nx_hid_submit(generation)==-EAGAIN && !pending && !writes && !M::writes);
            thermalResult=0; passive=reenter=true;
            assert(!nx_host_audit_submit(generation));run();
            assert(auditResult("audit=pass"));
            passive=false; reenter=true; ++generation; ++pairId;
            assert(!nx_hid_submit(generation));run();
            assert(writes==2 && M::writes==16 && revoked==1 && reports("step=hub") &&
                   nx_host_rearm(generation)==-EALREADY);
            return 0;
        }
        if (utmi) assert(word(0xa6f8808)==13 &&
            word(0x13906c)==((changeRoute || strstr(argv[1],"xo"))?2u:0u) &&
            word(0x139068)==(strstr(argv[1],"running")?1u:0x80000000u));
        if (changeRoute) {
            assert(!writes && !M::writes && !revoked && reports("step=clock-change") && reports("host=retry"));
        } else if (flip) {
            assert(!writes && !M::writes && !revoked && reports("step=dock"));
        } else {
            // No fake xHC in this mode: reach the capability guard, then
            // stop without writing any controller register.
            assert(writes==2 && M::writes==16 && revoked==1 && reports("step=hub"));
        }
        return 0;
    }
    if (!strncmp(argv[1],"dpair",5)) {
        const bool stepped=!strncmp(argv[1],"dpair-s6g",9);
        if (stepped) { bytes[3][0x40]=uint8_t(1860); bytes[3][0x42]=uint8_t(1864); }
        generation=10; epoch=4150000;
        passive=idleDock=screenFixture=screenMode=true;
        bytes[1][0xa]=0x19; negotiated=0x406b0000;
        assert(nx_dpair_submit(generation)==-EAGAIN);
        highVoltage=true; assert(nx_dpair_check_submit(generation)==-EAGAIN);
        highVoltage=false;
        assert(!nx_screen_audit_submit(generation)); run();
        assert(auditResult("audit=observed") && !writes && !M::writes);
        ++generation; ++pairId; epoch+=180;
        assert(nx_dpair_submit(generation)==-EAGAIN);
        assert(!nx_dpair_check_submit(generation)); run();
        assert(auditResult("audit=dpair") && auditResult("display=cc1"));
        assert(!writes && !M::writes && mapped==closed);
        ++generation; ++pairId; epoch+=200;
        assert(nx_screen_hid_submit(generation)==-EAGAIN && nx_hid_submit(generation)==-EAGAIN);
        changeContract=!strcmp(argv[1],"dpair-pd");
        changePan=!strcmp(argv[1],"dpair-event");
        if (!strcmp(argv[1],"dpair-old")) epoch+=4000;
        if (changePan || changeContract || !strcmp(argv[1],"dpair-old")) {
            assert(nx_dpair_submit(generation)==-EAGAIN && !pending && !M::writes && !writes);
            return 0;
        }
        passive=false;
        const bool outlets=!strcmp(argv[1],"dpair-outlets");
        assert(!(outlets?nx_hid_outlet_submit(generation):nx_dpair_submit(generation)));
        if (changeRoute) word(0x13906c)=2;
        if (!strcmp(argv[1],"dpair-edge")) smCase=1;
        if (!strcmp(argv[1],"dpair-repeat")) smCase=2;
        if (!strcmp(argv[1],"dpair-vsafe0")) smCase=3;
        if (!strcmp(argv[1],"dpair-direction")) smCase=4;
        if (!strcmp(argv[1],"dpair-flip")) { bytes[1][0xb]=0xab; word(0xf10b004)=1; }
        if (!strcmp(argv[1],"dpair-after")) changePan=true;
        const bool railChanged=!strcmp(argv[1],"dpair-s6g-changed");
        if (railChanged) bytes[3][0x42]=uint8_t(1856);
        reenter=true;
        run();
        if (smCase>1) assert(smReads==(smCase==4?2u:4u));
        if (smCase==1) assert(smReads>10);
        const auto per=stepped?74u:70u;
        assert(railTransfers>=per*3 && !(railTransfers%per));
        if (railChanged) {
            assert(!writes && !M::writes && !revoked && reports("step=rails"));
            assert(railResult("rail=-7 page=6aa") && railResult("/1860/1856"));
            return 0;
        }
        if (stepped) assert(railResult("verified_step=1") && railResult("/1860/1864"));
        if (utmi) assert(word(0xa6f8808)==13);
        if (stepped || outlets || !strcmp(argv[1],"dpair") || smCase==1 || (utmi && !changeRoute)) {
            assert(writes==2 && M::writes==16 && revoked==1 && reports("step=hub"));
        } else assert(!writes && !M::writes && !revoked && reports("host=retry"));
        return 0;
    }
    if (!strncmp(argv[1],"pin-c",5) || !strncmp(argv[1],"pin-d",5)) {
        splitLanes=argv[1][4]=='d';
        generation=8;
        passive=idleDock=hpd=screenFixture=screenMode=true;
        bytes[1][0xa]=0x19;
        negotiated=0x406b0000;
        assert(nx_screen_hid_submit(generation)==-EAGAIN);
        // Telemetry is never eligible, even for an unchanged 5 V dock.
        assert(!nx_screen_audit_submit(generation)); run();
        assert(auditResult("audit=observed") && !writes && !M::writes);
        ++generation; ++pairId; epoch+=100;
        assert(nx_screen_hid_submit(generation)==-EAGAIN && !pending);
        highVoltage=true;
        assert(nx_screen_check_submit(generation)==-EAGAIN && !pending);
        highVoltage=false;
        assert(!nx_screen_check_submit(generation)); run();
        assert(auditResult("audit=checked") && auditResult("display=cc1"));
        assert(!writes && !M::writes && mapped==closed);
        passive=false;
        ++generation;
        assert(nx_screen_hid_submit(generation)==-EAGAIN);
        ++pairId;
        assert(nx_hid_submit(generation)==-EAGAIN && !pending);
        epoch+=!strcmp(argv[1],"pin-c-old")?4000:100;
        if (!strcmp(argv[1],"pin-d-changed")) {
            splitLanes=false;
            assert(nx_screen_hid_submit(generation)==-EAGAIN && !pending && !writes && !M::writes);
            return 0;
        }
        if (!strcmp(argv[1],"pin-c-flip")) {bytes[1][0xb]=0xab; word(0xf10b004)=1;}
        changeContract=!strcmp(argv[1],"pin-c-pd");
        changePan=!strcmp(argv[1],"pin-c-event");
        if (changePan || changeContract || word(0xf10b004) || !strcmp(argv[1],"pin-c-old")) {
            assert(nx_screen_hid_submit(generation)==-EAGAIN && !pending && !writes && !M::writes);
            assert(reports("host=idle gen=0"));
            // A rejected stale pair must not consume the one-shot slot.
            passive=true;
            assert(!nx_screen_check_submit(generation)); run();
            assert(auditResult("audit=checked") && !writes && !M::writes);
            return 0;
        }
        const bool outlets=!strcmp(argv[1],"pin-c-outlets");
        assert(!(outlets?nx_hid_outlet_submit(generation):nx_screen_hid_submit(generation)));
        if (!strcmp(argv[1],"pin-c-hpd")) hpd=false;
        if (!strcmp(argv[1],"pin-c-after")) changePan=true;
        reenter=true;
        run();
        if (outlets || !strcmp(argv[1],"pin-c") || splitLanes || utmi) {
            assert(writes==2 && M::writes==16 && revoked==1 && reports("step=hub"));
            assert(reports(" hid=1") && reports("result=1 "));
        } else {
            assert(!writes && !M::writes && !revoked && !pending && reports("host=retry"));
        }
        return 0;
    }
    if (!strcmp(argv[1],"screen")) {
        generation=8;
        passive=idleDock=hpd=screenFixture=true;
        bytes[1][0xa]=0x19;
        assert(nx_screen_audit_submit(generation)==-EAGAIN && !pending);
        negotiated=0x406b0000;
        auto check=[](const char *state,const char *suffix,bool lost=false) {
            reenter=true;
            const auto start=mapped;
            assert(!nx_screen_audit_submit(generation) && auditResult("audit=running"));
            assert(nx_screen_audit_submit(generation)==-EBUSY);
            if (lost) ++pairId;
            run();
            assert(auditResult(state) && auditResult(suffix) && auditResult("writes=0 dma=0"));
            assert(reports("host=idle gen=0") && closed==mapped && mapped-start<=10);
            assert(!M::writes && !M::locks && !writes && !fences && !pending);
            assert(nx_screen_audit_submit(generation)==-EALREADY);
            ++generation; ++pairId;
            // Even a clean observation must not replace a normal HID audit.
            assert(nx_hid_submit(generation)==-EAGAIN && !pending);
        };
        check("audit=observed","display=cc1");
        withdrawn=true;
        check("audit=observed","display=cc1");
        word(0xf10b004)=1;
        check("audit=blocked","display=unknown");
        bytes[1][0xb]=0xab;
        check("audit=observed","display=cc2");
        missingAck=true; check("audit=blocked","step=dock"); missingAck=false;
        check("audit=blocked","step=rails",true);
        word(0x15001c)=0;
        word(0x139060)=0;
        check("audit=blocked","reg=0015001c value=00000000");
        word(0x15001c)=0x10000;
        check("audit=blocked","reg=00139060 value=00000000");
        word(0x139060)=1;
        word(0x1fd5108)=0;
        check("audit=blocked","reg=01fd5108 value=00000000");
        word(0x1fd5108)=1;
        word(0x13905c)=2;
        check("audit=blocked","reg=0013905c value=00000002");
        return 0;
    }
    if (!strcmp(argv[1],"audit")) {
        passive=highVoltage=idleDock=true;
        negotiated=0x406b0000;
        assert(railResult("supplies=none"));
        assert(auditResult("audit=idle") && nx_host_audit_submit(generation-1)==-EINVAL);
        assert(nx_host_audit_submit(generation+1)==-EAGAIN && nx_host_submit(generation)==-EAGAIN);
        createFails=true; assert(nx_host_audit_submit(generation)==-ENOMEM && auditResult("audit=idle"));
        createFails=false;
        auto observe=[](const char *want,bool changed=false) {
            reenter=true;
            const unsigned start=mapped;
            assert(!nx_host_audit_submit(generation) && auditResult("audit=running") && reports("host=busy"));
            assert(railResult("supplies=busy"));
            assert(nx_host_audit_submit(generation)==-EBUSY);
            if (changed) ++pairId;
            run();
            assert(auditResult(want) && auditResult("writes=0 dma=0"));
            assert(reports("host=idle gen=0") && mapped==closed && mapped-start<=10);
            assert(!writes && !M::writes && !M::locks && !fences && !M::frees && !pending);
            assert(nx_host_audit_submit(generation)==-EALREADY);
            highVoltage=false;
            assert(nx_host_submit(generation)==-EALREADY);
            highVoltage=true;
            ++generation;
        };
        for (unsigned i=1;i<=10;++i) {failMap=calls+i; observe("step=maps");}
        observe("audit=blocked",true);
        hpd=true; observe("step=dock"); hpd=false;
        missingAck=true; observe("audit=blocked"); missingAck=false;
        bytes[3][0x40]=uint8_t(1900); observe("rail=-9 page=6aa");
        assert(railResult("s6g=1c11/87878787/80/1900/1856") && railResult("l5b=04b3/80808080/80/3104/3104"));
        char tiny[10]{};
        assert(!nx_host_rails_text(tiny,sizeof tiny) && !tiny[0] && !nx_host_rails_text(nullptr,9));
        bytes[3][0x40]=uint8_t(1856);
        bytes[4][0x46]=0; observe("page=1cf"); bytes[4][0x46]=0x80;
        word(0x13905c)=2; observe("reg=0013905c value=00000002"); word(0x13905c)=0;
        word(0xa60c40c)=4; observe("reg=0a60c40c"); word(0xa60c40c)=0;
        observe("audit=pass");
        assert(auditResult("step=handoff rail=2 page=000 phy=3 err=0"));
        assert(!auditResult(" otg="));
        // Unpowered 27867a2 hub. Even on the observed CC2/CC1 pairs
        // there is no role selection, no DMA, and no PHY mapping.
        idleDock=false; negotiated=0x403d0000;
        bytes[1][6]=0; bytes[1][8]=8;
        bytes[1][0xa]=0xb9; bytes[1][0xb]=0xc9;
        observe("audit=pass"); assert(auditResult(" otg=cc1"));
        bytes[1][0xb]=0xcb;
        observe("audit=blocked"); assert(auditResult(" otg=unknown"));
        word(0xf10b004)=1;
        observe("audit=pass"); assert(auditResult(" otg=cc2"));
        // A simultaneous change of both observations after dock()
        // remains locally consistent but must invalidate the audit.
        flipAfter=3; observe("audit=blocked");
        assert(!flipAfter && auditResult("step=handoff") && auditResult(" otg=cc2"));
        observe("audit=blocked",true);
        idleDock=true; observe("audit=blocked"); idleDock=false;
        bytes[1][8]=4; observe("audit=blocked"); bytes[1][8]=8;
        bytes[1][0xa]=0xb8; observe("audit=blocked"); bytes[1][0xa]=0xb9;
        bytes[1][0xb]=0xcd; observe("audit=blocked"); // VCONN overcurrent
        bytes[1][0xb]=0xd9; observe("audit=blocked"); // VBUS error
        bytes[1][0xb]=0xe9; bytes[1][0xa]=0x39; observe("audit=blocked");
        bytes[1][0xb]=0xc9; bytes[1][0xa]=0xb9;
        word(0xa60c40c)=4; observe("reg=0a60c40c"); word(0xa60c40c)=0;
        observe("audit=pass"); assert(auditResult(" otg=cc1"));
        // A later ordinary 5 V request still has to pass all real checks.
        passive=highVoltage=false;
        // Even if the simulated PMIC incorrectly offered the source token
        // to the writer, Machine must reject it before reserving DMA.
        retry("step=dock");
        assert(!writes && !M::writes && !M::locks && !fences && !M::frees);
        negotiated=0x402b0000;
        bytes[1][6]=2; bytes[1][8]=0x80; bytes[1][0xa]=0x39; bytes[1][0xb]=0xa9;
        bytes[4][0x46]=0; retry("step=rails"); bytes[4][0x46]=0x80;
        assert(auditResult("audit=pass") && reports("host=retry"));
        return 0;
    }
    if (!strcmp(argv[1],"retry")) {
        for (unsigned i=1;i<=13;++i) { failMap=calls+i; retry("step=maps"); }
        queue(); ++pairId; run();
        assert(reports("host=retry") && reports("step=dock") && mapped==closed);
        ++generation;
        createFails=true; assert(nx_host_submit(generation)==-ENOMEM && reports("host=retry"));
        createFails=false;
        negotiated=0x402b5a44; retry("step=dock"); negotiated=0x402b0000;
        idleDock=true;
        retry("step=dock"); // DP pin D but the GET still lacks ALT.
        negotiated=0x406b0000;
        hpd=true; retry("step=dock"); hpd=false;
        missingAck=true; retry("step=dock"); missingAck=false;
        negotiated=0x406b0800; retry("step=dock");
        idleDock=false; negotiated=0x402b0000;
        power=false; retry("step=dock"); power=true;
        bytes[4][0x46]=0; retry("step=rails"); bytes[4][0x46]=0x80;
        word(0xa60c40c)=4; retry("step=handoff"); word(0xa60c40c)=0;
        M::busy=true; retry("step=dma"); assert(reports("dma=-22") && M::frees==1);
        assert(nx_host_rearm(generation-1)==-EALREADY);
        M::busy=false;
        M::reg(0x804)=0x80000040; retry("step=dma");
        assert(reports("dma=-4") && M::frees==2 && !fences && !writes);
        return 0;
    }
    const bool refused=!strcmp(argv[1],"store");
    const bool changed=!strcmp(argv[1],"hub-changed");
    raiseHpd=!strcmp(argv[1],"hub-hpd");
    const bool dpHub=raiseHpd || !strcmp(argv[1],"hub-dp-idle");
    if (!strcmp(argv[1],"dp-idle") || dpHub) {
        idleDock=true;
        negotiated=0x406b0000;
        bytes[1][0xb]=0x29;
    }
    if (changed || !strcmp(argv[1],"hub") || dpHub) {
        hub(changed);
        return 0;
    }
    if (refused) M::failStore=15;
    unplug=!strcmp(argv[1],"unplug");
    rejectRepeater=!strcmp(argv[1],"phy");
    queue(); run();
    assert(reports("pinned=1") && !reports("host=hub") && !M::frees && mapped==13 && !closed);
    if (refused) {
        assert(reports("host=retained") && reports("step=dma") && reports("dma=-18") &&
               M::writes==15 && !writes && !fences);
    } else if (unplug) {
        assert(reports("host=stopped") && reports("step=power") && !writes && !fences);
    } else if (rejectRepeater) {
        assert(reports("host=retained") && reports("step=phy") && writes==1 && !fences);
    } else {
        // Deliberately invalid xHC capability data, before any xHC writes.
        assert((idleDock || !strcmp(argv[1],"geometry")) && reports("host=stopped") &&
               reports("step=hub") && reports("result=1 ") && reports("completions=0") &&
               reports("mbps=0") && M::locks==2 && writes==2 && fences);
    }
    ++generation; unplug=false;
    assert(nx_host_submit(generation)==-EALREADY && !pending && !closed);
    assert(nx_host_rearm(generation)==-EALREADY && !pending && !closed);
}
