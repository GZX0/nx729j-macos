// SPDX-License-Identifier: BSD-2-Clause-Patent
// One explicit, generation-bound, renewable USB2 input session. No I/O.
// The original generation identifies the allocated xHC rings and devices.
// It is never used to refresh the age of a connector or supply reading.
#pragma once
#include "NxDisplayUsb.h"
#include "NxOtgSense.h"

namespace nx_hid_watch {
using Port=nx_ucsi::View;
using Input=nx_battery::UsbInput::View;
using Battery=nx_battery::Reading;
using Alt=nx_alt::Sample;
using Pan=nx_alt::Subscription;
enum Mode : unsigned { Dock=1, Source, Quiet, Screen, Companion, Desktop, DesktopHid, Peripheral };
constexpr bool isDisplay(unsigned mode) {return mode==Desktop || mode==DesktopHid;}
// 27867a2, USB-A on the PC, phone as UFP and sink. No PD contract.
// Neither the C-to-C monitor nor a charging-only port was qualified here.
// The PMIC, orientation and the controller role still need separate proof.
constexpr uint32_t computerWord=0x202a0000u;
inline bool computer(const Alt &a,const Pan::View &pan,const Port &p,uint64_t now) {
    const auto &e=p.events;
    return nx_otg::quiet(a,pan) && p.fresh(now) && p.sampled && !p.error &&
        p.version==0x110 && p.generation>=3 && p.generation!=UINT32_MAX &&
        p.status==computerWord && p.trace.cci==0x20000000u &&
        e.basic && e.enabled && e.connectors==1 && e.indications && e.indications!=UINT32_MAX &&
        e.indications==e.confirmed && e.capGen && e.capGen<=e.lastGen && e.lastGen<p.generation &&
        (e.lastStatus&0xffff8000u)==computerWord &&
        p.contract.generation==p.generation && !p.contract.rdo && !p.contract.bc;
}
enum Phase : unsigned { Off, Armed, Live, PortWait, InputWait, Closed, Lost };
enum Reason : unsigned { Ok, Cancel, Aged, Link, Event, Supply, Change, Pair, Clock, Idle, Host, Heat, Sensor };
enum Action : unsigned { Nothing, GetPort, GetInput, Refresh };

// USB worker only, never under the SMMU, SPMI or battery locks. A
// sampling failure stops polling for input but leaves ownership intact
// for release reports, deconfiguration, slot removal and controller halt.
struct Thermal {
    uint64_t sampled=0;
    bool valid=false;
    Reason reason=Ok;
    template<class ClockFn,class Read>
    Reason check(ClockFn clock,Read read) {
        if (reason!=Ok) return reason;
        const uint64_t start=clock();
        if (valid) {
            if (start<sampled || start-sampled>=1500) return reason=Sensor;
            if (start-sampled<1000) return Ok;
        }
        const int rc=read();
        const uint64_t end=clock();
        if (rc>0) return reason=Heat;
        if (rc<0 || end<start || end-start>=100) return reason=Sensor;
        sampled=start;
        valid=true;
        return Ok;
    }
};

struct Watch {
    uint32_t root=0, first=0, rounds=0;
    unsigned attached=0, keys=0, mouse=0;
    unsigned mode=0;
    Phase phase=Off;
    Reason reason=Ok;
    bool ending=false, paired=false;
    uint64_t since=0, worker=0, client=0, last=0, displayProof=0;
    Port port{};
    Input input{};
    Alt alt{};
    uint32_t notices=0;
    // Preserve the acquisition PAN. A live Attention can neither refresh
    // its timestamp nor manufacture the supply readings used for a start.
    Alt pulse{};
    uint64_t pulseAt=0;
    bool awaitingAck=false;
    static constexpr uint64_t irqMs=60;
    // Expiry for the two independent heartbeats. Service polls every
    // 250 ms when quiet, the HID client checks on every transfer.
    static constexpr uint64_t beat=850, clientBeat=500, armMs=1600;
    bool running() const { return phase==Live || phase==PortWait || phase==InputWait; }
    const char *name() const {
        switch(phase) {
            case Armed: return "armed";
            case Live: return "live";
            case PortWait: return "port";
            case InputWait: return "input";
            case Closed: return "closed";
            case Lost: return "lost";
            default: return "off";
        }
    }
    bool lose(Reason why) {
        if (running() || phase==Armed) { phase=Lost; reason=why; }
        return false;
    }
    bool sameEvents(const Port &p) const {
        const auto &a=port.events;
        const auto &b=p.events;
        return b.basic && b.enabled && b.connectors==1 && b.capGen && b.capGen==a.capGen &&
               b.indications==b.confirmed && b.indications==a.indications &&
               b.confirmed!=UINT32_MAX && b.lastGen==a.lastGen && b.lastStatus==a.lastStatus;
    }
    const Alt &observed() const {return pulse.events?pulse:alt;}
    // IRQ can be asserted and cleared on an uninterrupted HPD high.
    // No ordinary repeats, missing serials or mux/power changes qualify.
    // A second edge may only close the same already acknowledged pulse.
    bool attention(const Alt &a,const Pan::View &pan,uint64_t now) {
        if (!isDisplay(mode) || !running() || !displayProof) return true;
        const auto &old=observed();
        if (a.events!=old.events) {
            if (ending || now<displayProof || now-displayProof>=2200 ||
                !a.irqChain || !a.irqSince || a.irqSince!=(old.irqChain?old.irqSince:old.received) ||
                a.problem!=Alt::None || !a.listening || a.received<=old.received ||
                a.received<displayProof || now<a.received || now-a.received>=irqMs ||
                !old.events || old.events>=UINT32_MAX-1 || a.events!=old.events+1 ||
                a.events!=pan.notices || pan.state!=Pan::Listening || pan.error ||
                a.svid!=0xff01 || a.svid!=old.svid || a.mux!=old.mux || a.pin!=old.pin ||
                !((a.mux==2 && a.pin==3) || (a.mux==3 && a.pin==4)) ||
                a.orientation!=old.orientation || a.orientation>1 || old.hpd!=1 || a.hpd!=1 ||
                (a.irq|old.irq)!=1 || (pulseAt && (awaitingAck || !old.irq || a.irq))) return false;
            if (!pulseAt) pulseAt=a.received;
            pulse=a;
            awaitingAck=true;
        }
        if (!pulseAt) return true;
        if (now<pulseAt || now-pulseAt>=irqMs || pan.notices!=pulse.events) return false;
        if (!pan.waiting && pan.confirmed==pulse.events) awaitingAck=false;
        else if (!awaitingAck || pan.confirmed!=pulse.events-1) return false;
        return true;
    }
    bool samePan(const Alt &a,const Pan::View &pan) const {
        if (pulse.events) {
            return running() && isDisplay(mode) && displayProof && pan.state==Pan::Listening && !pan.error &&
                pan.notices==pulse.events && (awaitingAck ? pulseAt && pan.confirmed==pulse.events-1 :
                                            (!pan.waiting && pan.confirmed==pulse.events)) &&
                a.listening && a.problem==Alt::None && a.events==pulse.events && a.received==pulse.received &&
                a.irq==pulse.irq && a.irqChain && a.irqSince==pulse.irqSince &&
                a.svid==alt.svid && a.mux==alt.mux && a.pin==alt.pin &&
                a.orientation==alt.orientation && a.hpd==1;
        }
        return pan.state==Pan::Listening && !pan.error && !pan.waiting &&
               pan.notices==notices && pan.confirmed==notices && notices!=UINT32_MAX &&
               a.listening && a.events==alt.events && a.received==alt.received &&
               a.problem==Alt::None && (mode==Desktop ?
                   a.irq==alt.irq && a.irqChain==alt.irqChain && a.irqSince==alt.irqSince :
                   !a.irq && !a.irqChain && !a.irqSince) &&
               a.svid==alt.svid && a.mux==alt.mux && a.pin==alt.pin &&
               a.orientation==alt.orientation && a.hpd==alt.hpd;
    }
    bool usbMux() const { return mode==Dock && notices && alt.mux==1; }
    bool route(const Alt &a,const Pan::View &pan,const Port &p,uint64_t now) const {
        if (!p.fresh(now) || !p.sampled || !p.generation || p.generation==UINT32_MAX ||
            p.error || p.version!=port.version || p.status!=port.status ||
            p.trace.cci!=0x20000000 || !sameEvents(p) || !samePan(a,pan) ||
            p.contract.generation!=p.generation || p.contract.rdo!=port.contract.rdo ||
            p.contract.bc!=port.contract.bc || p.contract.bc>3) return false;
        switch(mode) {
            case Peripheral: return !paired && computer(a,pan,p,now);
            case Source: return nx_otg::settled(p,now) && nx_otg::quiet(a,pan);
            case Dock:
                if (usbMux()) {
                    if (a.recent(now)) return nx_pipe::port(a,pan,p,now);
                    // Never start or reassign a PHY on a historical PAN.
                    // An established companion only renews its USB-only
                    // contract. The board also keeps checking the actual
                    // QMP mode, direction, lock and both xHC ports.
                    return paired && running() && rounds && root && root<port.generation &&
                           since<=now && alt.fresh(since) && alt.received<p.sampled &&
                           !a.svid && !a.pin && !a.hpd && a.orientation<2 &&
                           nx_pipe::dockState(pan,p,now);
                }
                return nx_qmp::idlePoweredUsb2(a,pan,p,now) &&
                       (!paired || (!pan.notices && nx_pipe::port(a,pan,p,now)));
            case Quiet: return nx_display_usb::quietData(a,pan,p,now);
            case DesktopHid:
            case Desktop:
                // An existing SST stream must also prove DPCD link health.
                // A connector GET alone can neither recreate nor extend
                // receiver state. Only an IRQ on the original allocation
                // can request immediate DPCD revalidation while running.
                if (running() && (now<(displayProof?displayProof:since) ||
                    now-(displayProof?displayProof:since)>=2200)) return false;
                if (!pulse.events && a.recent(now)) return nx_display_usb::assigned(a,pan,p,now,mode==Desktop);
                return running() && displayProof && !paired && root &&
                       (pulse.events ? root<=port.generation : rounds && root<port.generation) &&
                       since<=now && alt.fresh(since) && alt.hpd==1 && alt.svid==0xff01 &&
                       alt.orientation<2 && ((alt.mux==2 && alt.pin==3) || (alt.mux==3 && alt.pin==4)) &&
                       p.status==nx_display_usb::partner && p.sampled>alt.received && p.version==0x110 &&
                       p.events.capGen<=p.events.lastGen && p.events.lastGen<p.generation &&
                       (p.events.lastStatus&0xffff8000u)==p.status &&
                       !(p.contract.rdo&0x80000000u) && (p.contract.rdo&0x70000000u) && (p.contract.rdo&(1u<<25));
            case Screen:
                if (a.recent(now)) return nx_display_usb::assigned(a,pan,p,now);
                // PAN is edge-triggered. Its absence after 30 s must
                // neither renew a DP grant nor tear down an unrelated
                // UTMI transfer. Only keep an already running D+/D-
                // client with a renewed, independent USB contract. The
                // last 4 s pair can straddle the PAN expiry. samePan()
                // and sameEvents() still revoke even an identical edge.
                return running() && !paired && rounds && root && root<port.generation &&
                       since<=now && alt.fresh(since) &&
                       nx_display_usb::dataPartner(a,pan,p,now);
            default: return false;
        }
    }
    bool battery(const Battery &b,uint64_t now) const {
        // A normal six-GET refresh retains the previous coherent value.
        // A withdrawal, discontinuity or partial first round does not.
        return ((b.phase>=2 && b.phase<=6) || b.phase==10 || b.phase==11) &&
            b.publishable() && b.sampledMs && b.completedMs>=b.sampledMs &&
            now>=b.completedMs && now-b.sampledMs<Battery::maxAgeMs &&
            now-b.completedMs<8000 && b.deciC>=50 && b.deciC<=420 && b.percent>=20 &&
            (mode==Source ? b.usb==0 && b.status==2 && b.ua<=0 : b.usb==1);
    }
    bool measured(const Port &p,const Input &i,const Battery &b,uint64_t now) const {
        return i.generation && i.generation!=UINT32_MAX && i.fresh(now) && !i.error &&
            b.phase==6 && battery(b,now) && p.sampled>=b.completedMs &&
            p.sampled-b.completedMs<5000 && i.sampled>p.sampled &&
            i.uv>=4750000 && i.uv<=5250000 && i.ua>=0 && i.ua<INT32_MAX &&
            (mode!=Source || nx_otg::inspect(p,i,b,now)==nx_otg::Observation::Near5V);
    }
    bool arm(uint32_t gen,const Port &p,const Input &i,const Battery &b,
             const Alt &a,const Pan::View &pan,uint64_t now,bool desktop=false,bool desktopInput=false,
             bool peripheral=false) {
        if ((desktopInput && !desktop) || (peripheral && desktop)) return false;
        if (running() || phase==Closed || phase==Lost || (phase==Armed && now>=since && now-since<armMs) ||
            gen<2 || gen!=p.generation || !p.fresh(now) || now-p.sampled>=armMs) return false;
        Watch next{};
        next.mode=peripheral ? Peripheral : desktop ? (desktopInput?DesktopHid:Desktop) : p.status==nx_otg::sourceWord ? Source :
            nx_display_usb::quietData(a,pan,p,now) ? Quiet :
            nx_display_usb::assigned(a,pan,p,now) ? Screen : Dock;
        next.port=p; next.input=i; next.alt=a; next.notices=pan.notices;
        if (!next.route(a,pan,p,now) || !next.measured(p,i,b,now)) return false;
        next.phase=Armed; next.root=gen; next.first=i.generation;
        next.since=next.last=now;
        *this=next;
        return true;
    }
    bool begin(uint32_t gen,uint32_t pair,unsigned which,const Port &p,const Input &i,
               const Battery &b,const Alt &a,const Pan::View &pan,uint64_t now) {
        // Both halves of a plain powered dock share one consent. A
        // companion client must obey the stricter SS checks on *each*
        // renewal. It cannot renew an alternate-mode PHY assignment.
        const bool both=which==Companion && mode==Dock && (!notices || usbMux());
        if (phase!=Armed || gen!=root || pair!=first || (which!=mode && !both) ||
            (usbMux() && !both)) return false;
        paired=both;
        if (now<since || now-since>=armMs || now<port.sampled || now-port.sampled>=2400 ||
            !route(a,pan,p,now) || !measured(p,i,b,now) || p.generation!=root ||
            i.generation!=first || i.sampled!=input.sampled || port.sampled!=p.sampled ||
            i.uv!=input.uv || i.ua!=input.ua) return lose(Change);
        phase=Live;
        last=client=worker=now;
        return true;
    }
    // A GET in flight never extends the preceding completed pair. A
    // battery round can make the worker's USBIN slot temporarily offline,
    // but only the original independently timed reading can bridge it.
    bool check(const Port &p,const Input &i,const Battery &b,const Alt &a,
               const Pan::View &pan,uint64_t now,bool peer) {
        if (!running()) return false;
        if (!peer) return lose(Link);
        if (now<last || now-client>=clientBeat || now-worker>=beat) return lose(Clock);
        last=now;
        if (!port.fresh(now) || !input.fresh(now)) return lose(Aged);
        if (!battery(b,now) || i.voltageFault) return lose(Supply);
        if (!sameEvents(p) || !attention(a,pan,now) || !samePan(a,pan)) return lose(Event);
        if (!route(a,pan,port,now) || p.error || i.error || p.phase==Port::Expired ||
            i.phase==Input::Expired || i.phase==Input::Failed) return lose(Change);
        if (phase==PortWait && (p.generation==port.generation+1 || p.generation==port.generation) &&
            p.phase==Port::Running)
            return i.generation==input.generation || lose(Pair);
        const bool same=p.generation==port.generation;
        if (!route(a,pan,p,now) || (same ? p.sampled!=port.sampled || phase==InputWait :
            phase==Live || p.generation!=port.generation+1 || p.sampled<=input.sampled)) return lose(Change);
        if (i.generation==input.generation)
            return (i.phase==Input::Offline || i.phase==Input::Idle ||
                (i.phase==Input::Ready && i.sampled==input.sampled && i.uv==input.uv && i.ua==input.ua)) || lose(Pair);
        if (phase!=InputWait || i.generation!=input.generation+1) return lose(Pair);
        return i.phase==Input::Running || measured(p,i,b,now) || lose(Supply);
    }
    Action step(const Port &p,const Input &i,const Battery &b,const Alt &a,const Pan::View &pan,
                uint64_t now,bool peer,bool idle) {
        if (!check(p,i,b,a,pan,now,peer)) return Nothing;
        worker=now;
        if (ending || pulseAt || !idle || b.phase!=6) return Nothing;
        const auto age=now-b.completedMs;
        if (phase==InputWait) {
            if (i.generation!=input.generation+1 || !measured(p,i,b,now)) {
                lose(Pair);
                return Nothing;
            }
            port=p; input=i; ++rounds;
            phase=Live;
        }
        if (phase==PortWait) {
            if (p.generation!=port.generation+1 || age>=5700) { lose(Pair); return Nothing; }
            if (now==p.sampled) return Nothing;
            phase=InputWait;
            return GetInput;
        }
        // Advance the next six-GET round only while an input device is
        // online. This leaves the original four-second wire budgets and
        // all unnumbered GET exclusions intact. Never start two at once.
        if (age>=4700) return Refresh;
        const auto elapsed=now-port.sampled;
        if (elapsed>=1700 || (age>=3900 && elapsed>=750)) {
            phase=PortWait;
            return GetPort;
        }
        return Nothing;
    }
};
} // namespace nx_hid_watch
