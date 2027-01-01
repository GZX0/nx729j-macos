// SPDX-License-Identifier: BSD-2-Clause-Patent
// Private members of native::Engine. Only the separate powered USB2
// grant can service an OS SET_FEATURE(PORT_POWER) for an unpowered
// socket. Never forward arbitrary port controls or touch root VBUS.
    bool outletOwner(unsigned base) {
        if (!s.power.allow || !s.cfg.selfPowered || s.error!=Failure::None ||
            !live() || !hubHealth()) return false;
        if (!base) return true;
        const auto &b=s.fork;
        if (base!=16 || !b.enabled || !b.cfg.selfPowered || !b.slot || !b.upstream ||
            s.ports[b.upstream].slot!=b.slot) return false;
        // Do not re-enter drop() from cleanup. An upstream change or
        // lost address is a hard stop before any downstream transfer.
        uint8_t v[4]{};
        if (!ctl(1,0xa3,0,0,b.upstream,v,4)) return false;
        const unsigned bits=HubConfig::le16(v);
        return !v[2] && !v[3] && usable(bits) && !(bits&0x181c) && rate(bits)==High &&
               tx.assigned(b.slot)==s.nodes[b.slot-2].route.address && hubHealth(b.slot);
    }
    Result requestPower(unsigned id) {
        auto &power=s.power;
        const auto &h=details(id);
        const auto base=id&16u, jack=socket(id), bit=1u<<id;
        if (!power.allow || s.closing || (power.issued&bit) || (power.blocked&bit) ||
            (h.fixed&(1u<<jack)) || h.power!=HubDetails::Control::Individual ||
            h.protection!=HubDetails::Control::Individual) return Result::Unsupported;
        if (power.warming || s.owner) return Result::Pending;
        if (!outletOwner(base)) return Result::Fault;
        // Recheck the complete hub before enabling a single empty
        // outlet. A nonzero status or change on any dark port is unsafe.
        const unsigned n=h.ports;
        for (unsigned j=1;j<=n;++j) {
            if (!readPort(base+j)) return Result::Fault;
            const auto raw=s.ports[base+j].raw;
            if (raw && !(raw&0x100)) return Result::Fault;
        }
        if (!outletOwner(base) || !readPort(id) || s.ports[id].raw ||
            (power.blocked&bit) || !io.online() || !live()) return Result::Fault;
        // A missing completion is ambiguous. Mark it before the transfer
        // and never send a second SET, even for a replacement on this port.
        power.issued|=bit;
        power.raised|=bit;
        power.warming=id;
        power.timing=false;
        if (!tx.outlet(through(id),jack,true) || !live()) return Result::Fault;
        return Result::Pending;
    }
    bool advancePower() {
        auto &power=s.power;
        const unsigned id=power.warming;
        if (!id) return true;
        const bool first=!power.timing;
        if (first) {
            power.since=power.checked=s.now;
            power.timing=true;
        }
        const auto good=details(id).powerGoodMs;
        const bool settled=s.now-power.since>=(good<100u?100u:good);
        if (!first && !settled && s.now-power.checked<20) return true;
        power.checked=s.now;
        if (!outletOwner(id&16) || !readPort(id)) return fail(Failure::Power);
        if (!settled) return true;
        if (!(s.ports[id].raw&0x100)) return fail(Failure::Power);
        power.warming=0;
        power.timing=false;
        return true;
    }
    bool restorePower(unsigned base) {
        auto &power=s.power;
        const uint32_t mask=base?0xfffe0000u:0xfffeu;
        if (!(power.raised&mask)) return true;
        if (!s.closing || power.warming || s.error!=Failure::None) return fail(Failure::Power);
        // All child slots in this tier have already been retired.
        // Only clear our own switches on an unchanged, healthy hub.
        auto &h=details(base+1);
        for (unsigned j=h.ports;j;--j) {
            const auto id=base+j,bit=1u<<id;
            if (!(power.raised&bit)) continue;
            if (s.ports[id].slot || !outletOwner(base) || !readPort(id)) return fail(Failure::Power);
            const auto raw=s.ports[id].raw;
            if ((raw>>16) || !(raw&0x100) || (raw&0x181c) || !live() ||
                !tx.outlet(through(id),j,false) || !outletOwner(base) ||
                !readPort(id) || (s.ports[id].raw&~0x10000u)) return fail(Failure::Power);
            power.raised&=~bit;
        }
        return !(power.raised&mask) || fail(Failure::Power);
    }
