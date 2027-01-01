// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J, USB2 host and opt-in boot HID trial. The entry is a
// generation-bound root request, never a boot task, interrupt or read.
// One worker owns the mappings. Keep published memory until next boot.
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include "NxAdspOnline.h"
#include "NxHostDma.h"
#include "NxAcmLive.h"
#include "NxHostPhy.h"
#include "NxPipeCold.h"
#include "QcomQmpUsb3.h"
#include "NxHostRails.h"
#include "BoardClock.h"
#include "NxHub.h"
#include "NxXhciReplug.h"
#include "NxUsbHid.h"
#include "NxHidWatch.h"
#include "NxDpProbe.h"
#include "NxPipePark.h"
#include "NxDpuMemory.h"
#include "NxDpPresenter.h"
extern "C" bool nx_desktop_begin(unsigned,unsigned);
extern "C" unsigned nx_pc_input(unsigned);
extern "C" bool nx_pc_begin(unsigned,unsigned);
extern "C" bool nx_pc_network_ready();
extern "C" bool nx_desktop_hid_begin(unsigned,unsigned);
extern "C" int nx_desktop_attention(unsigned,unsigned *);
extern "C" bool nx_desktop_proof(unsigned,unsigned);
extern "C" void *nx_external_prepare();
extern "C" bool nx_external_signal(void *);
extern "C" bool nx_hid_watch_begin(unsigned,unsigned,unsigned);
extern "C" bool nx_native_watch_ready(unsigned,unsigned,unsigned);
extern "C" nx_usb::xhci::native::Service *nx_native_open(unsigned);
extern "C" void nx_native_end(unsigned);
extern "C" bool nx_native_drained(unsigned);
extern "C" nx_usb::xhci::native::Service *nx_native_reopen(unsigned,unsigned);
extern "C" bool nx_hid_replug_arm(unsigned,unsigned,unsigned,unsigned,bool,bool);
extern "C" int nx_hid_watch_live(unsigned);
extern "C" void nx_hid_watch_end(unsigned,bool,unsigned);
extern "C" int nx_usb_thermals(void);
extern "C" void nx_hid_watch_report(unsigned,unsigned,unsigned,unsigned);

extern "C" bool nx_port_evidence(nx_alt::Sample *,nx_alt::Subscription::View *,nx_ucsi::View *,uint64_t *);
extern "C" bool nx_ucsi_connection(uint32_t *,uint32_t *);
extern "C" uint32_t nx_host_input(uint32_t);
extern "C" uint32_t nx_ss_input(uint32_t);
extern "C" uint32_t nx_ss_hid_input(uint32_t);
extern "C" uint32_t nx_hid_input(uint32_t);
extern "C" uint32_t nx_host_audit_input(uint32_t);
extern "C" uint32_t nx_screen_audit_input(uint32_t);
extern "C" uint32_t nx_screen_hid_input(uint32_t);
extern "C" uint32_t nx_dpair_input(uint32_t);
extern "C" uint32_t nx_aux_input(uint32_t);
extern "C" bool nx_ac_awake(void);
extern "C" bool nx_touch_supply_ready(void);
extern "C" bool sheng_dp_is_active(void) __attribute__((weak_import));
extern "C" bool sm8550_gcc_update32(volatile uint32_t *,uint32_t,uint32_t);

namespace nx_usb::powered {
namespace {
enum State : unsigned { Idle, Queued, Running, Retryable, Stopped, Enumerated, Retained };
unsigned state, requested, retiredPort, retiredInput;
struct Summary {
    const char *step;
    unsigned generation, pair, writes, phy, error, hstep, result, commands, mbps, config;
    int rails, dma, repeater;
    unsigned page, reg, last;
    bool halted, pinned, attemptedDma;
    const char *otg, *display;
    unsigned misc, status, indications, inputs, inputError;
    unsigned keyboardReports, mouseReports;
    xhci::InputTrace trace;
    unsigned elapsed, directKbps, companionMbps;
    bool marker;
    xhci::ssread::Trace read;
    bool hid, unresolved, observed, checked, dedicated;
    nx_display_usb::Link link;
    bool super, qualified;
    bool cold, isolated;
    unsigned qmpResult;
    nx_pipe::ColdState start;
    nx_pipe::Signature ss;
    detail::DisplayClock displayClock;
};
Summary history{};
// Share the one worker and generation barrier. A completed audit consumes
// its measurement, never changes the published controller state and never
// becomes a grant for a later host request.
Summary auditHistory{};
// A cached snapshot, never an authorization token. Published only by the
// serial worker at completion under take()/drop(), including failures.
struct SupplySample {
    unsigned generation, input;
    hostrails::Report values;
    bool sameStep(const hostrails::Report &live) const {
        const auto &saved=values.rail[hostrails::S6G], &now=live.rail[hostrails::S6G];
        return values.ready() && live.ready() && values.verifiedStep==live.verifiedStep &&
            (!live.verifiedStep || (saved.requested==now.requested && saved.applied==now.applied));
    }
};
SupplySample railHistory{};
unsigned auditing;
bool auditPassed;
struct PcRecord {
    pc::Frame frame{};
    pc::Activity io{};
    unsigned gen=0,pair=0,misc=0,indications=0,lastGen=0,change=0,cap=0;
    uint64_t sampled=0;
    nx_eusb2::Tune tune{};
    const char *step=nullptr;
    int rail=0,dma=0;
    unsigned page=0;
    bool qualified=false,pinned=false;

