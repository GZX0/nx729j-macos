// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J A17 qti_battery_charger.ko class attributes and usb_prop_map.
// One optional integer GET per explicit request. There is no arbitrary
// property argument and no notification subscription or SET operation.
#pragma once
#include "NxBatteryRead.h"

namespace nx_battery {
struct PowerSensors {
    static constexpr uint64_t budgetMs=4000;
    enum Field : unsigned { None, UsbTemp, Cycles, Pmic, Smb1, Smb2, Series, UsbPresent, UsbType };
    enum Error : unsigned { Link=1, Timeout, Protocol, Send, Unsupported };
    struct Property { unsigned op, id; };
    static constexpr Property property(unsigned field) {
        switch (field) {
            case UsbTemp:    return {0x32,10};
            case Cycles:     return {0x30,15};
            case Pmic:       return {0x30,32};
            case Smb1:       return {0x30,33};
            case Smb2:       return {0x30,34};
            case Series:     return {0x30,35};
            case UsbPresent: return {0x32,15};
            case UsbType:    return {0x32,11};
            default:         return {};
        }
    }
    static constexpr unsigned bit(unsigned field) {
        return field>=UsbTemp && field<=UsbType ? 1u<<(field-1) : 0;
    }
    struct View {
        enum Phase : unsigned { Offline, Idle, Running, Ready, Expired, Failed };
        Phase phase=Offline;
        uint32_t generation=0;
        unsigned field=0, blocked=0, error=0;
        int32_t raw=0;
        uint64_t sampled=0;
        bool fresh(uint64_t now) const {
            return phase==Ready && now>=sampled && now-sampled<budgetMs;
        }
        const char *name(uint64_t now) const {
            switch (phase) {
                case Idle: return "idle";
                case Running: return "running";
                case Ready: return fresh(now)?"ready":"expired";
                case Expired: return "expired";
                case Failed: return "failed";
                default: return "offline";
            }
        }
    } view{};

    bool running() const { return view.phase==View::Running; }
    bool start(unsigned field,uint64_t now) {
        if (!bit(field) || running() || (view.blocked&bit(field)) || view.generation==UINT32_MAX) return false;
        view={View::Running,view.generation+1,field,view.blocked};
        since=last=now;
        waiting=changed=false;
        return true;
    }
    // One late reply is enough to rule out further requests for that
    // property. Other fields, including the six mandatory GETs, have
    // disjoint opcode/ID pairs and can proceed on the live service.
    void offline() {
        if (running() && waiting) fail(Link);
        else if (view.phase!=View::Failed) view={View::Offline,view.generation,0,view.blocked};
    }
    void invalidate() {
        if (running() && waiting) changed=true;
        else if (running() || view.phase==View::Ready)
            view={View::Expired,view.generation,view.field,view.blocked};
    }
    void queuedExpired(unsigned field) {
        if (running() || !bit(field)) return;
        view={View::Expired,view.generation,field,view.blocked};
    }
    template<class Submit>
    void tick(uint64_t now,Submit submit) {
        if (!active(now) || waiting) return;
        const auto p=property(view.field);
        if (!p.op) { fail(Protocol); return; }
        const uint32_t words[]={owner,requestResponse,p.op,0,p.id,0};
        uint8_t msg[bytes];
        static_assert(sizeof words==sizeof msg,"NX729J supply GET");
        unsigned pos=0;
        for (const auto word:words)
            for (unsigned j=0;j<32;j+=8) msg[pos++]=uint8_t(word>>j);
        const int rc=submit(msg,sizeof msg);
        if (!rc) waiting=true;
        else if (rc!=-1) fail(Send); // GLINK Again has not accepted the packet
    }
    bool receive(const uint8_t *data,uint32_t n,uint64_t now) {
        if (!data || n<16 || detail::le32(data)!=owner) return false;
        const auto opcode=detail::le32(data+8), id=detail::le32(data+12);
        unsigned field=None;
        for (unsigned i=UsbTemp;i<=UsbType;++i) {
            const auto p=property(i);
            if (opcode==p.op && id==p.id) { field=i; break; }
        }
        if (!field) return false;
        if (field!=view.field || !running()) {
            view.blocked|=bit(field);
            // Expired can refer to a request that never left the queue.
            // Do not attribute a stray response to an unsent generation.
            if (view.field==field && view.phase==View::Ready) fail(Protocol);
            return true;
        }
        if (!active(now)) return true;
        if (!waiting || n!=bytes || detail::le32(data+4)!=requestResponse) { fail(Protocol); return true; }
        waiting=false;
        if (detail::le32(data+20)) { fail(Unsupported); return true; }
        const int32_t raw=int32_t(detail::le32(data+16));
        if (raw==INT32_MIN || raw==INT32_MAX ||
            ((field==Cycles || field==UsbPresent || field==UsbType) && raw<0)) {
            fail(Protocol); return true;
        }
        if (changed) { invalidate(); return true; }
        view={View::Ready,view.generation,field,view.blocked,0,raw,now};
        return true;
    }
private:
    bool waiting=false,changed=false;
    uint64_t since=0,last=0;
    void fail(Error error) {
        view={View::Failed,view.generation,view.field,view.blocked|bit(view.field),error};
        waiting=false;
    }
    bool active(uint64_t now) {
        if (!running()) return false;
        if (now<last || now-since>=budgetMs) { fail(Timeout); return false; }
        last=now;
        return true;
    }
};
// The NX729J has a fixed battery. Keep only the most recent confirmed
// counter within this charger_pd session, never across link interruptions.
// The property ID is also used by USB_PRESENT under a different opcode.
struct CycleCache {
    int value=-1;
    uint32_t accepted=0;
    void observe(const PowerSensors::View &v,uint64_t now) {
        if (v.blocked & PowerSensors::bit(PowerSensors::Cycles)) {
            value=-1;
            return;
        }
        if (v.field!=PowerSensors::Cycles || v.generation<=accepted ||
            !v.fresh(now) || v.error) return;
        accepted=v.generation;
        // Exclude error sentinels and implausible counts. Never turn
        // missing information into a replacement pack or a zero count.
        if (v.raw>=0 && v.raw<65535 && v.raw>=value) value=v.raw;
    }
};
} // namespace nx_battery
