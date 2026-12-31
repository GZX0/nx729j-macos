// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J HyperOS 4, DTBO 14 / fragment 61 and msm_drm.ko:
// dp_altmode_notify -> dp_aux_configure_aux_switch -> dp_switch_event.
// The active-low enable belongs to the phone's SBU/AUX switch. This
// controls neither VBUS nor the USB3/DP QMP lane crossbar.
#pragma once
#include "NxAltNotify.h"
#include "NxUcsi.h"

namespace nx_dp_switch {
enum class Path : uint8_t { Unknown, Isolated, Normal, Reverse };
constexpr Path decode(bool validEnable, unsigned en, bool validMode, unsigned mode) {
    if (!validEnable || en>1) return Path::Unknown;
    if (en) return Path::Isolated;
    if (!validMode || mode>1) return Path::Unknown;
    return mode ? Path::Reverse : Path::Normal;
}
constexpr const char *name(Path p) {
    return p==Path::Normal ? "normal" : p==Path::Reverse ? "reverse" :
           p==Path::Isolated ? "isolated" : "unknown";
}
constexpr bool gpio(uint32_t cfg, bool output) {
    constexpr unsigned ownership = 3u << 11, strong = 1u << 13;
    if ((cfg & ownership) && (cfg & ownership) != ownership) return false;
    if ((cfg & strong) && (cfg & 3) != 3) return false;
    return (cfg & ~(ownership | strong | 0x1c3u)) == (output ? 0x200u : 0u);
}

// Both orientations of the same powered dock on NX729J, with GPIO11
// still in its inherited input configuration (pull-down, function 0).
// A high level tracked CC2. A low level alone can also mean no cable.
// Compare only with a separate attachment, never infer a role here.
template<class Read>
inline int orientation(Read read) {
    if (read(0)!=1u) return -1;
    const uint32_t first=read(4);
    if ((first&~3u) || read(0)!=1u || read(4)!=first || read(0)!=1u) return -1;
    return int(first&1u);
}

// fbbecf0: all three pads start in function 0, pull-down, OE clear.
// SM8550 TLMM IO bit 0 samples the pin, bit 1 retains the output latch
// even when OE is clear. Never interpret the latter as the wiring state.
// Require two matching samples including the inactive latch. Only the
// input levels may be published or used to pre-load an isolated switch.
struct InputPads {
    enum Result { Stable, Changed, Invalid, Busy };
    uint32_t io[3]{};
    static constexpr unsigned pin(unsigned i) { return i ? 89+i : 11; }
    unsigned level(unsigned i) const { return io[i]&1; }
    template<class Read, class Allowed>
    Result sample(Read read, Allowed allowed) {
        *this={};
        uint32_t raw[3]{};
        for (unsigned j=0; j<6; ++j) {
            const unsigned i=j<3 ? j : 5-j;
            if (!allowed()) return Busy;
            const auto cfg=read(pin(i),0);
            if (cfg!=1) return cfg==UINT32_MAX ? Invalid : Changed;
            if (!allowed()) return Busy;
            const auto word=read(pin(i),4);
            if (word&~3u) return Invalid;
            if (!allowed()) return Busy;
            const auto end=read(pin(i),0);
            if (end==UINT32_MAX) return Invalid;
            if (end!=cfg || (j>=3 && raw[i]!=word)) return Changed;
            raw[i]=word;
        }
        if (!allowed()) return Busy;
        for (unsigned i=0;i<3;++i) io[i]=raw[i];
        return Stable;
    }
};

// Only a matching, acknowledged Alt Mode notification and a *later*
// complete connector query may nominate a new route. This never
// acquires pins or supplies. HPD low keeps the mux but disallows AUX I/O.
struct Target {
    Path path = Path::Unknown;
    const char *reason = "offline";
    uint32_t event = 0, generation = 0;
    uint8_t lanes = 0;
    bool hpd = false, irq = false;
    // Only the dedicated DPTX0 owner can service an acknowledged high
    // HPD attention. Ordinary routes never acquire this permission.
    bool service = false;
    bool routed() const { return path==Path::Normal || path==Path::Reverse; }
    static Target select(const nx_alt::Sample &a, const nx_alt::Subscription::View &pan,
                         const nx_ucsi::View &port, bool pending, uint64_t now) {
        using Pan = nx_alt::Subscription;
        if (!a.fresh(now)) return {Path::Unknown,a.state(now)};
        if (pan.state!=Pan::Listening || pan.waiting || pan.error!=Pan::None ||
            !pan.notices || pan.notices!=pan.confirmed) return {Path::Unknown,"ack"};
        if (!a.mux || a.mux==1 || a.mux==4) return {Path::Isolated,"no-dp",a.events};
        if (a.svid!=0xff01 || a.orientation>1 || a.irq>1 || a.hpd>1 || (a.irq && !a.hpd) ||
            !((a.mux==2 && (a.pin==3 || a.pin==5)) || (a.mux==3 && (a.pin==4 || a.pin==6))))
            return {Path::Unknown,"assignment"};
        if (pending || !port.fresh(now) || !port.generation || port.error || !a.confirmedBy(port.sampled,now) ||
            (port.version!=0x110 && port.version!=0x120)) return {Path::Unknown,"ucsi"};
        // UCSI 1.x GET_CONNECTOR_STATUS. An Alt Mode only adapter need
        // not also advertise a USB peripheral. A powered hub may be a
        // power source and a data UFP, so don't require a power direction.
        const uint32_t s=port.status;
        const unsigned peer=s>>29;
        if (!nx_ucsi::View::stableForRouting(s) || !(s & (1u<<22)) ||
            ((s>>16)&7u)!=3 || (peer!=2 && peer!=4)) return {Path::Unknown,"partner"};
        return {a.orientation ? Path::Reverse : Path::Normal,a.hpd ? "hpd" : "hpd-low",
                a.events,port.generation,uint8_t(a.mux==2 ? 4 : 2),bool(a.hpd),bool(a.irq)};
    }
};

// Single worker, exclusive board lease. No code changes a pin mux,
// pull or ownership bit. Bus provides read-only pin 11 and
// outputs 90 (EN_N) and 91 (MODE). It must serialize with sleep and teardown,
// and enforce a write barrier before a readback. Never write GPIO11.
struct Switch {
    enum Result : uint8_t { Ready, Disconnected, Unavailable, Contended, Stale, Failed, Prepared };
    Path applied = Path::Unknown;
    bool fault = false;
    bool acquired = false;
    uint32_t config[2]{};
    // Optional first use for the phone's inherited *inputs*. An existing
    // output lease is insufficient. ownsIsolation() must separately hold
    // exclusive board authority for both direction changes, stable switch
    // power, no other pad users and idle lanes with no AUX packets. Never
    // call from the read-only diagnostic. A low EN_N could be a firmware
    // connection or external drive. Do not disturb it, even with a lease.
    template<class Bus, class Current>
    Result prepareInputs(Bus &bus, const Target &target, Current current) {
        if (fault) return Failed;
        if (acquired) return Contended;
        if (!target.routed() || !target.event || !target.generation || !target.hpd ||
            (target.irq && !target.service) || (target.service && target.lanes!=4) ||
            (target.lanes!=2 && target.lanes!=4) || !current(target)) return Stale;
        auto permitted=[&]() { return bus.owned() && bus.ownsIsolation() && current(target); };
        InputPads pads{};
        if (pads.sample([&](unsigned pin,unsigned off){ return bus.read(pin,off); },permitted)
                !=InputPads::Stable) return Unavailable;
        if (pads.level(0)!=unsigned(target.path==Path::Reverse)) return Stale;
        if (!pads.level(1)) return Contended;
        uint32_t cfg[3]={1,1,1};
        auto same=[&]() {
            for (unsigned i=0;i<3;++i) {
                const unsigned pin=InputPads::pin(i);
                if (!permitted() || bus.read(pin,0)!=cfg[i] ||
                    !permitted() || bus.read(pin,4)!=pads.io[i] ||
                    !permitted() || bus.read(pin,0)!=cfg[i]) return false;
            }
            return permitted();
        };
        if (!same()) return Stale;
        // Linux msm_gpio_direction_output: pre-load bit 1, then OE bit 9.
        // Retain each observed level, EN_N high before touching MODE. An
        // ambiguous write leaves the lease pinned with no further writes.
        for (unsigned i=1;i<=2;++i) {
            const unsigned pin=InputPads::pin(i);
            const uint32_t desired=pads.level(i)*3u;
            if (pads.io[i]!=desired) {
                pads.io[i]=desired;
                if (!permitted() || !bus.write(pin,4,desired) || !same()) { fault=true; return Failed; }
            }
            cfg[i]|=1u<<9;
            if (!permitted() || !bus.write(pin,0,cfg[i]) || !same()) { fault=true; return Failed; }
            config[i-1]=cfg[i];
        }
        acquired=true;
        applied=Path::Isolated;
        return Prepared;
    }
    template<class Bus, class Current>
    Result set(Bus &bus, const Target &target, Current current) {
        if (fault) return Failed;
        const bool connect=target.routed();
        if (!acquired && !connect) return Unavailable;
        const bool stale=connect && (!target.event || !target.generation ||
            (target.lanes!=2 && target.lanes!=4) || !current(target));
        if (stale && !acquired) return Stale;
        if (!bus.owned()) return lost();
        for (unsigned i=0;i<2;++i) {
            const uint32_t cfg=bus.read(i+90,0);
            if (!gpio(cfg,true) || (acquired && cfg!=config[i])) return lost();
            config[i]=cfg;
        }
        bool lease=true;
        auto valid=[&]() {
            lease=lease && bus.owned() && bus.read(90,0)==config[0] && bus.read(91,0)==config[1];
            return lease;
        };
        auto latch=[&](unsigned pin) -> unsigned {
            if (!valid()) return 2;
            const uint32_t r=bus.read(pin,4);
            return (r&~3u) || !valid() ? 2 : ((r>>1)&1u);
        };
        bool disabling=false;
        auto drive=[&](unsigned pin,unsigned level) {
            disabling=pin==90 && level==1;
            return valid() && bus.write(pin,4,level<<1) && latch(pin)==level;
        };
        const unsigned en=latch(90), mode=latch(91);
        const Path was=decode(en<=1,en,mode<=1,mode);
        if (en>1 || mode>1 || (acquired && applied!=was)) return lost();
        // Never adopt or disconnect a switch enabled by firmware.
        if (!acquired && was!=Path::Isolated) return Contended;
        acquired=true;
        applied=was;
        auto fail=[&]() {
            // A write may have reached the latch even if the readback
            // failed. Isolate once if still our hardware. Never restore
            // a previous insertion's polarity or drive a foreign pin.
            if (!disabling && valid() && latch(90)==0) (void)drive(90,1);
            fault=true;
            applied=Path::Unknown;
            return Failed;
        };
        auto isolate=[&]() {
            if (!valid()) return false;
            const unsigned v=latch(90);
            if (v==2 || (!v && !drive(90,1))) return false;
            applied=Path::Isolated;
            return true;
        };
        auto cancel=[&]() {
            if (!isolate()) return fail();
            return Stale;
        };
        if (stale) return cancel();
        if (!connect) {
            if (!isolate()) return fail();
            acquired=false;
            return Disconnected;
        }
        const unsigned reverse=target.path==Path::Reverse;
        auto aligned=[&]() {
            if (!current(target)) return false;
            const int pin=orientation([&](unsigned offset) -> uint32_t {
                lease=lease && bus.owned();
                return lease ? bus.read(11,offset) : UINT32_MAX;
            });
            return lease && pin==int(reverse) && current(target);
        };
        if (target.path!=was) {
            if (!isolate()) return fail();
            if (!aligned()) return lease ? Stale : lost();
            if (mode!=reverse && (latch(90)!=1 || !drive(91,reverse))) return fail();
            if (!aligned()) return lease ? Stale : lost();
            if (latch(90)!=1 || latch(91)!=reverse || !drive(90,0)) return fail();
        }
        if (!aligned()) return lease ? cancel() : lost();
        if (latch(90)!=0 || latch(91)!=reverse) return fail();
        if (!aligned()) return lease ? cancel() : lost();
        applied=target.path;
        return Ready;
    }
private:
    Result lost() {
        if (!acquired) return Unavailable;
        fault=true;
        applied=Path::Unknown;
        return Failed;
    }
};
} // namespace nx_dp_switch