    bool next(unsigned g,unsigned i) const {
        return qualified && gen>=3 && pair && g>gen && g-gen==1 && i>pair && i-pair==1;
    }
    bool matches(const PcRecord &before,bool repeat=false) const {
        return (repeat ? gen==before.gen && pair==before.pair && sampled==before.sampled :
            before.next(gen,pair) && sampled>before.sampled && sampled-before.sampled<30000) &&
            misc==before.misc && indications==before.indications && lastGen==before.lastGen &&
            change==before.change && cap==before.cap && tune==before.tune && frame.same(before.frame);
    }
};
PcRecord pcRecord{};
class Machine;
struct ReplugProof {
    nx_display_usb::Link link{};
    xhci::replug::Evidence ring{};
    unsigned gen=0,pair=0,misc=0,word=0,changes=0,choice=0;
    nx_eusb2::Tune tune{};
    uint32_t sm=0,sink=0,src=0;
    bool follows(const ReplugProof &first,uint64_t now,bool display) const {
        if (!first.gen || gen<=first.gen || gen-first.gen!=1 || pair<=first.pair ||
            pair-first.pair!=1 || word!=first.word || changes!=first.changes ||
            misc!=first.misc || !nx_display_usb::sameSm(sm,first.sm,display) ||
            sink!=first.sink || src!=first.src || !(tune==first.tune) ||
            choice!=first.choice || !ring.matches(first.ring) || !first.link.sampled ||
            link.sampled<=first.link.sampled || now<link.sampled || now-first.link.sampled>=30000)
            return false;
        if (display) return link.follows(first.link,now);
        return !first.link.notices && !link.notices && !first.link.received && !link.received &&
            link.rdo==first.link.rdo && link.bc==first.link.bc && link.capGen==first.link.capGen &&
            link.lastGen==first.link.lastGen && link.lastStatus==first.link.lastStatus;
    }
};
struct ReplugRecord {
    Machine *owner=nullptr;
    unsigned base=0,original=0,mode=0,gen=0,pair=0,count=0;
    bool changed=false,busy=false,start=false,checked=false,native=false;
    const char *stage=nullptr;
    xhci::replug::Result reset{};
    ReplugProof proof{};
};
ReplugRecord replug{};
unsigned pcBusy;
struct DisplayResult {
    nx_dp_aux::Report result{};
    int rail=0;
    unsigned page=0;
    const char *step=nullptr;
    bool ready=false;
    bool scan=false;
    nx_dpu::Report plane{};
    bool desktop=false;
    nx_desk::Exit reason=nx_desk::None;
    bool duplex=false;
};
DisplayResult displayHistory{};
unsigned displayBusy;
struct BusRecord {
    nx_pipe::park::Result result{};
    unsigned gen=0,pair=0;
    int rails=0;
    unsigned page=0;
    bool ready=false;
};
BusRecord busRecord{};
unsigned busBusy;
nx_desk::Portal desktopPort{};
unsigned desktopBusy;
// A clean, fully restored operation may be followed by a strictly
// higher stage on this same attachment. A failed drive is terminal
// even if the local register journal succeeded. This is a restriction
// on subsequent requests, never a replacement for a fresh preflight.
struct DisplaySteps {
    unsigned level=0, indications=0;
    nx_display_usb::Link link{};
    nx_dp_aux::Snapshot before{};
    nx_dp_aux::Sink sink{};
    bool permits(unsigned op,const nx_display_usb::Link &next,unsigned notices,unsigned reverse) const {
        return !level || (level<=10 && ((level<7 && op==4) || op>level) && reverse==before.direction &&
               notices==indications && next.sampled>link.sampled && next.sameAttachment(link));
    }
    void complete(bool pass,unsigned op,const Summary &p,const nx_dp_aux::Report &d) {
        level=15;
        if (!pass || op>10 || d.dirty || !d.restored || d.link.pending ||
            d.stage!=nx_dp_aux::Report::Complete || !d.writes ||
            d.sink.error || !d.sink.edid || !d.sink.modes) return;
        if (op>=6 && (d.link.stage!=nx_dp_aux::LinkResult::Done || !d.link.stable ||
                     !d.link.sourceRestored || !d.link.receiverRestored)) return;
        if (op>=7 && (d.video.stage!=nx_dp_aux::Video::Stopped || !d.video.sent ||
                      !d.video.idle || !d.video.restored)) return;
        link=p.link;
        indications=p.indications;
        before=d.before;
        sink=d.sink;
        level=op;
    }
} displaySteps{};
unsigned snapshotLock;
bool take() {
    return !__atomic_exchange_n(&snapshotLock,1u,__ATOMIC_ACQUIRE);
}
void drop() { __atomic_store_n(&snapshotLock,0u,__ATOMIC_RELEASE); }

struct Region {
    IOMemoryMap *map=nullptr;
    volatile uint32_t *va=nullptr;
    bool open(uint64_t base,unsigned length,bool writable) {
        if (map) return false;
        auto *d=IODeviceMemory::withRange(base,length);
        if (!d) return false;
        map=d->map(kIOMapAnywhere|kIOMapInhibitCache|(writable?0u:unsigned(kIOMapReadOnly)));
        d->release();
        va=map?reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress()):nullptr;
        return covers(*this,length);
    }
    void close() {
        if (map) map->release();
        *this={};
    }
};

class Machine final : public nx_dpu::Memory {
    enum Index { Arb, Config, Obs, Pin, Gcc, Power, Reset, Ref, Core, Global, Scratch, Phy, Tx, Combo, AuxSwitch, DispClock, Dptx, Count };
    Region pages[Count]{};
    // DPU-relative windows only. Keep MDP, peer CTLs, merge and INTF3
    // read-only even in the DPU stage. Actual access is register-scoped.
    static constexpr unsigned aperture[]={0x00000,0x14000,0x18000,0x2c000,0x34000,0x38000,0x48000,0x50000,0x6c000};
    Region dpu[sizeof(aperture)/sizeof(*aperture)]{};
    static constexpr bool canWrite(unsigned off) {
        return off==0x14000 || off==0x2c000 || off==0x34000 || off==0x48000 || off==0x6c000;
    }
    br_arbiter arb{};
    sense_detail::Channel rep{}, cc{};
    dma::HostDma domain{};
    nx_qmp::Contact connector{};
    uint64_t since=0, checked=0;
    unsigned gen=0, pair=0, op=0;
    bool mapped=false, owner=false, invalid=false, powered=false, host=false;
    Summary report{};
    SupplySample sample{};
    const bool auditOnly, sourcePort, hidTrial, screen, assigned, dataOnly, super, cold, auxOnly, auxDrive, training, chart, scan, desktop, duplex, outlets;
    const bool busCheck,busPark,marker,systemInput;
    bool computer=false,pcLaunch=false,pcNetwork=false;
    bool resuming=false,resetting=false;
    nx_eusb2::Tune resumeTune{};
    PcRecord peripheral{};
    nx_pipe::park::Result busReport{};
    nx_dp_aux::Report auxReport{};
    nx_dpu::Report scanReport{};
    nx_desk::Exit session=nx_desk::None;
    nx_dock::Service service{};
    const nx_dock::Pulse *activePulse=nullptr;
    nx_dp_switch::Target dockTarget{};
    uint64_t displayVerified=0;
    void *client=nullptr;
    bool parked=false;
    bool monitoring=false;
    unsigned maxMbps=0;
    nx_pipe::Failure pipeFault{};
    nx_pipe::Cold<Machine> coldPhy{*this,pipeFault};
    uint64_t hostSince=0, verified=0, vacant=0;
    bool watching=false, cancelled=false, lostUtmi=false;
    nx_hid_watch::Thermal thermal{};
    nx_hid_watch::Reason stopReason=nx_hid_watch::Cancel;
    nx_hid_watch::Reason temperature() {
        return thermal.check([this]() {return nowMs();},nx_usb_thermals);
    }
    unsigned previous=Idle;
    static constexpr uint64_t core=0xa600000;
    static bool held(void *p) {
        auto &s=*static_cast<Machine *>(p);
        return s.owner && s.mapped && __atomic_load_n(&state,__ATOMIC_ACQUIRE)==Running &&
            __atomic_load_n(&nx_acm_status[0],__ATOMIC_ACQUIRE)==0 &&
            __atomic_load_n(&nx_wifi_dma_status,__ATOMIC_ACQUIRE)==2;
    }
    // Invoked under Apps SMMU lock. No other lock, sleep or ADSP call.
    static bool halted(void *p) {
        auto &s=*static_cast<Machine *>(p);
        if (!held(p) || !s.clocks()) return false;
        auto *g=s.pages[Global].va;
        if (g[0x120/4]!=0x33313130 || g[0x140/4]!=0x4020400a) return false;
        if (!s.host) return (g[0x110/4]&0x3800)==0x2000 && !(g[0x118/4]&0xf3) &&
            !g[0x40c/4] && !(g[0x704/4]&0xc0000000) &&
            (g[0x70c/4]&0x23c20000)==0xc20000;
        if ((g[0x110/4]&0x3800)!=0x1000 || (g[0x118/4]&0x33)!=1) return false;
        auto *x=s.pages[Core].va;
        const unsigned op=x[0]&255;
        return op>=32 && op<=248 && !(op&3) && op==s.op &&
               !x[op/4] && (x[op/4+1]&0x1f05)==1;
    }
    bool open() {
        // The SPMI write mapping covers one 16K page and is created
        // only after verifying the exact repeater's EE0 APID. The
        // only permitted offsets are the two repeater clock bits.
        if (!pages[Arb].open(0xc400000,0x4000,false) ||
            !pages[Config].open(0xc42c000,0x8000,false) ||
            !pages[Obs].open(0xc440000,0x8000,true) ||
            !pages[Pin].open(0xf108000,0x4000,false)) return false;
        arb={pages[Arb].va,pages[Config].va+0x1000/4,0};
        if (!sense_detail::layout(arb) || !rep.find(arb,0x7fd) || (rep.owner&7) ||
            !cc.find(arb,sense_detail::port) || !rep.valid(arb) || !cc.valid(arb)) return false;
        const unsigned block=unsigned(rep.apid)&~3u;
        // The SPMI observer needs to send read commands. For an audit all
        // other mappings are read-only. Omit the channel writer, the xHC
        // aperture and the USB2 PHY altogether.
        mapped=(auditOnly || pages[Tx].open(0xc500000+block*BR_CHNL_APID_STRIDE,0x4000,true)) &&
            pages[Gcc].open(0x138000,0x4000,(cold && !auditOnly) || busPark) && pages[Power].open(0x150000,0x4000,false) &&
            pages[Reset].open(0x110000,0x4000,!auditOnly) && pages[Ref].open(0x1fd4000,0x4000,false) &&
            (auditOnly || pages[Core].open(core,0x8000,true)) && pages[Global].open(core+0xc000,0x4000,!auditOnly) &&
            pages[Scratch].open(core+0xf8000,0x4000,!auditOnly || busPark) && (auditOnly || pages[Phy].open(0x88e0000,0x4000,true));
        if (mapped && super) mapped=pages[Combo].open(nx_pipe::base,0x4000,cold && !auditOnly);
        if (mapped && cold) mapped=pages[DispClock].open(0xaf08000,0x4000,false);
        if (mapped && auxOnly) {
            // A dedicated AUX request retains read-only USB and CC data
            // windows. Only the combined request also maps an HS host.
            mapped=pages[Combo].open(nx_dp_aux::qmp,0x4000,auxDrive || busPark) &&
                pages[AuxSwitch].open(0xf158000,0x4000,auxDrive) &&
                pages[DispClock].open(0xaf08000,0x4000,auxDrive) &&
                pages[Dptx].open(nx_dp_aux::dp,0x4000,auxDrive);
            for (unsigned j=0;mapped && scan && j<sizeof(dpu)/sizeof(*dpu);++j)
                mapped=dpu[j].open(nx_dpu::base+aperture[j],0x4000,auxDrive && canWrite(aperture[j]));
        }
        return mapped;
    }
    bool paths() {
        return held(this) && sense_detail::layout(arb) && cc.valid(arb) && rep.valid(arb);
    }
    bool active() {
        const auto now=nowMs();
        if (invalid || !held(this) || now<since || (!watching && now-since>=1800) ||
            !nx_ac_awake() || !nx_touch_supply_ready() ||
            (sheng_dp_is_active && sheng_dp_is_active()) ||
            ((duplex || busCheck) && !watching && nx_screen_hid_input(gen)!=pair) ||
            (watching ? !nx_hid_watch_live(gen) :
            (computer ? nx_pc_input(gen) : super ? (hidTrial?nx_ss_hid_input(gen):nx_ss_input(gen)) : dataOnly ? nx_dpair_input(gen) :
             auxOnly ? nx_aux_input(gen) : assigned ? nx_screen_hid_input(gen) :
             screen ? nx_screen_audit_input(gen) : auditOnly ? nx_host_audit_input(gen) :
             hidTrial ? nx_hid_input(gen) : nx_host_input(gen))!=pair))
            invalid=true;
        return !invalid;
    }
    bool transaction(ObserverGuard &guard,int rc) {
        if (rc==1) guard.poison();
        if (rc || !paths()) invalid=true;
        return !invalid;
    }
    bool rails() {
        ObserverGuard guard;
        if (!guard.ready() || !paths()) return false;
        const auto read=[&](int apid,uint8_t reg,unsigned width,uint32_t *v) {
            if (invalid || !paths() || !guard.ready()) return 2;
            // The same EE0 extended-read primitive used by the PMIC clock.
            // No access to timekeeping cells or to the write channels.
            const int rc=bc_read(pages[Obs].va,&arb,apid,reg,width,v);
            if (!transaction(guard,rc)) return rc?rc:2;
            return 0;
        };
        const auto r=(super || auxOnly)?hostrails::inspect<true,true>(arb,read):hostrails::inspect<true>(arb,read);
        // Require the same verified FTS525 step throughout the handoff.
        // A non-integral vote may never first appear on a writing path.
        const bool follow=sample.generation==gen && sample.input==pair;
        const bool changing=follow && !sample.sameStep(r);
        const bool needsPrior=!follow && (!auditOnly || pcLaunch || auxDrive || busPark);
        const bool adjacent=railHistory.generation && railHistory.generation+1==gen &&
            railHistory.input+1==pair;
        const bool needStep=r.verifiedStep || (adjacent && railHistory.values.verifiedStep);
        const bool known=adjacent && railHistory.sameStep(r);
        sample={gen,pair,r};
        report.rails=r.state; report.page=r.page;
        if (r.ready() && (changing || (needsPrior && needStep && !known))) {
            report.page=hostrails::pages[hostrails::S6G];
            report.rails=hostrails::Report::Unstable;
            sample.values.page=report.page; sample.values.state=report.rails;
            invalid=true;
            return false;
        }
        // DTBO14 DP core supply target, distinct from the USB range.
        if ((cold || auxOnly) && r.ready() && r.rail[hostrails::L3F].applied!=912) {
            report.page=hostrails::pages[hostrails::L3F]; report.rails=hostrails::Report::Range;
            sample.values.page=report.page; sample.values.state=report.rails;
            invalid=true;
            return false;
        }
        if (!r.ready() || !paths() || invalid) { invalid=true; return false; }
        checked=nowMs();
        return true;
    }
    // A warm handoff retains a read-only QMP page throughout.
    // Check its clocks outside the SMMU lock and bracket every PHY
    // operation. No fallback to UTMI after a failed grant.
    bool pipeHeld() {
        if (!super || invalid || !connector.valid || !held(this)) return false;
        const int reverse=(connector.misc>>1)&1;
        const auto read=[&](uint32_t pa,uint32_t &v) {
            if (pa>=nx_pipe::base && pa<nx_pipe::base+0x2000 && !(pa&3)) {
                v=pages[Combo].va[(pa-nx_pipe::base)/4]; return true;
            }
            return readPhysical(pa,v);
        };
        if (pin11()!=reverse || (cold && !coldPhy.running()) ||
            !nx_pipe::warm(read,bool(reverse),pipeFault) || pin11()!=reverse) {
            invalid=true;
            if (pipeFault.pa) {report.reg=pipeFault.pa;report.last=pipeFault.value;}
            return false;
        }
        return true;
    }
    bool warm() {
        const auto now=nowMs();
        if (!powered || !active() || now<checked) return false;
        // Bound the inter-sample interval even if the thread slept during
        // a reset or while waiting for a port status change. Never vote or
        // retry a failed read. The final read must still cover all rails.
        return (now-checked<10 || (rails() && active())) && (!monitoring || pipeHeld());
    }
    int pin11() {
        return nx_dp_switch::orientation([&](unsigned off) -> uint32_t {
            return off==0 || off==4 ? pages[Pin].va[(0x3000+off)/4] : UINT32_MAX;
        });
    }
    bool line() {
        if (!warm() || !connector.valid || pin11()!=int((connector.misc>>1)&1)) return false;
        {
            ObserverGuard guard;
            uint8_t v=0;
            if (!guard.ready() || !paths() ||
                !transaction(guard,br_read8(pages[Obs].va,&arb,cc.apid,0x0b,&v)) || v!=connector.misc ||
                (sourcePort ? ((!auditOnly && !hidTrial) || (v!=0xc9 && v!=0xcb)) : (v&0x7d)!=0x29))
                invalid=true;
        }
        // GPIO11 or the PMIC generation can change during the SPMI read
        // even with external power. Recheck after releasing the observer.
        return !invalid && pin11()==int((connector.misc>>1)&1) && active();
    }
    bool clocks() {
        Report r{};
        auto fetch=[&](uint64_t pa,uint32_t &v){return readPhysical(pa,v);};
        const bool retained=report.displayClock.independent() ||
                            (auxOnly && !parked && report.displayClock.choice==0);
        return detail::clocks(fetch,r,nullptr,retained?&report.displayClock:nullptr)==0;
    }
    bool dock() {
        nx_host_path::Evidence a{},b{};
        nx_port_live::Status port{};
        uint64_t t=0,u=0;
        if (!evidence(a,t) || !contact(port) || !evidence(b,u) || u<t || u-t>=500) return false;
        if (computer) {
            const auto &e=b.port.events;
            if (!auditOnly || !nx_host_path::assess(a,port,b,u).usb2 ||
                a.port.events.indications!=e.indications || a.port.events.lastGen!=e.lastGen ||
                a.port.events.lastStatus!=e.lastStatus || a.port.events.capGen!=e.capGen ||
                port.raw.sink!=8 || port.raw.sm!=0x19 || port.contact().src ||
                (port.raw.misc!=0xa9 && port.raw.misc!=0xab) ||
                port.repeater.force || port.repeater.value || port.repeater.ok!=0x80) return false;
            peripheral.gen=gen; peripheral.pair=pair;
            peripheral.sampled=b.port.sampled;
            peripheral.indications=e.indications; peripheral.lastGen=e.lastGen;
            peripheral.change=e.lastStatus; peripheral.cap=e.capGen;
            peripheral.misc=port.raw.misc; peripheral.tune=port.repeater.tune;
        } else if (super) {
            if (!nx_pipe::contact(a,port,b,u)) return false;
            const auto sig=nx_pipe::Signature::from(b);
            if ((connector.valid && (!sig.same(report.ss) || sig.sampled!=report.ss.sampled)) ||
                (!auditOnly && (!sig.follows(auditHistory.ss,u) || auditHistory.misc!=port.raw.misc)))
                return false;
            report.ss=sig;
        } else if (screen) {
            if (assigned || dataOnly) {
                if (!(dataOnly ? nx_display_usb::dataContact(a,port,b,u) :
                                 nx_display_usb::inputContact(a,port,b,u,auxOnly && !duplex && !busCheck))) return false;
                report.link=nx_display_usb::Link::from(b);
                if (!resuming && (hidTrial || auxDrive || busPark) && !report.link.follows(auditHistory.link,u)) return false;
            } else if (!auditOnly || !nx_display_usb::contact(a,port,b,u)) return false;
            report.display=port.pin11?"cc2":"cc1";
        } else if (sourcePort) {
            if ((!auditOnly && !hidTrial) || !nx_otg::sourceContact(a,port,b,u)) return false;
            report.otg=port.pin11?"cc2":"cc1";
        } else if (!nx_host_path::assess(a,port,b,u).usb2 ||
                   !nx_qmp::idlePoweredUsb2(b.alt,b.pan,b.port,u)) return false;
        if (port.repeater.kind!=0xb0e || !port.repeater.tuned || port.repeater.enable!=0x80 ||
            port.repeater.ok==255 || !(port.repeater.ok&0x80) ||
            (!(port.repeater.tune==nx_eusb2::mainline) && !(port.repeater.tune==nx_eusb2::vendor)) ||
            (port.repeater.force|port.repeater.value)&~0x40u) return false;
        const auto c=port.contact();
        if (connector.valid && (connector.misc!=c.misc || connector.sink!=c.sink ||
            !nx_display_usb::sameSm(connector.sm,c.sm,screen) || connector.status!=c.status)) return false;
        // A passive audit is a prerequisite, never the live grant. A
        // subsequent GET must refer to the same undisturbed connector.
        if (!resuming && (hidTrial || auxDrive || busPark) && (auditHistory.misc!=c.misc || auditHistory.status!=c.status ||
            auditHistory.indications!=b.port.events.indications)) return false;
        if (resuming) {
            if (port.repeater.force!=0x40 || port.repeater.value!=0x40 ||
                !b.port.events.capGen || b.port.events.indications!=b.port.events.confirmed ||
                (connector.valid && (!(resumeTune==port.repeater.tune) ||
                 report.indications!=b.port.events.indications || c.src!=connector.src))) return false;
            resumeTune=port.repeater.tune;
            report.link=nx_display_usb::Link::from(b);
        }
        report.misc=c.misc;
        report.status=c.status;
        report.indications=b.port.events.indications;
        connector=c;
        return line();
    }
    bool phyRegister(uint64_t pa) {
        if (pa<0x88e3000 || pa>0x88e3130) return false;
        switch (pa-0x88e3000) {
            case 0x3c: case 0x50: case 0x54: case 0x58: case 0x5c: case 0x60:
            case 0x64: case 0x68: case 0x6c: case 0x70: case 0x78: case 0x7c:
            case 0x94: case 0x98: case 0xb8: case 0x130: return true;
            default: return false;
        }
    }
    volatile uint32_t *reg(uint64_t pa) {
        if (!mapped || (pa&3)) return nullptr;
        if (pa>=0x139000 && pa<=0x13908c) return pages[Gcc].va+(pa-0x138000)/4;
        if (pa>=0x150000 && pa<=0x15001c) return pages[Power].va+(pa-0x150000)/4;
        if (pa==0x112000) return pages[Reset].va+0x2000/4;
        if (pa==0x1fd5108 || pa==0x1fd5118) return pages[Ref].va+(pa-0x1fd4000)/4;
        if (!auditOnly && phyRegister(pa)) return pages[Phy].va+(pa-0x88e0000)/4;
        if (!auditOnly && pa>=core && pa<core+xhci::aperture) return pages[Core].va+(pa-core)/4;
        if (pa>=core+0xc000 && pa<core+0xc800) return pages[Global].va+(pa-core-0xc000)/4;
        if (pa==core+0xf8808 || pa==core+0xf8810 || pa==core+0xf8830)
            return pages[Scratch].va+(pa-core-0xf8000)/4;
        return nullptr;
    }
public:
    // Cold operation has its own local isolation authority. Losing the
    // cable revokes launch immediately. A stale rail sample, display
    // takeover or sleeping SoC also forbids writing a saved state back.
    bool coldOwned() {
        const auto now=nowMs();
        return cold && super && !screen && !sourcePort && powered && held(this) &&
               now>=checked && now-checked<40 && nx_ac_awake() && nx_touch_supply_ready() &&
               !(sheng_dp_is_active && sheng_dp_is_active());
    }
    bool coldLive() {
        return !auditOnly && !host && !monitoring && connector.valid && domain.ready() &&
               coldOwned() && warm() && pin11()==int((connector.misc>>1)&1) &&
               report.ss.gen==gen && connector.status==report.ss.status;
    }
    bool coldRead(unsigned pa,unsigned &v) {
        if (!coldOwned() || (pa&3)) return false;
        if (pa>=nx_pipe::base && pa<nx_pipe::base+0x2000)
            v=pages[Combo].va[(pa-nx_pipe::base)/4];
        else if (pa>=0xaf08000 && pa<=0xaf09000)
            v=pages[DispClock].va[(pa-0xaf08000)/4];
        else return readPhysical(pa,v);
        return v!=UINT32_MAX;
    }
    bool coldStore(unsigned pa,unsigned v) {
        if (!coldOwned() || auditOnly || !domain.ready() || (pa&3)) return false;
        if (pa==0xa6f8808) {
            if (v!=4 && v!=13 && v!=0x104 && v!=0x10d) return false;
            pages[Scratch].va[0x808/4]=v;
        } else {
            if (pa<nx_pipe::base || pa>=nx_pipe::base+0x2000) return false;
            const unsigned offset=pa-nx_pipe::base;
            switch (offset) {
                case 0: case 4: case 8: case 12: case 16: case 28:
                case 0x1c00: case 0x1c40: case 0x1c44: break;
                default:
                    // Allow only a pinned USB tuning register and value.
                    bool known=false;
                    for (const auto &e:kQmpUsb3Init)
                        if (offset==e.offset && v==e.value) { known=true; break; }
                    if (!known || host || monitoring) return false;
            }
            pages[Combo].va[offset/4]=v;
        }
        fence();
        return true;
    }
    bool coldGate(unsigned pa,unsigned clear,unsigned set) {
        const unsigned mask=pa==0x139068?1:pa==0x13906c?2:0;
        if (!mask || (clear|set)!=mask || (clear&set) ||
            !coldOwned() || auditOnly || !domain.ready()) return false;
        auto *p=reg(pa);
        return p && sm8550_gcc_update32(p,clear,set);
    }
    static void *operator new(size_t,void *storage) noexcept { return storage; }
    void fence() { __asm__ volatile("dsb sy" ::: "memory"); }
    void delayUs(unsigned us) {
        if ((us>=10000 || (hidTrial && host && us>=1000) || (desktop && us>=5000)) && us%1000==0) IOSleep(us/1000);
        else IODelay(us);
    }
    uint64_t nowMs() {
        uint64_t ns=0;
        absolutetime_to_nanoseconds(mach_continuous_time(),&ns);
        return ns/1000000;
    }
    bool evidence(nx_host_path::Evidence &v,uint64_t &now) {
        if (!active() || !nx_port_evidence(&v.alt,&v.pan,&v.port,&now) ||
            v.port.generation!=gen) return false;
        if (computer) return nx_hid_watch::computer(v.alt,v.pan,v.port,now);
        if (super) return nx_pipe::port(v.alt,v.pan,v.port,now);
        if (dataOnly) return nx_display_usb::quietData(v.alt,v.pan,v.port,now);
        if (assigned) return nx_display_usb::assigned(v.alt,v.pan,v.port,now,auxOnly && !duplex && !busCheck);
        if (screen) return auditOnly && nx_display_usb::port(v.alt,v.pan,v.port,now);
        if (sourcePort)
            return (auditOnly || hidTrial) && nx_otg::settled(v.port,now) && nx_otg::quiet(v.alt,v.pan);
        return nx_qmp::idlePoweredUsb2(v.alt,v.pan,v.port,now);
    }
    bool contact(nx_port_live::Status &s) {
        if (!active()) return false;
        s=nx_port_live::connectedSample(nx_ucsi_connection,[&]() {
            return nx_port_live::withDirection([&](unsigned off) -> uint32_t {
                return off==0 || off==4 ? pages[Pin].va[(0x3000+off)/4] : UINT32_MAX;
            },[&]() {
                const auto readable=[&](){return paths() && !invalid;};
                if (screen && !sourcePort)
                    return nx_port_live::sampleDisplayMapped(arb,pages[Obs].va,readable,
                        [&](){return pin11();},[&](){return nowMs();});
                return nx_port_live::sampleMapped(arb,pages[Obs].va,readable);
            });
        },false);
        if (!active() || s.generation!=gen || !s.directionMatches()) return false;
        if ((sourcePort || assigned || dataOnly || super) && connector.valid) {
            const auto c=s.contact();
            if (!c.valid || c.misc!=connector.misc || !nx_display_usb::sameSm(c.sm,connector.sm,screen) ||
                c.src!=connector.src || c.sink!=connector.sink || c.status!=connector.status)
                return false;
        }
        return true;
    }
    bool readPhysical(uint64_t pa,uint32_t &word) {
        auto *p=reg(pa);
        if (!p || !held(this)) return false;
        word=*p;
        return word!=UINT32_MAX;
    }
    bool writeHost(uint64_t pa,uint32_t word) {
        if (auditOnly) return false;
        auto *p=reg(pa);
        if (!p || !held(this) || !domain.ready()) return false;
        if (host) {
            if (duplex && !utmiOwner()) return false;
            if (pa<core || pa>=core+xhci::aperture) return false;
            if (pa==core+op && word==2 && !resetting) return false;
            // Teardown may only clear RS on the owned controller when
            // the cable is gone. No fallback to a different connector.
            if (pa==core+op && !word) {
                if (!clocks()) return false;
            } else if (!line()) return false;
        } else if (!(phyRegister(pa) || pa==core+0xc110 || pa==core+0xc200 ||
                    (!super && !report.displayClock.independent() && pa==core+0xf8808) || (pa==core+0xf8810 && !word)) || !line()) return false;
        *p=word;
        fence();
        return true;
    }
    bool updateGcc(uint64_t pa,uint32_t clear,uint32_t set) {
        if (auditOnly) return false;
        auto *p=reg(pa);
        return pa==0x112000 && p && (clear|set)==1 && !(clear&set) &&
               line() && sm8550_gcc_update32(p,clear,set);
    }
    bool readRepeater(uint8_t address,uint8_t &v) {
        ObserverGuard guard;
        return guard.ready() && paths() &&
            transaction(guard,br_read8(pages[Obs].va,&arb,rep.apid,address,&v));
    }
    bool writeRepeater(uint8_t address,uint8_t v) {
        if (auditOnly) return false;
        if ((address!=0xe8 && address!=0xed) || v!=0x40 || !line()) return false;
        ObserverGuard guard;
        return guard.ready() && paths() && transaction(guard,
            br_write8(pages[Tx].va,rep.apid&3,address,v));
    }
    bool phyHeld(uint64_t ticket) { return ticket==gen && domain.ready() && active(); }
    bool powerHeld(uint64_t ticket) { return ticket==gen && warm(); }
    bool hostHeld(dma::Window w,const dma::Config &c,dma::Reservation r) {
        return host && (duplex ? utmiOwner() : (!report.displayClock.independent() || clocks())) &&
               domain.owns(w,c,r);
    }
    bool lockStream() { return domain.lockStream(); }
    void unlockStream() { domain.unlockStream(); }
    bool page(const void *p,dma::Page &v) { return domain.page(p,v); }
    bool pdSinkHeld(uint64_t g,const nx_host_path::Evidence &v,const nx_qmp::Contact &c) {
        return g==gen && v.port.generation==gen && connector.valid && c.misc==connector.misc &&
               c.sink==connector.sink && nx_display_usb::sameSm(c.sm,connector.sm,screen) &&
               c.status==connector.status &&
               warm() && pin11()==int((c.misc>>1)&1);
    }
    bool qmpHeld(uint64_t ticket,const nx_qmp::Route &r,xhci::Link link) {
        if (!super || !monitoring || !host || ticket!=gen || link!=xhci::Link::Usb3 ||
            !domain.ready() || !connector.valid || report.ss.gen!=gen) return false;
        if (report.ss.notices) {
            if (r.mode!=nx_qmp::Mode::Usb3 || r.data!=nx_qmp::Data::Host || r.source ||
                r.event!=report.ss.serial || !connector.matches(r)) return false;
        } else if (!(r==nx_qmp::Route{})) return false;
        return warm();
    }
    nx_usb_hid::Sink sink{};
    bool permit(uint32_t id,unsigned ma,bool selfPowered) {
        // Budget in USB2 units. Do not infer it from USBIN current.
        // The separate source path never controls the power switch.
        return hidTrial && host && domain.ready() && id && ma<=500 &&
            (sourcePort || selfPowered) && warm() && connector.valid &&
            pin11()==int((connector.misc>>1)&1);
    }
    // Only extend a configured input or a verified empty socket on an
    // externally powered hub. No new DMA pages, SS or DP route.
    static int heartbeat(Machine &s,unsigned count,unsigned keys,unsigned mouse) {
        if (!s.hidTrial || s.auditOnly || !s.host || !s.active()) return -1;
        if (!s.watching) {
            const auto kind=s.super ? nx_hid_watch::Companion : s.dataOnly ? nx_hid_watch::Quiet : s.assigned ? nx_hid_watch::Screen :
                            s.sourcePort ? nx_hid_watch::Source : nx_hid_watch::Dock;
            if (s.duplex) {
                // The hub worker first proves a configured input or a
                // powered, removable, idle socket. The display and its
                // independent supply proof remain mandatory in both cases.
                if (!s.service.available() || !s.client || !s.liveUtmi() ||
                    !nx_desktop_hid_begin(s.gen,s.pair)) return -1;
            } else if ((!count && s.sourcePort) || !nx_hid_watch_begin(s.gen,s.pair,kind)) return 0;
            s.watching=true;
        }
        const auto now=s.nowMs();
        if (now<s.verified || (s.verified && now-s.verified>=500)) return -1;
        if (!s.verified || now-s.verified>=200) {
            if (!s.line() || !s.clocks() || !s.domain.checkActive() || !s.line() ||
                !s.clocks()) { s.invalid=true; return -1; }
            s.verified=now;
            nx_hid_watch_report(s.gen,count,keys,mouse);
        }
        // A HID-only session should not poll an empty hub indefinitely.
        // A running desktop has a separate compositor and receiver lease;
        // changing a keyboard must not interrupt the running display.
        if (count) s.vacant=0;
        else if (!s.vacant) s.vacant=now;
        const int rc=nx_hid_watch_live(s.gen);
        if (!rc) { s.invalid=true; return -1; }
        const auto heat=s.temperature();
        const bool empty=!s.duplex && s.vacant && now-s.vacant>=30000;
        if (heat!=nx_hid_watch::Ok || rc==2 || empty) {
            s.stopReason=heat!=nx_hid_watch::Ok ? heat : rc==2 ? nx_hid_watch::Cancel : nx_hid_watch::Idle;
            s.cancelled=true;
            return 2;
        }
        return 1;
    }
    bool more() {
        const auto now=nowMs();
        if (watching) return !cancelled;
        return now>=hostSince && now-hostSince<800 && now>=since && now-since<1500;
    }
    Machine(unsigned generation,unsigned inputGen,bool passive,bool source,unsigned prior,bool hid,unsigned display,
            bool allowOutlets=false,bool coldStart=false,bool readMarker=false,bool system=false)
        :gen(generation),pair(inputGen),auditOnly(passive),sourcePort((passive || hid) && source),
         hidTrial(hid && !passive),screen(display==1 || display==2 || display>=4),
         assigned((display==1 && hid) || display>=4),dataOnly(display==2 && hid),super(display==3),cold(coldStart),
         auxOnly(display>=4),auxDrive((display>=5 && display<=7) || display==10 || display==12 || display==14),
         training(display==6 || display==7 || display==10 || display==12 || display==14),
         chart(display==7 || display==10 || display==12 || display==14),scan(display>=9 && display<=14),
         desktop(display>=11 && display<=14),duplex(display==13 || display==14),
         outlets(allowOutlets),busCheck(display==15 || display==32),busPark(display==32),marker(readMarker),systemInput(system),previous(prior) {}
    // Board-side AUX transport. The address ranges below are deliberately
    // disjoint from DPU, DSI, content protection registers and all PHY TX
    // lanes. Neither standalone display pass maps writable USB registers.
    volatile uint32_t *displayRegister(unsigned pa) {
        if (!auxOnly || !mapped || (pa&3)) return nullptr;
        if (pa>=0x88e8000 && pa<0x88eb000) return pages[Combo].va+(pa-0x88e8000)/4;
        if (pa>=0xaf08000 && pa<=0xaf09000) return pages[DispClock].va+(pa-0xaf08000)/4;
        if (pa>=0xae90000 && (pa<=0xae90400 || (training && pa<=0xae90444) ||
                              (chart && (nx_dp_aux::chart::allowed(pa) || pa==0xae9107c)))) return pages[Dptx].va+(pa-0xae90000)/4;
        if (pa==0xf15a000 || pa==0xf15a004 || pa==0xf15b000 || pa==0xf15b004)
            return pages[AuxSwitch].va+(pa-0xf158000)/4;
        if (pa==0xf10b000 || pa==0xf10b004) return pages[Pin].va+(pa-0xf108000)/4;
        return nullptr;
    }
    // Exactly the inherited D+/D- path. This is never a fallback for a
    // halted-core check in other display modes. Retain the xHC mapping,
    // identity and running state, not just a cached role or clock vote.
    bool sameUtmi() {
        const auto gate=report.displayClock.choice;
        if (!duplex || !auxDrive || !hidTrial || auditOnly || !host || parked ||
            sourcePort || super || outlets || (gate!=3 && gate!=0x203) ||
            !held(this) || !domain.ready() || domain.config().generation!=gen ||
            op<32 || op>248 || (op&3) || !clocks()) return false;
        auto *g=pages[Global].va,*q=pages[Scratch].va,*x=pages[Core].va;
        return g && q && x && g[0x120/4]==0x33313130 && g[0x140/4]==0x4020400a &&
               (g[0x110/4]&0x3800)==0x1000 && (g[0x118/4]&0x33)==1 &&
               !(g[0x200/4]&0x80000140u) && q[0x808/4]==13 &&
               !(q[0x810/4]&0x10100000u) && !(q[0x830/4]&0x1000000u) &&
               (x[0]&255)==op;
    }
    bool utmiOwner() {
        if (!lostUtmi && !sameUtmi()) lostUtmi=true;
        return !lostUtmi;
    }
    bool liveUtmi() {
        auto *x=pages[Core].va;
        return utmiOwner() && x[op/4]==1 && !(x[op/4+1]&0x1f05);
    }
    bool usbOwner() {
        if (duplex && host)
            return watching && service.engaged && !service.finished && liveUtmi();
        return !duplex || !parked;
    }
    // Local ownership can survive loss of HPD only for isolation. A
    // sleeping device, a changed clock domain or a new owner forbids
    // further MMIO, including any attempt to restore old settings.
    bool localDisplay() {
        if (!held(this) || !auxOnly || !powered || !nx_ac_awake() || !nx_touch_supply_ready() ||
            (sheng_dp_is_active && sheng_dp_is_active())) return false;
        const auto now=nowMs();
        if (now<checked || now-checked>=40) return false;
        const auto *d=pages[DispClock].va;
        const auto *g=pages[Gcc].va;
        return (d[0x1000/4]&0x80000001u)==0x80000000u &&
               (d[0xa4/4]&0x80000001u)==1 && (g[0x1000/4]&1)==unsigned(parked) &&
               (g[0x1008/4]&0x18000)==0x10000 && (pages[Power].va[0x1c/4]&0x18000)==0x10000;
    }
    bool owned() {return localDisplay() && usbOwner();}
    // Modes 15/32 deliberately omit both the xHC and USB2 PHY windows.
    // No SMMU access, role change, external pin drive or DPTX writes.
    bool parkOwned() {
        return busCheck && auditOnly && !auxDrive && !host && !hidTrial && !scan &&
            !super && !sourcePort && !parked && !watching && localDisplay();
    }
    bool parkLive() {return parkOwned() && line() && temperature()==nx_hid_watch::Ok;}
    bool parkRead(unsigned pa,unsigned &v) {
        if (!parkOwned() || (pa&3)) return false;
        if (auto *source=displayRegister(pa)) {
            v=*source;
            return v!=UINT32_MAX;
        }
        return readPhysical(pa,v);
    }
    bool parkStore(unsigned pa,unsigned prior,unsigned next) {
        using namespace nx_pipe::park;
        if (!busPark || !parkOwned() || !permitted(pa,prior,next)) return false;
        auto *cell=pa>=nx_pipe::base && pa<nx_pipe::base+0x2000 ? displayRegister(pa) : reg(pa);
        if (!cell || *cell!=prior) return false;
        if (pa==branch) return sm8550_gcc_update32(cell,1,0);
        *cell=next;
        fence();
        return true;
    }
    bool isolatePipe(unsigned reverse) {
        report.step=busPark?"pipe-park":"pipe-check";
        nx_pipe::park::Park<Machine> park(*this,busReport);
        const auto choice=report.displayClock.choice;
        bool ok=park.inspect(choice,reverse);
        if (ok && busPark) {
            ok=report.displayClock.agrees(auditHistory.displayClock) &&
               halted(this) && park.apply(busRecord.result.snapshot);
            if (ok) {
                report.displayClock.choice=3;
                ok=halted(this) && parkLive() && dock() && halted(this);
                if (!ok) busReport.dirty=true;
            }
        }
        report.reg=busReport.pa; report.last=busReport.value;
        report.writes=busReport.writes;
        return ok;
    }
    bool current() {
        if (!owned() || !warm() || !connector.valid ||
            pin11()!=int((connector.misc>>1)&1)) return false;
        const auto at=nowMs();
        if (at<displayVerified) return false;
        if (!displayVerified || at-displayVerified>=4) {
            if (scan && temperature()!=nx_hid_watch::Ok) return false;
            if (!line() || (!parked && !(duplex && host) && !halted(this)) || !owned()) return false;
            displayVerified=at;
        }
        return true;
    }
    bool dpuOwned() {
        // The output must retire the local INTF0 fetch even if the xHC
        // identity is lost. Only the synchronous drain/finish callbacks
        // can reach this exception. No further presentation, shared PHY
        // or DPTX access is allowed with a lost USB lease.
        const bool retiring=duplex && service.engaged && !service.finished && activePulse && activePulse->closing;
        return scan && localDisplay() && (retiring || usbOwner()) &&
               (pages[DispClock].va[0xc/4]&0x80000001u)==1;
    }
    volatile uint32_t *dpuRegister(unsigned off) {
        if (!nx_dpu::readable(off) || !dpuOwned()) return nullptr;
        for (unsigned j=0;j<sizeof(dpu)/sizeof(*dpu);++j) {
            if (off-aperture[j]<0x4000 && dpu[j].va)
                return dpu[j].va+(off-aperture[j])/4;
        }
        return nullptr;
    }
    bool dpuRead(unsigned off,unsigned &v) {
        auto *cell=dpuRegister(off);
        if (!cell) return false;
        v=*cell;
        return true;
    }
    bool dpuWrite(unsigned off,unsigned v) {
        if (!auxDrive || !nx_dpu::writable(off) || !canWrite(off&~0x3fffu)) return false;
        auto *cell=dpuRegister(off);
        if (!cell) return false;
        *cell=v;
        fence();
        return true;
    }
    bool fetch(unsigned pa,unsigned &v) {
        if (!owned()) return false;
        if (auto *p=displayRegister(pa)) {
            v=*p;
            return v!=UINT32_MAX;
        }
        return pa<0x2000000 && readPhysical(pa,v);
    }
    bool put(unsigned pa,unsigned value) {
        // Even during local teardown, never touch a shared combo after
        // losing the halted core or its inherited independent UTMI route.
        if (!auxDrive || !owned() || (!parked && !(duplex && host) && !halted(this))) return false;
        // Dedicated board allowlist, in addition to the controller policy.
        switch (pa) {
            case 0xf15a000: case 0xf15b000: if (value!=1 && value!=0x201) return false; break;
            case 0xf15a004: case 0xf15b004: if (value>3) return false; break;
            case 0xaf08058:
            case 0x88e8000: case 0x88e8004: case 0x88e8008: case 0x88e8010: case 0x88e801c:
            case 0x88e9c40: case 0x88ea0dc: case 0x88eaa18: case 0x88eaa54:
            case 0xae90020: case 0xae90230: case 0xae90234: case 0xae90238:
            case 0xae9023c: case 0xae90240: case 0xae9024c: break;
            case 0xae90024: if (!chart || (value&~(nx_dp_aux::chart::events<<1))) return false; break;
            case nx_dp_aux::chart::p0+0x88: if (!scan) return false; break;
            default: if ((pa<0x88eaa20 || pa>0x88eaa44) && (!training || !nx_dp_aux::rbr::allowed(pa)) &&
                         (!chart || !nx_dp_aux::chart::allowed(pa))) return false;
        }
        auto *p=displayRegister(pa);
        if (!p) return false;
        *p=value;
        fence();
        return true;
    }
    int desktopLease() {
        if (!desktop || !watching || !auxDrive || invalid) return 0;
        const auto rc=nx_hid_watch_live(gen);
        // A cancellation racing a HID poll belongs to the next poll.
        // Only a pulse that actually saw the stop may retire both owners.
        return duplex && rc ? (cancelled?2:1) : rc;
    }
    int desktopEvent(unsigned &serial) {
        return desktop && watching && auxDrive && !invalid ? nx_desktop_attention(gen,&serial) : 0;
    }
    bool desktopCheck(unsigned serial) {
        return desktop && watching && auxDrive && current() && nx_desktop_proof(gen,serial);
    }
    bool desktopSignal() {return client && nx_external_signal(client);}
    bool displayProbe() {
        report.step="dp-handoff";
        uint32_t reset=0;
        if ((!auditOnly && !(duplex && hidTrial && auxDrive)) ||
            !assigned || !screen || sourcePort || (hidTrial && !duplex) || super ||
            !readPhysical(0x139000,reset)) return false;
        parked=(reset&1)!=0;
        if ((duplex || busCheck) && parked) return false;
        // A core held in reset must never be dereferenced. A live core
        // needs the same clocks and device-side halt as a USB handoff.
        if (!parked) {
            const auto state=hostphy::Transition<Machine>(*this,gen).audit(false,true,true,true);
            report.displayClock=state.display;
            report.phy=state.stage; report.error=state.error; report.reg=unsigned(state.pa);
            report.last=state.value;
            if (state.error || state.stage!=hostphy::Clocks || state.touched || !halted(this)) return false;
            if (duplex && ((state.display.choice!=3 && state.display.choice!=0x203) ||
                (auxDrive && !state.display.agrees(auditHistory.displayClock)))) return false;
        }
        nx_host_path::Evidence e{};
        uint64_t stamp=0;
        if (!dock() || !evidence(e,stamp) || !line() || !owned()) return false;
        const auto rdo=e.port.contract.rdo;
        if ((rdo&0x80000000u) || !(rdo&0x70000000u) || !(rdo&(1u<<25)) ||
            (e.port.events.indications==UINT32_MAX || e.pan.notices==UINT32_MAX)) return false;
        auto target=nx_dp_switch::Target::select(e.alt,e.pan,e.port,e.pending,stamp);
        if (e.alt.irq || e.alt.irqChain) {
            if (duplex || busCheck || !nx_display_usb::attention(e.alt,e.pan,e.port,stamp)) return false;
            target.service=true;
        }
        if (target.generation!=gen || target.event!=report.link.event ||
            target.path!=(pin11()?nx_dp_switch::Path::Reverse:nx_dp_switch::Path::Normal)) return false;
        if (busCheck) return target.hpd && !target.irq && !target.service && target.routed() &&
            isolatePipe(e.alt.orientation);
        if (duplex) {
            report.step="dp-dock-check";
            // The second pass is still passive here. Reject a changed
            // display before even reserving a stream for the USB rings.
            if (!displayIo(target,false) || auxReport.writes || scanReport.stores ||
                (auxDrive && !displayHistory.result.before.same(auxReport.before))) return false;
            dockTarget=target;
            return true;
        }
        report.step=desktop?(auxDrive?"dp-desktop":"dp-desk-check"):
            scan?(auxDrive?"dp-scan":"dp-inspect"):chart?"dp-chart":training?"dp-rbr":auxDrive?"dp-aux":"dp-check";
        return displayIo(target,auxDrive);
    }
    static bool dockVideo(void *owner,nx_dock::Pulse &pulse) {
        auto &s=*static_cast<Machine *>(owner);
        if (!s.duplex || !s.watching || !s.client || !s.liveUtmi() ||
            !s.current() || s.desktopLease()!=1 || s.dockTarget.generation!=s.gen ||
            s.dockTarget.service || s.auxReport.stage!=nx_dp_aux::Report::Qualified ||
            !s.auxReport.before.same(displayHistory.result.before)) return false;
        s.report.step="dp-dock";
        s.activePulse=&pulse;
        const bool ok=s.displayIo(s.dockTarget,true,&pulse);
        s.activePulse=nullptr;
        return ok;
    }
    __attribute__((noinline)) bool displayIo(const nx_dp_switch::Target &target,bool drive,
                                            nx_dock::Pulse *input=nullptr) {
        if ((drive && !auxDrive) || bool(input)!=(duplex && drive)) return false;
        auxReport={};
        scanReport={};
        displayVerified=0;
        static nx_dpu::Storage scratch{};
        const bool live=desktop && drive;
        nx_dpu::Plane<Machine> plane(*this,scratch,scanReport,live);
        if (scan && !plane.inspect(auxDrive ? &displayHistory.plane.info : nullptr)) return false;
        if (live && !duplex) {
            if (!client || !current() || !nx_desktop_begin(gen,pair)) {
                session=nx_desk::Supply;
                return false;
            }
            watching=true;
        }
        auto feed=plane.feed();
        static nx_dp_aux::VideoBank fields{};
        static nx_dp_aux::TxBank bank{};
        static nx_dp_aux::Scratch storage{};
        nx_dp_aux::Probe<Machine> probe(*this,auxReport);
        nx_desk::Presenter<Machine> present(*this,plane,desktopPort,storage,gen,target.lanes,session);
        auto stream=present.stream();
        stream.input=input;
        const auto &usb=report.displayClock;
        const bool ok=probe.run(target,pair,!drive,displayHistory.result.before,storage,drive && training?&bank:nullptr,
                                drive && chart?&fields:nullptr,usb.independent()?usb.choice:0,
                                drive && displaySteps.level?&displaySteps.sink:nullptr,
                                scan && drive ? &feed : nullptr,live ? &stream : nullptr);
        const bool clean=!live || present.close(scanReport);
        if (scanReport.retained) auxReport.dirty=true;
        report.writes+=auxReport.writes+scanReport.stores;
        report.reg=auxReport.reg; report.last=auxReport.value;
        if (!ok || !clean || !line() || !owned() || (scan && (!dpuOwned() || scanReport.retained ||
            (drive && (scanReport.phase!=nx_dpu::Report::Done || !scanReport.released)))) ||
            (displaySteps.level && !displaySteps.before.same(auxReport.before))) {
            auxReport.sink.clearResult(); return false;
        }
        return true;
    }
    bool inspect() {
        report.generation=gen;
        report.super=super;
        report.cold=cold;
        report.marker=marker;
        if (marker && (!super || auditOnly || hidTrial || screen || sourcePort || computer || outlets)) return false;
        report.hid=hidTrial;
        report.pair=pair;
        if (sourcePort) report.otg="unknown";
        if (screen) {
            report.display="unknown";
            if (sourcePort || (!auditOnly && !((assigned || dataOnly) && hidTrial))) return false;
        }
        if (desktop && auxDrive) {
            // Loading IOMFB can sleep. Do it before any hardware mapping
            // and repeat all generation / supply checks after it returns.
            report.step="dp-client";
            if (nx_aux_input(gen)!=pair || (duplex && nx_screen_hid_input(gen)!=pair) ||
                !(client=nx_external_prepare())) {
                session=nx_desk::Client;
                return false;
            }
        }
        since=nowMs();
        report.step="maps";
        if (!open()) return false;
        owner=true;
        if (!auditOnly || auxDrive || scan || busCheck || computer) {
            const auto heat=temperature();
            if (heat!=nx_hid_watch::Ok) {
                report.step=heat==nx_hid_watch::Heat?"heat":"tsens";
                return false;
            }
        }
        report.step="rails";
        if (((auditOnly || super || duplex) && !active()) || !rails()) return false;
        powered=true;
        report.step="dock";
        if (!dock()) return false;
        if (computer) {
            report.step="fifo";
            if (!pcHandoff()) return false;
            report.step="confirm";
            const auto before=peripheral;
            return dock() && pcHandoff() && peripheral.matches(before,true) &&
                (!pcLaunch || peripheral.matches(pcRecord));
        }
        if (auxOnly) return displayProbe();
        report.step="handoff";
        hostphy::Transition<Machine> transition(*this,gen);
        const auto pre=cold ? transition.auditColdPipe() : super ? transition.pipe(true) :
                       screen ? transition.audit(false,true,true) :
                       (auditOnly || hidTrial) ? transition.auditUsb2(sourcePort) :
                       transition.audit();
        report.displayClock=pre.display;
        report.phy=pre.stage; report.error=pre.error;
        report.reg=unsigned(pre.pa); report.last=pre.value;
        if (pre.error || pre.stage!=hostphy::Clocks || pre.touched || !halted(this) || !line()) return false;
        if (!auditOnly && hidTrial && !super &&
            !report.displayClock.agrees(auditHistory.displayClock)) {
            report.step="clock-change";
            return false;
        }
        if (!super) return true;
        report.step=cold?"cold":"pipe";
        if (cold) {
            if (!coldPhy.inspect(report.displayClock.choice,connector.misc&2,report.start)) {
                if (pipeFault.pa) {report.reg=pipeFault.pa;report.last=pipeFault.value;}
                return false;
            }
            if (!auditOnly && !report.start.same(auditHistory.start)) {
                report.step="clock-change";
                return false;
            }
        } else if (!pipeHeld()) return false;
        uint32_t caps=0;
        if (!readPhysical(core+0xc14c,caps) || ((caps&3)!=1 && (caps&3)!=2)) return false;
        maxMbps=(caps&3)==2 ? 10000 : 5000;
        if (cold) return line() && halted(this);
        monitoring=true;
        return line() && pipeHeld();
    }
    State run() {
        if (auditOnly || (screen && !assigned && !dataOnly) || !inspect()) return Retryable;
        report.step="dma";
        report.attemptedDma=true;
        const bool mappedDma=domain.prepare(gen,this,held,halted);
        report.pinned=domain.retained();
        report.dma=domain.status();
        if (!mappedDma) return report.pinned?Retained:Retryable;
        report.step="power";
        if (!dock() || !rails() || !clocks()) return Stopped;
        if (cold) {
            report.step="qmp";
            if (!halted(this) || !line() || !coldPhy.start(auditHistory.start,kQmpUsb3Init)) return Stopped;
            report.displayClock={};
            monitoring=true;
            if (!pipeHeld() || !halted(this) || !line() || !dock()) return Stopped;
        }
        report.step="phy";
        const auto phy=super ? hostphy::Transition<Machine>(*this,gen).pipe(false) :
            dataOnly ? hostphy::Transition<Machine>(*this,gen).runDataHid(report.displayClock) :
            assigned ? hostphy::Transition<Machine>(*this,gen).runScreenHid(report.displayClock) :
            hidTrial ? hostphy::Transition<Machine>(*this,gen).runUsb2Hid(sourcePort,report.displayClock) :
            hostphy::prepare(*this,gen);
        report.phy=phy.stage; report.error=phy.error; report.reg=unsigned(phy.pa);
        report.last=phy.value; report.writes=phy.writes; report.repeater=phy.repeater;
        if (pipeFault.pa) {report.reg=pipeFault.pa;report.last=pipeFault.value;}
        if (!phy.ready()) return phy.touched?Retained:Stopped;
        host=true;
        op=pages[Core].va[0]&255;
        report.step="verify";
        if (!halted(this) || !rails() || !dock()) return Retained;
        return runHub();
    }
    State runHub() {
        report.step="hub";
        xhci::BoardHost probe(*this,domain,domain.stream(),domain.reservation(),
                              domain.window(),domain.config(),super?xhci::Link::Usb3:xhci::Link::Usb2,
                              super?xhci::Wiring::InheritedPipe:xhci::Wiring::UtmiOnly);
        if (hidTrial && !super) probe.onInput(heartbeat);
        if (duplex) {
            service.owner=this; service.display=dockVideo;
            if (!systemInput && !probe.onDesktop(service)) return Stopped;
        }
        if (systemInput) {
            if (!hidTrial || sourcePort || super || (outlets && auxOnly) ||
                (resuming && (auxOnly || outlets || !replug.native || !replug.start ||
                    !replug.busy || replug.gen!=gen || replug.pair!=pair || replug.owner!=this)) ||
                (auxOnly && (!duplex || !auxDrive || !desktop || !client))) return Stopped;
            auto *native=resuming?nx_native_reopen(replug.base,gen):nx_native_open(gen);
            if (!native || !(duplex ? probe.onNativeDesktop(*native,service) :
                outlets ? probe.onNativeOutlets(*native) : probe.onNative(*native))) {
                if (native) nx_native_end(gen);
                return Stopped;
            }
        }
        if (outlets && !systemInput) probe.externalOutlets();
        hostSince=nowMs();
        const auto r=marker ? probe.readMarker() :
            super && hidTrial ? probe.runCompanionHid(*this,heartbeat) :
            dataOnly ? probe.runDataHid(*this) : assigned ? probe.runScreenHid(*this) :
            hidTrial ? probe.runHid(*this,sourcePort) : probe.run();
        if (systemInput) nx_native_end(gen);
        else if (hidTrial) sink.revoke(gen);
        report.trace=r.trace;
        report.read=r.media;
        report.elapsed=unsigned(nowMs()-hostSince);
        report.inputs=r.inputs;
        report.keyboardReports=r.keyboardReports;
        report.mouseReports=r.mouseReports;
        report.inputError=r.inputError;
        report.unresolved=r.configurationUnresolved;
        report.dma=domain.status();
        report.hstep=unsigned(r.step); report.result=unsigned(r.result);
        report.commands=r.completions; report.halted=r.halted;
        if (report.dma!=2 || r.result==xhci::Result::Retain || (r.touched && !r.halted)) return Retained;
        if (!r.halted || r.configurationUnresolved || !line() || !rails()) return Stopped;
        if (r.result==xhci::Result::DirectInput) {
            if (!hidTrial || !sourcePort || screen || !r.directConfig || !r.inputs || r.inputs>2 ||
                r.inputError || (r.directKbps!=1500 && r.directKbps!=12000)) return Stopped;
            report.step="direct";
            report.directKbps=r.directKbps;
            report.config=r.directConfig;
            return Enumerated;
        }
        if (marker) {
            report.step="marker";
            if (r.result!=xhci::Result::Marker || !r.media.done() || !r.config.selfPowered ||
                !r.config.number || r.inputs || r.companionMbps || r.trace.issued ||
                temperature()!=nx_hid_watch::Ok) return Stopped;
        } else if (r.result!=xhci::Result::Hub || !r.config.number) return Stopped;
        if (duplex && (!service.finished || !watching || !cancelled || r.inputs>8 || r.inputError ||
            !r.config.selfPowered || session!=nx_desk::Stopped || auxReport.dirty ||
            auxReport.stage!=nx_dp_aux::Report::Complete || !auxReport.restored ||
            !scanReport.released || scanReport.retained)) return Stopped;
        if (super) {
            const auto rate=hidTrial?r.companionMbps:r.linkMbps;
            if ((rate!=5000 && rate!=10000) || rate>maxMbps || !pipeHeld()) return Stopped;
            if (hidTrial) {
                if (r.linkMbps!=480 || r.inputError || r.inputs>8 || r.trace.issued) return Stopped;
                report.companionMbps=rate;
                report.step="paired";
            }
        } else if (r.linkMbps!=480 || r.companionMbps) return Stopped;
        report.mbps=r.linkMbps;
        report.config=r.config.number;
        return Enumerated;
    }
#include "NxHostReplug.inc"
    unsigned finishCold(unsigned done) {
        if (!cold || auditOnly || !coldPhy.writes) return done;
        report.qmpResult=unsigned(coldPhy.result);
        // No release until the controller has demonstrably stopped. In
        // particular never drop PIPE under live DMA or a pending command.
        if (done!=Retained && domain.ready() && coldOwned() &&
            (!host || (report.halted && !report.unresolved)) &&
            (!coldPhy.usingPipe() || (coldPhy.running() && halted(this)))) {
            monitoring=false;
            report.isolated=coldPhy.isolate();
        }
        report.writes+=coldPhy.writes;
        if (pipeFault.pa) {report.reg=pipeFault.pa; report.last=pipeFault.value;}
        if (!report.isolated) {
            report.step="qmp-retained";
            return Retained;
        }
        return done;
    }
    // Never map a writable xHC, repeater channel, reset controller or
    // PHY for this path. A separately checked Port adapter is the only
    // writer of the device and session registers after the DMA grant.
    bool pcHandoff() {
        auto get=[&](uint64_t pa,uint32_t &v) {return readPhysical(pa,v);};
        return computer && auditOnly && !host && halted(this) && line() &&
            peripheral.frame.capture(get) && halted(this) && line();
    }
    static bool pcLocal(void *p,dma::Window w,const dma::Config &c) {
        auto &s=*static_cast<Machine *>(p);
        return s.computer && s.pcLaunch && s.auditOnly && s.watching && !s.host &&
            s.powered && held(p) && s.domain.owns(w,c,s.domain.reservation()) && s.gen==c.generation &&
            nx_ac_awake() && nx_touch_supply_ready() && !(sheng_dp_is_active && sheng_dp_is_active()) &&
            s.clocks();
    }
    static bool pcVerify(void *p,dma::Window w,const dma::Config &c,bool streaming) {
        auto &s=*static_cast<Machine *>(p);
        if (!pcLocal(p,w,c)) return false;
        if (streaming) return s.domain.checkActive() && pcLocal(p,w,c);
        if (!s.domain.lockStream()) return false;
        const bool ok=s.domain.verifyMapped(s.domain,s.domain.reservation(),w,c);
        s.domain.unlockStream();
        return ok && pcLocal(p,w,c);
    }
    static bool pcMonitor(void *p) {
        auto &s=*static_cast<Machine *>(p);
        if (!s.watching || !s.pcLaunch || !s.computer || s.cancelled || s.invalid || !held(p)) return false;
        const auto now=s.nowMs();
        if (now<s.verified || (s.verified && now-s.verified>=500)) return false;
        const int rc=nx_hid_watch_live(s.gen);
        if (!rc) return false;
        const auto heat=s.temperature();
        if (rc!=1 || heat!=nx_hid_watch::Ok) {
            s.cancelled=true;
            s.stopReason=heat==nx_hid_watch::Ok ? nx_hid_watch::Cancel : heat;
            return false;
        }
        if (!s.line() || !s.clocks()) return false;
        if (!s.verified || now-s.verified>=200) {
            if (!pcVerify(p,s.domain.window(),s.domain.config(),true) ||
                !s.line() || !s.clocks()) return false;
            s.verified=now;
        }
        return nx_hid_watch_live(s.gen)==1;
    }
    static void pcUpdate(void *p,const pc::Activity &a) {
        auto &s=*static_cast<Machine *>(p);
        // Called from the serial thread, sometimes under its node mutex.
        // Do not block or call back into the node, GLINK or the SMMU.
        if (!take()) return;
        if (pcBusy==s.gen) {
            pcRecord=s.peripheral;
            pcRecord.step=s.report.step;
            pcRecord.rail=s.report.rails;
            pcRecord.page=s.report.page;
            pcRecord.pinned=s.domain.retained();
            pcRecord.dma=s.domain.status();
            pcRecord.io=a;
        }
        drop();
    }
    unsigned pcStart() {
        if (pcNetwork) {
            report.step="interface";
            if (!nx_pc_network_ready()) return Idle;
        }
        report.step="watch";
        if (!pcLaunch || !line() || !halted(this) || temperature()!=nx_hid_watch::Ok ||
            !nx_pc_begin(gen,pair)) return Idle;
        watching=true;
        report.step="dma";
        report.attemptedDma=true;
        if (!domain.prepare(gen,this,held,halted) || !pcMonitor(this) || !halted(this)) return Retained;
        report.step=pcNetwork?"ethernet":"serial";
        const pc::Backend ops{this,peripheral.misc,peripheral.frame,domain.window(),domain.config(),
                              pcLocal,pcVerify,pcMonitor,pcUpdate,pcNetwork};
        const bool stopped=pc::nx_pc_run(&ops,&peripheral.io);
        report.halted=peripheral.io.halted;
        report.writes=peripheral.io.writes+peripheral.io.scratch;
        return stopped && report.halted && peripheral.io.stage==pc::Restored && halted(this)
            ? Stopped : Retained;
    }
    static void pcWorker(void *p,wait_result_t) {
        thread_set_thread_name(current_thread(),"nx_host");
        __atomic_store_n(&state,Running,__ATOMIC_RELEASE);
        auto &s=*static_cast<Machine *>(p);
        const bool pass=s.inspect();
        const unsigned done=pass && s.pcLaunch ? s.pcStart() : unsigned(Idle);
        if (s.watching)
            nx_hid_watch_end(s.gen,s.cancelled && done==Stopped,s.stopReason);
        if (done==Idle) {
            s.owner=false;
            for (auto &w:s.pages) w.close();
        }
        auto &r=s.peripheral;
        r.io.network=s.pcNetwork;
        r.gen=s.gen; r.pair=s.pair;
        r.rail=s.report.rails; r.page=s.report.page;
        r.pinned=s.report.pinned=s.domain.retained();
        r.dma=s.report.dma=s.domain.status();
        r.qualified=pass && !s.pcLaunch;
        r.step=r.qualified?"checked":s.report.step;
        while (!take()) IOSleep(1);
        pcRecord=r;
        railHistory=s.sample;
        retiredPort=s.gen; retiredInput=s.pair;
        pcBusy=0;
        auditPassed=false;
        auditHistory={};
        displayHistory.ready=false; busRecord.ready=false;
        if (done!=Idle) {
            requested=s.gen;
            history=s.report;
            history.step=s.pcNetwork?(done==Stopped?"ncm-stopped":"ncm-retained"):
                (done==Stopped?"acm-stopped":"acm-retained");
        }
        __atomic_store_n(&state,done,__ATOMIC_RELEASE);
        drop();
        thread_terminate(current_thread());
    }
    static Machine *pcMachine(void *where,unsigned g,unsigned i,unsigned mode) {
        auto *s=new(where) Machine(g,i,true,false,Idle,false,0);
        s->computer=true;s->pcLaunch=mode!=0;s->pcNetwork=mode==2;
        return s;
    }
    static void worker(void *p,wait_result_t) {
        thread_set_thread_name(current_thread(),"nx_host");
        __atomic_store_n(&state,Running,__ATOMIC_RELEASE);
        auto &s=*static_cast<Machine *>(p);
        const bool checked=s.auditOnly && s.inspect();
        const unsigned result=s.auditOnly ? s.previous : s.finishCold(unsigned(s.run()));
        const bool unsafe=s.auxReport.dirty || s.busReport.dirty;
        const unsigned done=unsafe ? unsigned(Retained) : result;
        const bool pass=checked || (s.duplex && !s.auditOnly && done==Enumerated);
        if (s.watching) nx_hid_watch_end(s.gen,s.desktop ? pass && s.session==nx_desk::Stopped :
                                       s.cancelled && s.report.halted && done==Enumerated,s.stopReason);
        if ((s.auditOnly && !unsafe) || done==Retryable) {
            s.owner=false;
            for (auto &w:s.pages) w.close();
            for (auto &w:s.dpu) w.close();
        }
        while (!take()) IOSleep(1);
        railHistory=s.sample;
        if (s.busCheck) {
            busRecord={s.busReport,s.gen,s.pair,s.report.rails,s.report.page,pass && !s.busPark};
            busBusy=0;
            displayHistory.ready=false;
        } else if (s.auxOnly) {
            s.auxReport.generation=s.gen;
            s.auxReport.input=s.pair;
            displayHistory={s.auxReport,s.report.rails,s.report.page,s.report.step,pass,s.scan,s.scanReport,
                            s.desktop,s.session,s.duplex};
            displayBusy=desktopBusy=0;
            if (s.auxDrive) displaySteps.complete(pass,s.duplex?14:s.desktop?12:s.scan?10:s.chart?7:s.training?6:5,
                                                 s.report,s.auxReport);
        }
        if (s.auditOnly) {
            s.report.dedicated=pass && s.dataOnly;
            s.report.observed=pass && s.screen && !s.assigned && !s.dataOnly;
            s.report.checked=pass && s.assigned && !s.auxOnly;
            auditHistory=s.report;
            auditHistory.qualified=pass && s.super;
            auditPassed=pass && !s.screen && !s.super;
            auditing=0;
        } else {
            history=s.report;
            s.offerResume(done);
        }
        if (unsafe) {
            history=s.report;
            history.step=s.busReport.dirty?"pipe-retained":"dp-retained";
        }
        __atomic_store_n(&state,done,__ATOMIC_RELEASE);
        drop();
        thread_terminate(current_thread());
    }
};
} // namespace
} // namespace nx_usb::powered

