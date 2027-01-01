// SPDX-License-Identifier: BSD-2-Clause-Patent
// Connector 1 on NX729J. UCSI 1.1/1.2 over PMIC_RTR_ADSP_APPS.
// Layout: Linux drivers/usb/typec/ucsi/ucsi_glink.c, UniXNU QcomDwc3
// 7c13943 QcomUcsi.h. Basic notifications and registration of port 1
// are separate manual operations. No port reset, role or VBUS commands.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace nx_ucsi {
struct View {
    enum Phase : unsigned { Offline, Idle, Running, Ready, Expired, Failed };
    Phase phase = Offline;
    uint32_t generation = 0, status = 0, version = 0, error = 0;
    uint64_t sampled = 0;
    // Per-generation wire evidence, copied under the same lock as the
    // query result. Never use it for role, cable or power decisions.
    struct Trace {
        uint32_t step = 0, elapsedMs = 0, cci = 0;
        uint32_t getRx = 0, ackRx = 0, reads = 0, notify = 0;
        uint32_t bellType = 0, bellCci = 0;
    } trace{};
    struct Events {
        bool basic = false, enabled = false;
        uint8_t connectors = 0;
        uint32_t indications = 0, confirmed = 0, lastStatus = 0, lastGen = 0;
        uint16_t features = 0;
        uint8_t altModes = 0;
        // The PPM capabilities describe this registration, not the
        // current partner. Subsequent GETs retain the original generation.
        uint32_t capGen = 0, attributes = 0;
        uint16_t bcVersion = 0, pdVersion = 0, typecVersion = 0;
    } events{};
    // UCSI 1.1/1.2 GET_CONNECTOR_STATUS bits 32..63 and 64..65.
    // A raw request data object without a matching source PDO does not
    // identify negotiated VBUS, a port limit, or any safe hardware action.
    struct Contract {
        uint32_t generation = 0, rdo = 0;
        uint8_t bc = 0;
    } contract{};
    // A DP hotplug may retire a GET after its last READ_BUF has already
    // been queued. This serial is evidence for asking for another GET
    // only. It never supplies a role, polarity, contract or input token.
    uint32_t drainedPan = 0;
    bool drained(uint32_t serial) const {
        if (!serial || drainedPan!=serial || serial==UINT32_MAX || phase!=Expired ||
            error || status || sampled || contract.generation || contract.rdo || contract.bc ||
            version!=0x110 || !events.basic || !events.enabled || events.connectors!=1 ||
            !events.capGen || events.capGen>events.lastGen || events.lastGen>=generation ||
            !events.indications || events.indications!=events.confirmed ||
            events.confirmed==UINT32_MAX || (events.lastStatus&0xffff8000u)!=0x406b0000u ||
            trace.step || trace.elapsedMs || trace.reads==UINT32_MAX) return false;
        return trace.getRx==0 && trace.ackRx==0 ?
            trace.reads<=1 && !trace.notify && (!trace.cci || (trace.reads && trace.cci==0x20000000)) :
            trace.getRx==1 && trace.ackRx==1 && trace.reads>=3 && trace.cci==0x20000000;
    }
    static constexpr uint64_t validMs = 4000;
    bool fresh(uint64_t now) const {
        return phase == Ready && now >= sampled && now - sampled < validMs;
    }
    // UCSI 1.x change flags. Do not combine a previous PAN with a
    // disconnect/reconnect, different partner, CAM, PD reset or error.
    // The raw GET remains available to diagnose an unsettled port.
    static constexpr bool sameAttachment(uint32_t word) {
        constexpr uint32_t changed = (1u<<7)|(1u<<8)|(1u<<11)|(1u<<14)|(1u<<15);
        return (word & (1u<<19)) && !(word & changed);
    }
    bool sameAttachment() const { return sameAttachment(status); }
    // A role can still be reported for a known attachment while power
    // direction / operating mode is changing. Do not route lanes yet.
    static constexpr bool stableForRouting(uint32_t word) {
        return sameAttachment(word) && !(word & ((1u<<2) | (1u<<12)));
    }
    // UCSI 1.x GET_CONNECTOR_STATUS (Linux 6.18 ucsi.h). A partner
    // can be attached without supplying us. Only withdraw an old PMIC
    // sample, never synthesize USB_ONLINE from the UCSI data role.
    bool invalidatesSupply(int online) const {
        constexpr uint32_t changes=(1u<<1)|(1u<<2)|(1u<<6)|(1u<<7)|(1u<<9)|
                                   (1u<<11)|(1u<<12)|(1u<<14)|(1u<<15);
        return phase==Ready && ((status & changes) || (online==1 && !(status & (1u<<19))));
    }
    const char *name(uint64_t now) const {
        switch (phase) {
            case Idle: return "idle";
            case Running: return "running";
            case Ready: return fresh(now) ? "ready" : "expired";
            case Expired: return "expired";
            case Failed: return "failed";
            default: return "offline";
        }
    }
};