// A separate post-halt request never clears the one-shot state for
// nxHostQueue, the peripheral path, other roles or display operations.
static int nxReplugQueue(unsigned gen,bool start) {
    using namespace nx_usb::powered;
    if (gen<3 || gen>=0x80000000 || !nx_online::allowed()) return -EINVAL;
    if (!take()) return -EBUSY;
    const auto mode=replug.mode, base=replug.base;
    const bool native=replug.native;
    const bool offered=replug.owner!=nullptr && !replug.busy;
    drop();
    if (!offered) return -EALREADY;
    // No IOKit or staged-link call with the host snapshot lock held.
    if (native && !nx_native_drained(base)) return -EAGAIN;
    const auto token=mode==nx_hid_watch::Screen ? nx_screen_hid_input(gen) :
        mode==nx_hid_watch::Quiet ? nx_dpair_input(gen) : nx_hid_input(gen);
    if (!token || token==UINT32_MAX) return -EAGAIN;
    if (!take()) return -EBUSY;
    const auto old=__atomic_load_n(&state,__ATOMIC_ACQUIRE);
    if (!replug.owner || mode!=replug.mode || native!=replug.native || base!=replug.base ||
        replug.busy || pcBusy || auditing ||
        busBusy || desktopBusy || displayBusy || replug.count==UINT32_MAX ||
        old!=unsigned(replug.changed?Stopped:Enumerated) || requested!=replug.base ||
        history.generation!=replug.base || history.pair!=replug.original ||
        gen<=replug.base || gen<=replug.gen || token<=replug.original || token<=replug.pair) {
        drop(); return -EALREADY;
    }
    if (start && (!replug.checked || gen-replug.gen!=1 || token-replug.pair!=1)) {
        drop(); return -EAGAIN;
    }
    const auto before=replug;
    replug.gen=gen; replug.pair=token; replug.busy=true; replug.start=start;
    replug.stage=start?"starting":"checking";
    if (start) requested=gen;
    else auditing=gen;
    __atomic_store_n(&state,Queued,__ATOMIC_RELEASE);
    thread_t thread=nullptr;
    if (kernel_thread_start(Machine::resumeWorker,replug.owner,&thread)!=KERN_SUCCESS) {
        replug=before;
        requested=replug.base;
        auditing=0;
        __atomic_store_n(&state,old,__ATOMIC_RELEASE);
        drop(); return -ENOMEM;
    }
    drop();
    thread_deallocate(thread);
    return 0;
}
extern "C" int nx_replug_check_submit(unsigned gen) {return nxReplugQueue(gen,false);}
extern "C" int nx_replug_submit(unsigned gen) {return nxReplugQueue(gen,true);}
extern "C" int nx_replug_text(char *out,size_t n) {
    using namespace nx_usb::powered;
    if (!out || !n) return 0;
    if (!take()) return snprintf(out,n,"replug=busy");
    const auto r=replug;
    drop();
    const bool ready=r.owner && !r.busy && (!r.native || nx_native_drained(r.base));
    return snprintf(out,n,
        "replug=%s base=%u original=%u mode=%u changed=%u gen=%u input=%u count=%u "
        "stage=%u offset=%04x attempts=%u polls=%u eligible=%u native=%u",
        r.stage?r.stage:"none",r.base,r.original,r.mode,unsigned(r.changed),r.gen,r.pair,r.count,
        unsigned(r.reset.stage),r.reset.offset,r.reset.attempts,r.reset.polls,
        unsigned(ready),unsigned(r.native));
}
static int nxPcQueue(unsigned gen,unsigned mode) {
    using namespace nx_usb::powered;
    const bool start=mode!=0;
    if (mode>2 || gen<(start?4u:3u) || !nx_online::allowed()) return -EINVAL;
    const auto token=nx_pc_input(gen);
    if (!token) return -EAGAIN;
    if (!take()) return -EBUSY;
    const unsigned current=__atomic_load_n(&state,__ATOMIC_ACQUIRE);
    if (current!=Idle || pcBusy || auditing || busBusy || displayBusy || desktopBusy ||
        requested || displaySteps.level || busRecord.result.writes ||
        desktopPort.state()!=nx_desk::Absent || desktopPort.broken() ||
        gen<=retiredPort || token<=retiredInput || gen<=auditHistory.generation || token<=auditHistory.pair) {
        drop();
        return current==Queued || current==Running ? -EBUSY : -EALREADY;
    }
    if (start && (!pcRecord.next(gen,token) || pcRecord.gen!=retiredPort || pcRecord.pair!=retiredInput)) {
        drop(); return -EAGAIN;
    }
    alignas(Machine) static uint8_t storage[sizeof(Machine)];
    pcBusy=gen;
    __atomic_store_n(&state,Queued,__ATOMIC_RELEASE);
    thread_t thread=nullptr;
    if (kernel_thread_start(Machine::pcWorker,Machine::pcMachine(storage,gen,token,mode),&thread)!=KERN_SUCCESS) {
        pcBusy=0;
        __atomic_store_n(&state,Idle,__ATOMIC_RELEASE);
        drop();
        return -ENOMEM;
    }
    drop();
    thread_deallocate(thread);
    return 0;
}
extern "C" int nx_pc_check_submit(unsigned gen) {return nxPcQueue(gen,0);}
extern "C" int nx_pc_submit(unsigned gen) {return nxPcQueue(gen,1);}
extern "C" int nx_ncm_submit(unsigned gen) {return nxPcQueue(gen,2);}
extern "C" int nx_ncm_text(char *out,size_t n) {
    using namespace nx_usb::powered;
    if (!out || !n) return 0;
    if (!take()) return snprintf(out,n,"ncm=busy");
    const unsigned pending=pcBusy;
    const auto r=pcRecord;
    const auto current=__atomic_load_n(&state,__ATOMIC_ACQUIRE);
    drop();
    if (pending && r.gen!=pending) return snprintf(out,n,"ncm=checking gen=%u",pending);
    if (!r.io.network) return snprintf(out,n,"ncm=idle");
    const auto &a=r.io;
    const auto &v=a.net;
    const char *stateName=pending?(a.stage==nx_usb::pc::Ready?"running":"starting"):
        !r.dma?"rejected":current==Stopped?"stopped":"retained";
    return snprintf(out,n,"ncm=%s gen=%u input=%u step=%s rail=%d fifo=%d misc=%02x "
        "dma=%d pinned=%u stage=%u err=%u writes=%u scratch=%u halted=%u "
        "connects=%u resets=%u speed=%u config=%u alt=%u notifications=%u polls=%u "
        "node=%u unit=%u enabled=%u link=%u bps=%u changes=%u reason=%u "
        "rx=%u tx=%u in=%u out=%u bad=%u filtered=%u full=%u cleared=%u submitted=%u delivered=%u nobuf=%u",
        stateName,r.gen,r.pair,r.step?r.step:"none",r.rail,int(r.frame.fifo),r.misc,r.dma,
        unsigned(r.pinned),unsigned(a.stage),unsigned(a.error),a.writes,a.scratch,unsigned(a.halted),
        a.connects,a.resets,a.speed,unsigned(a.configured),unsigned(a.dtr),a.notifications,a.polls,
        unsigned(a.node),v.unit,unsigned(v.enabled),unsigned(v.active()),v.bps,v.links,v.reason,
        v.rx,v.tx,a.inBlocks,a.outBlocks,a.badBlocks,v.blocked,v.full,v.cleared,v.framesOut,v.delivered,v.noBuffer);
}
extern "C" int nx_pc_text(char *out,size_t n) {
    using namespace nx_usb::powered;
    if (!out || !n) return 0;
    if (!take()) return snprintf(out,n,"acm=busy");
    const unsigned pending=pcBusy;
    const auto r=pcRecord;
    const auto current=__atomic_load_n(&state,__ATOMIC_ACQUIRE);
    drop();
    if (pending && r.gen!=pending) return snprintf(out,n,"acm=checking gen=%u",pending);
    if (r.io.network) return snprintf(out,n,"acm=reserved gen=%u",r.gen);
    const auto &a=r.io;
    const char *status=!r.gen?"idle":pending?(a.stage==nx_usb::pc::Ready?"running":"starting"):
        r.qualified?"checked":!r.dma?"rejected":current==Stopped?"stopped":"retained";
    return snprintf(out,n,"acm=%s gen=%u input=%u step=%s rail=%d page=%03x fifo=%d misc=%02x "
        "dma=%d pinned=%u stage=%u err=%u writes=%u scratch=%u halted=%u node=%u "
        "connects=%u resets=%u speed=%u config=%u dtr=%u open=%u events=%u setups=%u polls=%u",
        status,r.gen,r.pair,r.step?r.step:"none",r.rail,r.page,int(r.frame.fifo),r.misc,
        r.dma,unsigned(r.pinned),unsigned(a.stage),unsigned(a.error),a.writes,a.scratch,unsigned(a.halted),
        unsigned(a.node),a.connects,a.resets,a.speed,unsigned(a.configured),unsigned(a.dtr),unsigned(a.open),
        a.events,a.setups,a.polls);
}

// A rejected preflight is not a used controller. Permit the operator to
// retire precisely that failed attempt and obtain a new pair in this boot.
// No controller or SMMU operation is performed here. Never rearm a worker
// that reached DMA setup, even if it reports no retained pages. Preserve
// the high-water marks so a stale grant cannot be replayed after clearing.
extern "C" int nx_host_rearm(unsigned gen) {
    using namespace nx_usb::powered;
    if (gen<2 || !nx_online::allowed()) return -EINVAL;
    if (!take()) return -EBUSY;
    const auto current=__atomic_load_n(&state,__ATOMIC_ACQUIRE);
    if (current==Running || current==Queued || auditing || displayBusy) {
        drop(); return -EBUSY;
    }
    const auto &r=history;
    if (current!=Retryable || gen!=requested || r.generation!=gen || !r.pair ||
        r.attemptedDma || r.pinned || r.dma || r.writes || r.result || r.unresolved ||
        r.commands || r.halted || r.hstep || r.trace.issued || r.trace.raised) {
        drop(); return -EALREADY;
    }
    retiredPort=auditHistory.generation>gen ? auditHistory.generation : gen;
    retiredInput=auditHistory.pair>r.pair ? auditHistory.pair : r.pair;
    requested=0;
    history={}; auditHistory={}; auditPassed=false;
    // Keep the irreversible display history and advancement limits.
    displayHistory.ready=false;
    __atomic_store_n(&state,Idle,__ATOMIC_RELEASE);
    drop();
    return 0;
}