// One ADSP worker owns each transaction. The transport has no request IDs.
// Abandon further requests on protocol faults instead of accepting late replies.
struct Query {
    static constexpr unsigned owner = 32779, maxBytes = 64;
    static constexpr unsigned notifyRequest = 5; // distinct from every cached gate state
    static constexpr unsigned registerRequest = 6;
    static constexpr uint64_t budgetMs = 4000;
    enum Error : unsigned { Link = 1, Timeout, Protocol, Version, Occupied, Rejected, Send };
    enum class Notice { None, Command, External, Malformed, Connector };
    View view{};
    bool running() const { return view.phase == View::Running; }
    bool start(uint64_t now, bool enableNotifications=false, bool registerPort=false) {
        if (running() || view.phase == View::Failed || view.generation == UINT32_MAX ||
            (enableNotifications && view.generation) ||
            (registerPort && (!view.events.basic || view.events.enabled || !view.generation ||
             (view.phase!=View::Ready && view.phase!=View::Expired) || view.error ||
             (view.version!=0x110 && view.version!=0x120)))) return false;
        const auto session = view.events;
        lockedVersion = (registerPort || session.enabled) ? view.version : 0;
        view = {View::Running, view.generation + 1};
        view.events = session;
        since = last = next = now;
        step = Check;
        priorCci = 0;
        noticeCc = unknownCc;
        leg = registerPort ? Capability : enableNotifications ? Basic : Status;
        portHint = eventSeen = ackEvent = ackPortBell = followed = false;
        bell = enableNotifications || registerPort || session.enabled ? Bell::AwaitComplete : Bell::Disabled;
        changed = false;
        pendingPan = 0;
        return true;
    }
    void stop(Error error) {
        if (view.phase == View::Failed) return;
        if (running()) {
            // 11..18 mirror 3..10 during SET_NOTIFICATION_ENABLE.
            view.trace.step = unsigned(step) + (configuring() && step >= Get ? 8u : 0u);
            // A link abort has no clock argument. Keep the last observed
            // monotonic timestamp, never sample a clock from a callback.
            const uint64_t elapsed = last - since;
            view.trace.elapsedMs = elapsed > UINT32_MAX ? UINT32_MAX : uint32_t(elapsed);
        } else {
            // Rejected before start: no packets from a previous query.
            view.trace = {};
        }
        view.phase = View::Failed;
        view.status = 0;
        view.contract = {};
        view.error = error;
    }
    void invalidate() {
        view.drainedPan=0;
        if (view.phase == View::Ready) {
            view.phase = View::Expired;
            view.status = 0;
            view.contract = {};
        }
    }
    // Only for a missed local scheduling window on a healthy link. Check
    // has sent nothing. Get has consumed the idle READ_BUF response but
    // the command has not been accepted. Every other active step owes a
    // response or a completion ACK and cannot safely restart.
    bool expireUnsent() {
        if (view.phase == View::Failed || (running() && step != Check && step != Get)) return false;
        const auto session = view.events;
        view = {View::Expired, view.generation};
        view.events = session;
        view.version = lockedVersion;
        return true;
    }
    // An external USB/Alt Mode event is not a UCSI command-complete
    // doorbell. Even during GET/ACK it invalidates this whole transaction.
    // Once a packet is queued, drain it (and ACK our GET) before reuse.
    void cableChanged(uint32_t stableDpEdge=0) {
        invalidate();
        if (!running()) return;
        // Only one ordinary, registered status GET may be retired. An
        // unrelated notification, second edge, combined ACK or follow-up
        // GET makes this sequence ineligible. Keep draining the wire.
        pendingPan=stableDpEdge && !changed && !eventSeen && !ackEvent && !portHint &&
                   !followed && leg==Status && lockedVersion==0x110 && view.events.enabled &&
                   bell!=Bell::Crossed && bell!=Bell::Recheck ? stableDpEdge : 0;
        if (step==Ack) ackEvent=false;
        if (step == Check || step == Get) {
            if (pendingPan && step==Check) view.version=lockedVersion;
            expireEdge();
        }
        else if (step == Verify && bell == Bell::Recheck) stop(Rejected);
        else changed = true;
    }
    // Callback returns zero for queued, -1 for backpressure. Never send
    // from a GLINK receive callback, or retry an already queued request.
    template<class SendPacket>
    void tick(uint64_t now, SendPacket send) {
        if (!active(now, true) || now < next) return;
        uint8_t packet[maxBytes] = {0x0b,0x80,0,0, 1,0,0,0, 0x11};
        unsigned bytes = 12;
        Step waiting;
        switch (step) {
            case Check: waiting = WaitCheck; break;
            case Get: case Ack:
                // Linux v6.18 ucsi.h:148-170 and A17. Only a completed
                // GET for an indicated connector can earn a combined ACK.
                bytes = maxBytes;
                packet[8] = 0x12;
                if (step==Ack) {
                    packet[20]=4;
                    packet[22]=ackEvent ? 3 : 2;
                } else if (leg==Capability) {
                    packet[20]=6;
                } else if (leg==Basic || leg==Register) {
                    packet[20]=5;
                    packet[22]=leg==Basic ? 1 : 0xe7;
                    packet[23]=leg==Basic ? 0x80 : 0xdb;
                } else {
                    packet[20]=0x12;
                    packet[22]=1;
                }
                waiting = step == Get ? WaitGet : WaitAck;
                break;
            case Read: waiting = WaitRead; break;
            case Verify: waiting = WaitVerify; break;
            default: return;
        }
        const int rc = send(packet, bytes);
        if (!rc) step = waiting;
        else if (rc != -1) stop(Send);
        else next = now + 50;
    }
    // True means that the message belongs exclusively to UCSI.
    bool receive(const uint8_t *p, unsigned n, uint64_t now, Notice *notice=nullptr) {
        if (notice) *notice = Notice::None;
        if (!p || n < 4 || word(p) != owner) return false;
        if (n >= 12 && word(p+8) == 0x13) {
            // A17 ucsi_glink.ko, ucsi_callback and cc_orientation_show:
            // offset 12 is CCI, 16 is Nubia's 0/CC1/CC2, not a receiver ID.
            // Only READ_BUF supplies the status and verifies our ACK.
            const bool valid = n==24 && word(p+4)==2 && word(p+16)<=2;
            const bool live = active(now);
            if (live && n==24) {
                // A17 consumes the CCI even without checking the type.
                // Retain the last complete frame for comparison only.
                view.trace.bellType = word(p+4);
                view.trace.bellCci = word(p+12);
                if (valid && view.trace.notify != UINT32_MAX) ++view.trace.notify;
            }
            const uint32_t raw = valid ? word(p+12) : 0;
            const bool portBell=live && valid && tracking() && (raw & 0xfe)==2 &&
                                !(raw & (1u<<28)) && leg!=Confirm;
            // A doorbell invalidates old observations. It never earns
            // ACK_CONNECTOR_CHANGE by itself. Require the actual READ_BUF.
            const uint32_t cc=valid ? word(p+16) : 0;
            // A bare port indication is not a completion bell. It can
            // still invalidate an observed CC direction during an ACK.
            const bool ours = live && valid && (portBell && raw==2 ?
                              (!cc || !noticeCc || noticeCc==unknownCc || noticeCc==cc) :
                              commandNotice(portBell ? raw & ~2u : raw,cc));
            if (notice) *notice = !valid ? Notice::Malformed : !ours ? Notice::External :
                                  portBell ? Notice::Connector : Notice::Command;
            if (ours && portBell) {
                pendingPan=0;
                // Only an ACK notification for the outstanding combined
                // ACK can corroborate a simultaneous new change on port 1.
                // A prior leg's bell, or a bare port hint, cannot do that.
                if (leg==Status && ackEvent && raw==(ack|2u) &&
                    (step==WaitAck || step==Verify || step==WaitVerify))
                    ackPortBell=true;
                // The GET payload has already been sampled. A new bell
                // cannot authorize an ACK for it or revive that sample.
                if (leg==Status && step>=Ack && !ackEvent) cableChanged();
                else if (!eventSeen) portHint=true;
            }
            if (!ours) cableChanged();
            return true;
        }
        if (!active(now)) { invalidate(); return true; }
        if (n < 12 || word(p+4) != 1) { stop(Protocol); return true; }
        const bool write = step == WaitGet || step == WaitAck;
        if (n != (write ? 16u : maxBytes) || word(p+8) != (write ? 0x12u : 0x11u) ||
            word(p+n-4)) { stop(Protocol); return true; }
        if (write) {
            // WRITE_BUF receipt is distinct from CCI completion. Neither
            // receipt authorizes publishing a sample without final ACK.
            if (step == WaitGet) view.trace.getRx = 1; // command receipt for the active leg
            else view.trace.ackRx = 1;
            step = step == WaitGet ? Read : Verify;
            next = now + 20;
            return true;
        }
        const uint32_t version = word(p+12) & 0xffffu, raw = word(p+16);
        if ((version != 0x110 && version != 0x120) ||
            (lockedVersion && version != lockedVersion) ||
            (step != WaitCheck && version != view.version)) { stop(Version); return true; }
        view.trace.cci = raw;
        if (view.trace.reads != UINT32_MAX) ++view.trace.reads;
        const unsigned bytes = length(version);
        const bool indication = tracking() && (raw & 0xfe)==2 && !(raw & (1u<<28));
        const uint32_t cci = indication ? raw & ~2u : raw;
        if (indication) {
            pendingPan=0;
            portHint=false;
            if (notice) *notice=Notice::Connector;
            // ACK_COMPLETE and CONNECTOR_CHANGE are independent (A17
            // USB-A reinsertion, CCI 20000002 in both notify and READ_BUF).
            // Only accept this shape once, for our registered connector.
            // This does not acknowledge the next change or publish status.
            if (ackEvent && step==WaitVerify && cci==ack &&
                (!ackPortBell || followed || changed || leg!=Status ||
                 !view.events.basic || view.events.connectors!=1 ||
                 view.events.indications==UINT32_MAX ||
                 view.events.indications!=view.events.confirmed+1u)) {
                stop(Rejected);
                return true;
            }
            if (leg==Confirm || (leg==Status && step==WaitVerify && !ackEvent))
                changed=true; // arrived too late for the status just read
            if (!eventSeen && view.events.indications!=UINT32_MAX) ++view.events.indications;
            eventSeen=true;
        }
        if (step == WaitCheck) {
            view.version = version;
            if (cci && cci != ack) stop(Occupied);
            else if (changed) expireEdge();
            else { priorCci = cci; step = Get; }
        } else if (step != WaitRead && step != WaitVerify) stop(Protocol);
        else if (step == WaitVerify && bell == Bell::Recheck && cci != ack) stop(Rejected);
        else if (!cci || cci == (1u<<28) || cci == priorCci ||
                 (step == WaitVerify && bell == Bell::Crossed && cci == ack)) {
            // WRITE_BUF confirms transport delivery. As in Linux
            // ucsi_notify_common, the other completion bit does not
            // finish our command. Poll only while the *same* previous
            // CCI is visible. Do not replay the write or reset the timer.
            if (!cci || cci == (1u<<28)) priorCci = 0;
            else if (step == WaitVerify && cci == priorCci) {
                for (unsigned i=0; i<bytes; ++i)
                    if (candidate[i] != p[28+i]) { stop(Rejected); return true; }
            }
            if (step == WaitVerify && bell == Bell::Crossed) {
                // The read was already queued when the ACK bell arrived.
                // Drain it, then require one *later* READ_BUF with an exact
                // ACK. No further polls, writes or new deadline on this leg.
                if (changed) { stop(Rejected); return true; }
                bell = Bell::Recheck;
            }
            step = step == WaitRead ? Read : Verify;
            next = now + 50;
        } else if (step == WaitRead) {
            // Reject other ports, error flags and short responses.
            if (cci != (complete | (bytes<<8))) stop(Rejected);
            else {
                priorCci = cci;
                for (unsigned i=0; i<bytes; ++i) candidate[i] = p[28+i];
                if (!configuring()) view.sampled = now;
                ackEvent=leg==Status && view.events.enabled && eventSeen && !changed &&
                         !(word(candidate) & (1u<<15));
                step = Ack;
            }
        } else if (cci != ack) stop(Rejected);
        else if (changed || (leg==Status && portHint)) expireEdge();
        else if (leg==Capability) {
            // A single physical connector is wired on this board. Never
            // enable a wider notification mask on an unknown layout.
            view.events.connectors=candidate[4];
            if (candidate[4]!=1) stop(Rejected);
            else {
                // Linux ucsi.h: packed 16-byte GET_CAPABILITY. Do not
                // interpret PPM version fields as a partner's PD revision.
                view.events.capGen=view.generation;
                view.events.attributes=word(candidate);
                view.events.features=uint16_t(candidate[5] | (candidate[6]<<8));
                view.events.altModes=candidate[8];
                view.events.bcVersion=uint16_t(candidate[10] | (candidate[11]<<8));
                view.events.pdVersion=uint16_t(candidate[12] | (candidate[13]<<8));
                view.events.typecVersion=uint16_t(candidate[14] | (candidate[15]<<8));
                beginLeg(Register);
            }
        } else if (leg==Basic || leg==Register) {
            if (leg==Basic) view.events.basic=true;
            else view.events.enabled=true;
            beginLeg(Status);
        } else if (ackEvent) {
            if (view.events.confirmed!=UINT32_MAX) ++view.events.confirmed;
            view.events.lastStatus=word(candidate);
            view.events.lastGen=view.generation;
            // Discard the change-bearing sample. The same bounded request
            // must receive a separate post-ACK GET and its own ACK.
            eventSeen=false;
            // If the new GET still reports an indication, it earns its
            // own connector ACK. If it has cleared, only ACK the command.
            // No replay of the preceding ACK, no renewal of the deadline.
            followed=indication;
            beginLeg(followed ? Status : Confirm);
            next=now+100;
        }
        else {
            view.phase = changed ? View::Expired : View::Ready;
            view.status = changed ? 0 : word(candidate);
            // Publish only the status whose own ACK was verified. In
            // particular, never expose the pre-ACK change indication or
            // bytes left in READ_BUF by the preceding capability query.
            if (!changed) view.contract={view.generation,word(candidate+4),uint8_t(candidate[8]&3)};
        }
        return true;
    }
private:
    // Stable numeric steps in kern.nxucsi. Zero means no active query.
    enum Step : unsigned { Check=1, WaitCheck=2, Get=3, WaitGet=4, Read=5, WaitRead=6,
                           Ack=7, WaitAck=8, Verify=9, WaitVerify=10 };
    Step step = Check;
    uint64_t since = 0, last = 0, next = 0;
    uint32_t priorCci = 0;
    static constexpr uint32_t ack = 1u<<29, complete = 1u<<31;
    static constexpr uint8_t unknownCc = 0xff;
    uint8_t noticeCc = unknownCc;
    uint8_t candidate[16]{};
    enum Leg : uint8_t { Basic, Capability, Register, Status, Confirm };
    Leg leg=Status;
    uint32_t lockedVersion=0, pendingPan=0;
    bool changed=false, eventSeen=false, ackEvent=false, portHint=false;
    bool ackPortBell=false, followed=false;
    bool tracking() const { return leg==Register || view.events.enabled; }
    void expireEdge() {
        view.phase=View::Expired;
        if (!pendingPan) return;
        view.sampled=0;
        view.drainedPan=pendingPan;
        if (!view.drained(pendingPan) || (view.trace.getRx && word(candidate)!=0x406b0000u))
            view.drainedPan=0;
        pendingPan=0;
    }
    bool configuring() const { return leg!=Status && leg!=Confirm; }
    unsigned length(unsigned version) const {
        return leg==Capability ? 16 : configuring() ? 0 : statusBytes(version);
    }
    void beginLeg(Leg nextLeg) {
        leg=nextLeg;
        ackEvent=ackPortBell=false;
        view.sampled=0;
        bell=Bell::AwaitComplete;
        view.trace.getRx=view.trace.ackRx=0;
        priorCci=ack;
        step=Get;
    }
    // Only an explicit notification handshake can qualify a crossed ACK.
    // Each leg needs its own unambiguous, oriented command-complete bell.
    enum class Bell : uint8_t { Disabled, AwaitComplete, Oriented, Closed, Crossed, Recheck };
    Bell bell = Bell::Disabled;
    static constexpr unsigned statusBytes(unsigned version) {
        // Linux ucsi.h: the 1.2 PD_VERSION field occupies bits 70..85.
        return version == 0x120 ? 11 : 9;
    }
    bool commandNotice(uint32_t cci, uint32_t cc) {
        if (step == WaitVerify) {
            if (changed || bell != Bell::Oriented || cci != ack || !cc || cc != noticeCc) return false;
            bell = Bell::Crossed;
            return true;
        }
        if (bell == Bell::Recheck) return false;
        const bool get = step==WaitGet || step==Read || step==WaitRead;
        const bool confirm = step==WaitAck || step==Verify;
        if (!get && !confirm) return false;
        // Keep legacy empty doorbells. A17 reports completion bits and may
        // include the GET length. Any simultaneous connector indication,
        // error, or wrong command phase invalidates the cable snapshot.
        if (!cci) {
            if (bell != Bell::Disabled) bell = Bell::Closed;
            return !cc;
        }
        if (get ? (cci!=complete && cci!=(complete | (length(view.version)<<8))) : cci!=ack)
            return false;
        if (noticeCc!=unknownCc && noticeCc!=cc) return false;
        if (bell != Bell::Disabled)
            bell = get && cc && bell == Bell::AwaitComplete ? Bell::Oriented : Bell::Closed;
        noticeCc=uint8_t(cc);
        return true;
    }
    static uint32_t word(const uint8_t *p) {
        return uint32_t(p[0]) | uint32_t(p[1])<<8 | uint32_t(p[2])<<16 | uint32_t(p[3])<<24;
    }
    bool active(uint64_t now, bool localTick=false) {
        if (!running()) return false;
        if (now < last || now-since >= budgetMs) {
            if (now < last || !localTick || !expireUnsent()) {
                if (now >= last) last = now;
                stop(Timeout);
            }
            return false;
        }
        last = now;
        return true;
    }
};
} // namespace nx_ucsi