// 0 normal dock/OTG, 1 passive display or live Pin C/D, 2 independent
// USB2 pair on a quiet display, 3 inherited PIPE on a plain USB dock.
// 4 DPTX0 preflight, 5 DPTX0 AUX only. Both exclude xHC and USB DMA.
// Only the separate display wrappers may touch a quiescent display
// mux. Mode 6 trains an assigned 2/4-lane RBR link. Only mode 7 may additionally
// run the P0 checkerboard. Neither has DMA or a desktop framebuffer.
// Mode 8 is a separate cold USB-only PHY request, never a fallback.
// 9 and 10 are the isolated private grid, 11 and 12 the external IOMFB.
// 13/14 add a configured high speed HID path to the IOMFB. None
// of the three preparations can qualify another display mode.
// 15 checks a halted USB-only PIPE, 32 parks it on UTMI. Neither
// starts a host or prepares a later display operation.
// Bit 4 is a distinct HID launch on a powered hub, never on OTG. It
// authorizes per-port class requests, not a phone supply or PHY vote.
static int nxHostQueue(unsigned gen,bool audit,bool hid=false,unsigned display=0) {
    // Native HC uses only measured sink paths. Mode 38 also requires
    // both display proofs from mode 13 and a live independent UTMI.
    // It does not grant port switching, a source path or SS lane access.
    // Modes 39..41 explicitly grant individual, protected downstream
    // outlets to native USB2. Never inherit that option on desktop or SS.
    const bool system=display>=35 && display<=41;
    if (system) {
        if (audit || !hid || gen<3 || gen>=0x80000000u) return -EINVAL;
        display=display==38 ? 14 : display>=39 ? 16+(display-39) : display-35;
    }
    const bool marker=display==33 || display==34;
    if (marker && (audit || hid || gen<4 || gen>=0x80000000u)) return -EINVAL;
    const bool outlets=display&16;
    const bool cold=display==8 || display==34;
    if (cold || marker) display=3;
    display&=~16u;
    if (outlets && (audit || !hid || display>2)) return -EINVAL;
    const bool busCheck=display==15 || display==32,busPark=display==32;
    const bool duplex=display==13 || display==14;
    const bool desktop=display==11 || display==12 || duplex;
    const bool scan=display==9 || display==10 || desktop;
    const bool auxOnly=(display>=4 && display<=7) || scan || busCheck,auxDrive=(display>=5 && display<=7) ||
        display==10 || display==12 || display==14;
    const bool screen=display==1 || display==2 || auxOnly,dataOnly=display==2,super=display==3;
    if ((display>7 && !scan && !busCheck) || (dataOnly && !hid) || (auxOnly && !duplex && (!audit || hid)) ||
        (duplex && (audit!=(display==13) || hid!=(display==14)))) return -EINVAL;
    using namespace nx_usb::powered;
    if (gen<2 || !nx_online::allowed()) return -EINVAL;
    // screen+audit is telemetry only. screen+hid+audit is a separate
    // non-writing Pin C/D preflight. Only screen+hid (without audit) may
    // consume that result and a new measurement to begin a short trial.
    if ((audit && hid && !screen) || (screen && !audit && !hid)) return -EINVAL;
    const unsigned token=super ? (hid?nx_ss_hid_input(gen):nx_ss_input(gen)) : dataOnly ? nx_dpair_input(gen) :
        auxOnly ? nx_aux_input(gen) : screen && hid ? nx_screen_hid_input(gen) :
        screen ? nx_screen_audit_input(gen) :
        audit ? nx_host_audit_input(gen) : hid ? nx_hid_input(gen) : nx_host_input(gen);
    if (!token || ((duplex || busCheck) && nx_screen_hid_input(gen)!=token)) return -EAGAIN;
    uint32_t observed=0,word=0;
    if ((audit || hid || super) && (!nx_ucsi_connection(&observed,&word) || observed!=gen)) return -EAGAIN;
    nx_pipe::Signature pipe{};
    uint64_t pipeAt=0;
    if (super) {
        nx_host_path::Evidence e{};
        if (!nx_port_evidence(&e.alt,&e.pan,&e.port,&pipeAt) || e.port.generation!=gen ||
            e.port.status!=word || !nx_pipe::port(e.alt,e.pan,e.port,pipeAt)) return -EAGAIN;
        pipe=nx_pipe::Signature::from(e);
    }
    if (screen && word!=nx_display_usb::partner) return -EAGAIN;
    // Never spend the single HID launch on a pair that expired while
    // waiting for the next battery cycle. Obtain this immutable copy
    // before taking the host lock; the worker still repeats all checks.
    const bool trial=(screen && hid && !audit) || auxDrive;
    nx_display_usb::Link link{};
    uint64_t at=0;
    unsigned indications=0,reverse=0;
    if (trial || auxOnly) {
        nx_host_path::Evidence e{};
        if (!nx_port_evidence(&e.alt,&e.pan,&e.port,&at) || e.port.generation!=gen ||
            !(dataOnly ? nx_display_usb::quietData(e.alt,e.pan,e.port,at) :
                         nx_display_usb::assigned(e.alt,e.pan,e.port,at,auxOnly && !duplex && !busCheck))) return -EAGAIN;
        link=nx_display_usb::Link::from(e);
        indications=e.port.events.indications;
        if (!dataOnly) reverse=e.alt.orientation;
    }
    const bool source=(audit || hid) && word==nx_otg::sourceWord;
    if ((outlets || system) && source) return -EINVAL;
    if (system && !nx_native_watch_ready(gen,token,duplex?nx_hid_watch::DesktopHid:
        dataOnly?nx_hid_watch::Quiet:screen?nx_hid_watch::Screen:nx_hid_watch::Dock)) return -EAGAIN;
    if (!take()) return -EBUSY;
    const unsigned prior=__atomic_load_n(&state,__ATOMIC_ACQUIRE);
    if ((prior!=Idle && prior!=Retryable) || gen<=requested || gen<=auditHistory.generation ||
        gen<=retiredPort || token<=retiredInput) {
        drop();
        return prior==Running || prior==Queued ? -EBUSY:-EALREADY;
    }
    if (marker && (auditHistory.display || auditHistory.otg || word!=auditHistory.status ||
        auditHistory.writes || auditHistory.attemptedDma || gen-1!=auditHistory.generation)) {
        drop(); return -EAGAIN;
    }
    if (super && !audit && (!auditHistory.qualified || cold!=auditHistory.cold || requested || !token ||
        token-1!=auditHistory.pair || !pipe.follows(auditHistory.ss,pipeAt))) {
        drop();
        return -EAGAIN;
    }
    const bool qualifiedDisplay=dataOnly ? auditHistory.dedicated : auditHistory.checked;
    if (auxOnly && (requested || !displaySteps.permits(display,link,indications,reverse))) {
        drop();return -EALREADY;
    }
    if (busCheck && (displaySteps.level || busRecord.result.writes ||
        desktopPort.state()!=nx_desk::Absent || desktopPort.broken())) {
        drop();return -EALREADY;
    }
    if (busPark && (!busRecord.ready || busRecord.result.step!=nx_pipe::park::Result::Ready ||
        !auditHistory.display || auditHistory.writes || auditHistory.attemptedDma ||
        gen-1!=busRecord.gen || token-1!=busRecord.pair ||
        busRecord.gen!=auditHistory.generation || busRecord.pair!=auditHistory.pair ||
        word!=auditHistory.status || indications!=auditHistory.indications ||
        reverse!=((auditHistory.misc>>1)&1) || !link.follows(auditHistory.link,at))) {
        drop();return -EAGAIN;
    }
    if (desktop && (desktopPort.state()!=nx_desk::Absent || desktopPort.broken())) {
        drop();return -EALREADY;
    }
    if (auxDrive && (!displayHistory.ready || !auditHistory.display || scan!=displayHistory.scan ||
        desktop!=displayHistory.desktop || duplex!=displayHistory.duplex ||
        (duplex && auditHistory.displayClock.choice!=3 && auditHistory.displayClock.choice!=0x203) ||
        (scan && displayHistory.plane.phase!=nx_dpu::Report::Idle) ||
        displayHistory.result.stage!=nx_dp_aux::Report::Qualified ||
        displayHistory.result.generation!=auditHistory.generation ||
        gen-1!=auditHistory.generation || token-1!=auditHistory.pair ||
        indications!=auditHistory.indications || reverse!=((auditHistory.misc>>1)&1) ||
        !link.follows(auditHistory.link,at))) {
        drop();
        return -EAGAIN;
    }
    if (trial && !auxDrive && (!qualifiedDisplay || !link.follows(auditHistory.link,at) ||
        indications!=auditHistory.indications || (!dataOnly && reverse!=((auditHistory.misc>>1)&1)))) {
        drop();
        return -EAGAIN;
    }
    const bool qualified=duplex ? displayHistory.ready && displayHistory.duplex && auditHistory.display :
                        super ? auditHistory.qualified && !auditHistory.display :
                        screen ? qualifiedDisplay && auditHistory.display :
                                  auditPassed && !auditHistory.display;
    if (hid && !audit && (!qualified || !auditHistory.generation || requested ||
        gen-1!=auditHistory.generation || token-1!=auditHistory.pair ||
        word!=auditHistory.status || source!=bool(auditHistory.otg))) {
        drop();
        return -EAGAIN;
    }
    alignas(Machine) static uint8_t storage[sizeof(Machine)];
    const unsigned old=requested;
    if (busCheck) busBusy=gen;
    else if (auxOnly) displayBusy=gen;
    if (desktop) desktopBusy=gen;
    if (audit) auditing=gen;
    else requested=gen;
    __atomic_store_n(&state,Queued,__ATOMIC_RELEASE);
    thread_t thread=nullptr;
    if (kernel_thread_start(Machine::worker,new(storage) Machine(gen,token,audit,source,prior,hid,display,outlets,cold,marker,system),&thread)!=KERN_SUCCESS) {
        requested=old;
        auditing=displayBusy=desktopBusy=busBusy=0;
        __atomic_store_n(&state,prior,__ATOMIC_RELEASE);
        drop();
        return -ENOMEM;
    }
    pcRecord.qualified=false;
    drop();
    thread_deallocate(thread);
    return 0;
}

extern "C" int nx_hid_submit(unsigned gen) { return nxHostQueue(gen,false,true); }
static inline __attribute__((always_inline)) int nxNativeQueue(unsigned gen,bool sockets) {
    using namespace nx_usb::powered;
    if (gen<3 || gen>=0x80000000u || !nx_online::allowed()) return -EINVAL;
    if (!take()) return -EBUSY;
    const bool plain=auditPassed && !auditHistory.display;
    const bool candidate=auditHistory.generation==gen-1 && !auditHistory.otg &&
        (plain || auditHistory.checked || auditHistory.dedicated);
    const unsigned mode=(sockets ? 39u : 35u)+(auditHistory.dedicated ? 2u : auditHistory.checked ? 1u : 0u);
    drop();
    return candidate ? nxHostQueue(gen,false,true,mode):-EAGAIN;
}
extern "C" int nx_native_submit(unsigned gen) {return nxNativeQueue(gen,false);}
extern "C" int nx_native_outlet_submit(unsigned gen) {return nxNativeQueue(gen,true);}
extern "C" int nx_hid_outlet_submit(unsigned gen) {
    using namespace nx_usb::powered;
    if (gen<2 || !nx_online::allowed()) return -EINVAL;
    if (!take()) return -EBUSY;
    const bool plain=auditPassed && !auditHistory.display;
    const bool candidate=auditHistory.generation==gen-1 && !auditHistory.otg &&
        (plain || auditHistory.checked || auditHistory.dedicated);
    const unsigned mode=auditHistory.dedicated ? 18u : auditHistory.checked ? 17u : 16u;
    drop();
    // The queue repeats all generation and evidence checks after taking
    // the lock again. This wrapper does not store a reusable grant.
    if (!candidate) return -EAGAIN;
    return nxHostQueue(gen,false,true,mode);
}
extern "C" int nx_host_submit(unsigned gen) { return nxHostQueue(gen,false); }
extern "C" int nx_hid_diag_text(char *out,size_t n) {
    using namespace nx_usb::powered;
    if (!out || !n) return 0;
    if (!take()) return snprintf(out,n,"hid=busy");
    const unsigned s=__atomic_load_n(&state,__ATOMIC_ACQUIRE);
    const auto r=history;
    drop();
    if (s==Queued || s==Running) return snprintf(out,n,"hid=busy");
    if (!r.hid) return snprintf(out,n,"hid=idle");
    const auto &t=r.trace;
    const int size=snprintf(out,n,"hid=done gen=%u elapsed_ms=%u portsc=%08x completion=%u ports=%u "
        "powered=%08x connected=%08x enabled=%08x changed=%08x hub_ma=%u config_ma=%u power_good_ms=%u",
        r.generation,r.elapsed,t.portsc,t.code,t.ports,t.powered,t.connected,t.enabled,t.changed,
        t.controllerMa,t.budgetMa,t.powerGoodMs);
    if (size<0 || size_t(size)>=n || !(t.secondary || t.behind || t.wheels || t.issued)) return size;
    const int extra=snprintf(out+size,n-size_t(size)," sub_ports=%u sub_inputs=%u wheels=%u",
        t.secondary,t.behind,t.wheels);
    if (extra<0) return extra;
    const int at=size+extra;
    if (size_t(at)>=n || !t.issued) return at;
    const int switches=snprintf(out+at,n-size_t(at)," switched=%08x unconfirmed=%08x",t.issued,t.raised);
    return switches<0?switches:at+switches;
}
extern "C" int nx_dpair_check_submit(unsigned gen) { return nxHostQueue(gen,true,true,2); }
extern "C" int nx_dpair_submit(unsigned gen) { return nxHostQueue(gen,false,true,2); }
extern "C" int nx_screen_audit_submit(unsigned gen) { return nxHostQueue(gen,true,false,1); }
extern "C" int nx_screen_check_submit(unsigned gen) { return nxHostQueue(gen,true,true,1); }
extern "C" int nx_screen_hid_submit(unsigned gen) { return nxHostQueue(gen,false,true,1); }
extern "C" int nx_ss_read_submit(unsigned gen) {return nxHostQueue(gen,false,false,33);}
extern "C" int nx_ss_cold_read_submit(unsigned gen) {return nxHostQueue(gen,false,false,34);}
extern "C" int nx_ss_check_submit(unsigned gen) {return nxHostQueue(gen,true,false,3);}
extern "C" int nx_ss_submit(unsigned gen) {return nxHostQueue(gen,false,false,3);}
extern "C" int nx_ss_hid_submit(unsigned gen) {return nxHostQueue(gen,false,true,3);}
extern "C" int nx_ss_cold_check_submit(unsigned gen) {return nxHostQueue(gen,true,false,8);}
extern "C" int nx_ss_cold_submit(unsigned gen) {return nxHostQueue(gen,false,false,8);}
extern "C" int nx_ss_cold_hid_submit(unsigned gen) {return nxHostQueue(gen,false,true,8);}
extern "C" int nx_aux_check_submit(unsigned gen) {return nxHostQueue(gen,true,false,4);}
extern "C" int nx_aux_submit(unsigned gen) {return nxHostQueue(gen,true,false,5);}
extern "C" int nx_chart_submit(unsigned gen) {return nxHostQueue(gen,true,false,7);}
extern "C" int nx_scan_check_submit(unsigned gen) {return nxHostQueue(gen,true,false,9);}
extern "C" int nx_scan_submit(unsigned gen) {return nxHostQueue(gen,true,false,10);}
extern "C" int nx_desk_check_submit(unsigned gen) {return nxHostQueue(gen,true,false,11);}
extern "C" int nx_desk_submit(unsigned gen) {return nxHostQueue(gen,true,false,12);}
extern "C" int nx_dock_check_submit(unsigned gen) {return nxHostQueue(gen,true,false,13);}
extern "C" int nx_dock_submit(unsigned gen) {return nxHostQueue(gen,false,true,14);}
extern "C" int nx_dock_native_submit(unsigned gen) {return nxHostQueue(gen,false,true,38);}
extern "C" int nx_park_check_submit(unsigned gen) {return nxHostQueue(gen,true,false,15);}
extern "C" int nx_park_submit(unsigned gen) {return nxHostQueue(gen,true,false,32);}
extern "C" int nx_park_text(char *out,size_t n) {
    using namespace nx_usb::powered;
    using Phase=nx_pipe::park::Result;
    if (!out || !n) return 0;
    if (!take()) return snprintf(out,n,"pipe=busy");
    const auto t=busRecord;
    const unsigned busy=busBusy;
    drop();
    if (busy) return snprintf(out,n,"pipe=running gen=%u",busy);
    if (!t.gen) return snprintf(out,n,"pipe=idle");
    const auto &r=t.result;
    const auto &s=r.snapshot;
    const char *name=r.dirty?"retained":r.step==Phase::Isolated?"isolated":
        t.ready && r.step==Phase::Ready?"checked":"blocked";
    const int k=snprintf(out,n,
        "pipe=%s gen=%u input=%u stage=%u rail=%d page=%03x reg=%08x value=%08x "
        "from=%u reverse=%u writes=%u recovery=%u retained=%u",
        name,t.gen,t.pair,unsigned(r.step),t.rails,t.page,r.pa,r.value,s.chosen,s.flip,r.writes,
        unsigned(r.released),unsigned(r.dirty));
    if (k<=0 || size_t(k)>=n) {out[0]=0;return 0;}
    return k;
}
extern "C" nx_desk::Portal *nx_desktop_portal() {return &nx_usb::powered::desktopPort;}
extern "C" int nx_desk_text(char *out,size_t n) {
    using namespace nx_usb::powered;
    if (!out || !n) return 0;
    if (!take()) return snprintf(out,n,"desk=busy");
    const unsigned pending=desktopBusy;
    const bool prior=displayHistory.desktop;
    const unsigned gen=pending?pending:prior?displayHistory.result.generation:0;
    const bool ready=!pending && prior && displayHistory.ready;
    const bool retained=!pending && prior && displayHistory.result.dirty;
    const unsigned reason=!pending && prior?unsigned(displayHistory.reason):0;
    const auto r=desktopPort.view();
    const bool rejected=desktopPort.broken();
    drop();
    if (!gen) return snprintf(out,n,"desk=idle");
    const char *tag=r.state==nx_desk::Pinned || retained?"retained":
        !pending ? (!ready?"blocked":r.state==nx_desk::Absent?"checked":"stopped") :
        r.state==nx_desk::Absent?"preparing":r.state==nx_desk::Publishing?"publishing":
        r.state!=nx_desk::Showing || rejected?"closing":r.images?"presenting":"waiting";
    const int k=snprintf(out,n,
        "desk=%s gen=%u state=%u lanes=%u width=%u height=%u hz=%u frames=%u client=%u checks=%u "
        "offers=%u latched=%u images=%u blanks=%u rejects=%u fault=%u detached=%u reason=%u khz=%u",
        tag,gen,r.state,r.lanes,r.width,r.height,r.hz,r.frames,r.client,r.checks,
        r.offers,r.shown,r.images,r.blanks,r.rejects,unsigned(rejected),unsigned(r.detached),reason,r.khz);
    if (k<=0 || size_t(k)>=n) {out[0]=0;return 0;}
    return k;
}
extern "C" int nx_scan_text(char *out,size_t n) {
    using namespace nx_usb::powered;
    if (!out || !n) return 0;
    if (!take()) return snprintf(out,n,"plane=busy");
    const auto pending=displayBusy;
    const auto snapshot=displayHistory;
    drop();
    if (pending) return snprintf(out,n,"plane=running gen=%u",pending);
    if (!snapshot.scan) return snprintf(out,n,"plane=idle");
    const auto &d=snapshot.result;
    const auto &r=snapshot.plane;
    const char *tag=d.dirty || r.retained ? "retained" : !snapshot.ready ? "blocked" :
                    r.phase==nx_dpu::Report::Idle ? "checked" :
                    r.phase==nx_dpu::Report::Done && r.released && !r.active ? "scanned" : "blocked";
    const int k=snprintf(out,n,
        "plane=%s gen=%u input=%u phase=%u mdp=%08x provider=%08x internal=%08x mux=%08x "
        "reg=%08x value=%08x pages=%u stores=%u first=%u last=%u frames=%u ticks=%u active=%u released=%u retained=%u",
        tag,d.generation,d.input,unsigned(r.phase),r.info.revision,r.info.provider,r.info.internal,r.info.mux,
        r.reg,r.value,r.mapped,r.stores,r.first,r.last,r.frames,r.ticks,unsigned(r.active),unsigned(r.released),unsigned(r.retained));
    if (k<=0 || size_t(k)>=n) {out[0]=0;return 0;}
    return k;
}
extern "C" int nx_chart_text(char *out,size_t n) {
    using namespace nx_usb::powered;
    if (!out || !n) return 0;
    if (!take()) return snprintf(out,n,"chart=busy");
    const auto pending=displayBusy;
    const auto snapshot=displayHistory;
    drop();
    if (pending) return snprintf(out,n,"chart=running gen=%u",pending);
    const auto &d=snapshot.result;
    const auto &v=d.video;
    if (!d.generation || !v.stage) return snprintf(out,n,"chart=idle");
    const char *outcome=d.dirty?"retained":snapshot.ready && v.stage==nx_dp_aux::Video::Stopped?
                        (snapshot.desktop?"desktop":snapshot.scan?"scanout":"sent"):"blocked";
    const int k=snprintf(out,n,
        "chart=%s gen=%u input=%u stage=%u width=%u height=%u hz=%u frames=%u ticks=%u "
        "ready=%08x events=%08x idle=%u restored=%u",
        outcome,d.generation,d.input,unsigned(v.stage),d.link.width,d.link.height,d.link.hz,v.frames,v.ticks,
        v.ready,v.flags,unsigned(v.idle),unsigned(v.restored));
    if (k<=0 || size_t(k)>=n) {out[0]=0;return 0;}
    return k;
}
extern "C" int nx_rbr_submit(unsigned gen) {return nxHostQueue(gen,true,false,6);}
extern "C" int nx_rbr_text(char *out,size_t n) {
    using namespace nx_usb::powered;
    if (!out || !n) return 0;
    if (!take()) return snprintf(out,n,"rbr=busy");
    const auto pending=displayBusy;
    const auto snapshot=displayHistory;
    drop();
    if (pending) return snprintf(out,n,"rbr=running gen=%u",pending);
    const auto &d=snapshot.result;
    const auto &l=d.link;
    const auto &t=d.tx;
    if (!d.generation || !l.stage) return snprintf(out,n,"rbr=idle");
    const char *outcome=d.dirty?"retained":snapshot.ready && l.stage==nx_dp_aux::LinkResult::Done?"trained":"blocked";
    const int k=snprintf(out,n,
        "rbr=%s gen=%u input=%u stage=%u phase=%u failed=%u khz=%u width=%u height=%u hz=%u "
        "pll=%08x common=%08x phy=%08x main=%08x tps=%u swing=%u pre=%u cr=%u eq=%u status=%06x "
        "stable=%u sent=%u sink_idle=%u source_idle=%u branches=%u tx_lanes=%u",
        outcome,d.generation,d.input,unsigned(l.stage),unsigned(t.phase),unsigned(t.failed),
        l.khz,l.width,l.height,l.hz,t.ready,t.common,t.phy,t.main,l.pattern,l.swing,l.pre,l.cr,l.eq,
        l.state,unsigned(l.stable),l.sent,unsigned(l.receiverRestored),unsigned(l.sourceRestored),t.switches,l.lanes);
    if (k<=0 || size_t(k)>=n) {out[0]=0;return 0;}
    return k;
}
extern "C" int nx_aux_text(char *out,size_t n) {
    using namespace nx_usb::powered;
    if (!out || !n) return 0;
    if (!take()) return snprintf(out,n,"aux=busy");
    const auto pending=displayBusy;
    const auto r=displayHistory;
    drop();
    if (pending) return snprintf(out,n,"aux=running gen=%u",pending);
    const auto &d=r.result;
    if (!d.generation) return snprintf(out,n,"aux=idle");
    const auto &s=d.sink;
    const char *label=d.dirty ? "retained" : !r.ready ? "blocked" :
                      d.stage==nx_dp_aux::Report::Qualified ? "checked":
                      r.desktop && r.plane.phase==nx_dpu::Report::Done ? "desktop":
                      r.scan && r.plane.phase==nx_dpu::Report::Done ? "scanout":
                      d.video.stage==nx_dp_aux::Video::Stopped ? "pattern":
                      d.link.stage==nx_dp_aux::LinkResult::Done ? "trained":"read";
    const int size=snprintf(out,n,
        "aux=%s gen=%u input=%u step=%s stage=%u rail=%d page=%03x reg=%08x value=%08x "
        "cold=%u parked=%u reverse=%u hw=%08x writes=%u restored=%u frames=%u ok=%u defer=%u stat=%08x "
        "err=%u edid=%u lanes=%u rate=%u modes=%u width=%u height=%u hz=%u converter=%u",
        label,d.generation,d.input,r.step?r.step:"none",unsigned(d.stage),r.rail,r.page,d.reg,d.value,
        unsigned(d.before.cold),unsigned(d.before.parked),d.before.direction,d.before.version,d.writes,
        unsigned(d.restored),s.frames,s.returned,s.deferred,s.status,unsigned(s.error),s.edid,s.lanes,
        s.rate,s.modes,s.width,s.height,s.hz,unsigned(s.converter));
    if (size<=0 || size_t(size)>=n) {out[0]=0;return 0;}
    return size;
}
extern "C" int nx_host_rails_text(char *out,size_t n) {
    using namespace nx_usb::powered;
    if (!out || !n) return 0;
    if (!take()) return snprintf(out,n,"supplies=busy");
    const auto sample=railHistory;
    const auto current=__atomic_load_n(&state,__ATOMIC_ACQUIRE);
    drop();
    if (current==Queued || current==Running) return snprintf(out,n,"supplies=busy");
    if (!sample.generation) return snprintf(out,n,"supplies=none");
    const auto &r=sample.values;
    int size=snprintf(out,n,"supplies=cached gen=%u input=%u rail=%d page=%03x verified_step=%u",
                      sample.generation,sample.input,r.state,r.page,unsigned(r.verifiedStep));
    const char *const names[]={"s6g","l15b","l1e","l3e","l5b","l3f"};
    static_assert(sizeof names/sizeof names[0]==nx_usb::hostrails::ComboCount);
    for (unsigned i=0;i<nx_usb::hostrails::ComboCount;++i) {
        if (size<=0 || size_t(size)>=n) { out[0]=0; return 0; }
        const auto &v=r.rail[i];
        const int add=snprintf(out+size,n-size_t(size)," %s=%04x/%08x/%02x/%u/%u",
            names[i],v.kind,v.status,v.enable,v.requested,v.applied);
        if (add<=0 || size_t(add)>=n-size_t(size)) { out[0]=0; return 0; }
        size+=add;
    }
    return size;
}
extern "C" int nx_host_audit_submit(unsigned gen) { return nxHostQueue(gen,true); }
extern "C" int nx_host_audit_text(char *out,size_t n) {
    using namespace nx_usb::powered;
    if (!out || !n) return 0;
    if (!take()) return snprintf(out,n,"audit=busy");
    const unsigned active=auditing;
    const auto r=auditHistory;
    const bool pass=auditPassed;
    drop();
    if (active) return snprintf(out,n,"audit=running gen=%u",active);
    if (!r.generation) return snprintf(out,n,"audit=idle");
    return snprintf(out,n,"audit=%s gen=%u input=%u step=%s rail=%d page=%03x phy=%u err=%u "
        "reg=%08x value=%08x writes=%u dma=%d%s%s",r.qualified?(r.cold?"cold":"pipe"):r.dedicated?"dpair":r.checked?"checked":r.observed?"observed":pass?"pass":"blocked",r.generation,r.pair,
        r.step,r.rails,r.page,r.phy,r.error,r.reg,r.last,r.writes,r.dma,
        r.display?" display=":r.otg?" otg=":"",r.display?r.display:r.otg?r.otg:"");
}

// A lock-free sample for the existing two-second boot log only. Never
// schedule work, take the worker lock or touch a live controller from it.
extern "C" unsigned nx_host_worker_state(void) {
    using namespace nx_usb::powered;
    static_assert(Idle==0 && Queued==1 && Running==2 && Retryable==3 && Stopped==4 && Enumerated==5 && Retained==6);
    return __atomic_load_n(&state,__ATOMIC_ACQUIRE);
}

extern "C" int nx_host_text(char *out,size_t n) {
    using namespace nx_usb::powered;
    if (!out || !n) return 0;
    if (!take()) return snprintf(out,n,"host=busy");
    if (auditing || pcBusy) { drop(); return snprintf(out,n,"host=busy"); }
    const unsigned s=__atomic_load_n(&state,__ATOMIC_ACQUIRE);
    const bool pending=s==Queued || s==Running;
    const auto r=pending ? Summary{}:history;
    const auto gen=requested;
    drop();
    const char *label=s==Idle?"idle":pending?"running":s==Retryable?"retry":s==Stopped?"stopped":
                      s==Enumerated?(r.directKbps?"direct":"hub"):"retained";
    // Keep the original host ABI and its format string for all other modes.
    const int size=snprintf(out,n,r.directKbps ?
        "host=%s gen=%u step=%s input=%u rail=%d page=%03x dma=%d pinned=%u "
        "phy=%u err=%u reg=%08x value=%08x writes=%u repeater=%d xhc=%u result=%u "
        "completions=%u halted=%u kbps=%u config=%u" :
        "host=%s gen=%u step=%s input=%u rail=%d page=%03x dma=%d pinned=%u "
        "phy=%u err=%u reg=%08x value=%08x writes=%u repeater=%d xhc=%u result=%u "
        "completions=%u halted=%u mbps=%u config=%u",label,gen,r.step?r.step:"none",
        r.pair,r.rails,r.page,r.dma,unsigned(r.pinned),r.phy,r.error,r.reg,r.last,
        r.writes,r.repeater,r.hstep,r.result,r.commands,unsigned(r.halted),
        r.directKbps?r.directKbps:r.mbps,r.config);
    if (size<0 || size_t(size)>=n) return size;
    int at=size;
    if (r.hid) {
        const int extra=snprintf(out+at,n-size_t(at)," hid=1 inputs=%u input_err=%u unresolved=%u "
                                 "kbd_reports=%u mouse_reports=%u",r.inputs,r.inputError,unsigned(r.unresolved),
                                 r.keyboardReports,r.mouseReports);
        if (extra<0 || !r.super || size_t(at+extra)>=n) return extra<0 ? extra : at+extra;
        at+=extra;
        const int paired=snprintf(out+at,n-size_t(at)," ss_mbps=%u",r.companionMbps);
        if (paired<0) return paired;
        at+=paired;
    }
    if (r.marker && size_t(at)<n) {
        const auto &m=r.read;
        const auto &t=m.scsi;
        const auto &p=t.proof;
        const auto verified=s==Enumerated && m.done() && r.halted && !r.unresolved &&
                            (!r.cold || r.isolated);
        const int detail=snprintf(out+at,n-size_t(at),
            " media=%u port=%u downstream=%u cc=%u bot=%u tags=%u replies=%u "
            "file=%u reads=%u matched=%u verified=%u unresolved=%u",
            unsigned(m.stage),m.port,m.mbps,m.code,unsigned(t.stage),t.commands,t.answers,
            unsigned(p.stage),p.transfers,p.matched,unsigned(verified),unsigned(r.unresolved));
        if (detail<0) return detail;
        at+=detail;
    }
    if (!r.cold || size_t(at)>=n) return at;
    const int wrote=snprintf(out+at,n-size_t(at)," cold=1 qmp=%u isolated=%u",r.qmpResult,unsigned(r.isolated));
    return wrote<0?wrote:at+wrote;
}
