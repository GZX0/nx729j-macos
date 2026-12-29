// SPDX-License-Identifier: BSD-2-Clause-Patent
// Manual SSC check. At most one trial per kind and discovery round, on a distinct
// QRTR port. No boot-time requests. Never queue an enable behind other work.
#pragma once
#include "NxSensorSample.h"
#include "QcomGlink.h"

namespace nx_qsh {
struct Burst {
    static constexpr uint32_t firstPort=Survey::client+1;
    static constexpr uint64_t budgetMs=4000, responseMs=1000, observeMs=2000, ageMs=10000;
    enum Phase : unsigned { Off, Arming, Collecting, Stopping, Closing, Ready, Failed };
    enum Error : unsigned { None, Offline, Busy, Refused, Timeout, Invalid, Client, NoSample, StopUnknown,
                            ReleaseFailed };
    struct View {
        Phase phase=Off;
        Error error=None;
        unsigned kind=Count, attempted=0;
        bool stopped=false, closed=false, uncertain=false;
        Reading sample{};
        Posture::Axis axis=Posture::Unknown;
        unsigned count=0;
        uint64_t received=0;
        bool running() const { return phase>=Arming && phase<=Closing; }
        bool fresh(uint64_t now) const {
            return phase==Ready && stopped && closed && !error && !uncertain && count &&
                   now>=received && now-received<ageMs;
        }
        const char *state(uint64_t now) const {
            switch (phase) {
                case Arming:return "arming";
                case Collecting:return "collecting";
                case Stopping:return "stopping";
                case Closing:return "closing";
                case Ready:return fresh(now)?"ready":"expired";
                case Failed:return "failed";
                default:return "idle";
            }
        }
    } view{};
    static bool client(uint32_t p,unsigned round=0) {
        const auto base=firstPort+round*Survey::stride;
        return round<Survey::rounds && p>=base && p<base+Count;
    }
    bool clean() const { return !closeLost && !view.running() && !view.uncertain; }
    static unsigned options(const Survey::View &v,const View &b,uint64_t now) {
        if (b.running() || b.uncertain || (b.stopped && !b.closed) ||
            !v.live(now) || now-v.sampled>=Survey::ageMs-budgetMs) return 0;
        return v.eligible & ~b.attempted;
    }
    void interrupt() {
        if (view.phase==Off) return;
        if (view.running()) {
            // Losing the endpoint after DISABLE but before DEL_CLIENT
            // still leaves a client that must never be reused.
            closeLost=true;
            fail(Offline,!view.stopped);
        }
        else if (view.phase==Ready) fail(Offline,false);
    }
    // Once a new manual check is queued its caller must not see the
    // previous kind's sample after an unsent request expires.
    void discard() {
        if (view.running() || view.uncertain || closeLost) return;
        const auto tried=view.attempted;
        *this={};
        view.attempted=tried;
    }

    // Called only by the ADSP router. Never transmit in this callback.
    void receive(uint64_t now,uint32_t to,uint32_t node,uint32_t port,const uint8_t *data,unsigned size) {
        if (!view.running() || view.phase==Closing || to!=local ||
            node!=target.node || port!=target.port) return;
        if (!inTime(now)) return;
        Message m{};
        const unsigned tx=view.phase==Stopping?2:1;
        if (!Message::parse(data,size,tx,m)) { abort(Invalid); return; }
        if (m.identified) {
            if (identified && m.client!=id) { abort(Client); return; }
            identified=true; id=m.client;
        }
        if (m.reply) {
            if (view.phase==Arming) view.phase=Collecting;
            else if (view.phase==Stopping) {
                view.stopped=true;
                view.uncertain=false;
                view.phase=Closing;
            } else abort(Invalid);
            return;
        }
        if (view.phase==Stopping || now-since>=observeMs) return; // ignore the tail of this stream
        if (!view.error && !samples.append(m,target,now)) {
            // The response to the enable can arrive after its first
            // event. Withhold the result immediately but still give it
            // the original 1 s to reply so we can issue a proper disable.
            if (view.phase==Arming) view.error=Invalid;
            else abort(Invalid);
        }
    }

    // Run after the PMIC and discovery clients. A dependency loss or an
    // intervening higher priority request forbids any further enable. Only
    // a disable/close for this specific client may follow on a healthy link.
    template<class Send>
    View poll(const QcomQrtr *q,const Survey &survey,uint64_t now,bool healthy,bool room,unsigned request,Send send) {
        const bool attached=view.running() || view.phase==Ready;
        if (!healthy || !q || survey.view.phase!=Survey::Complete ||
            !survey.ownsEndpoint(*q,attached?local:survey.localPort())) {
            interrupt();
            return view;
        }
        // A table change can race the previous discovery poll. Invalidate
        // a cached result too. Do not send a close from a reassigned port.
        if (attached &&
            (local!=firstPort+survey.view.round*Survey::stride+target.kind ||
             target.node!=q->remote_node)) {
            interrupt();
            return view;
        }
        if (!view.running()) {
            if (closeLost || !request || request>Count || !room ||
                !(options(survey.view,view,now)&(1u<<(request-1)))) return view;
            Target found{};
            if (!survey.target(now,request-1,found) || found.node!=q->remote_node) return view;
            const auto prior=view.attempted;
            *this={};
            target=found;
            local=firstPort+survey.view.round*Survey::stride+target.kind;
            view.kind=target.kind;
            view.attempted=prior|(1u<<target.kind);
            if (!Survey::freePorts(*q,survey.view.round)) { fail(Refused,false); return view; }
            since=last=now;
            // Non-zero means no DATA packet was transmitted.
            const int rc=write(*q,1,send);
            if (rc) { fail(rc==QcomGlinkAgain?Busy:Refused,false); return view; }
            view.phase=Arming;
            view.uncertain=true;
            return view;
        }
        inTime(now);
        // A pending PMIC notification or a conflict on a different
        // client must not prevent stopping this one. ENABLE may have
        // already started a stream. On a healthy link wait only for its
        // original response deadline, then send DISABLE if acknowledged.
        // No further samples can be accepted once this error is latched.
        if ((!room || !Survey::freePorts(*q,survey.view.round)) && !view.error &&
            (view.phase==Arming || view.phase==Collecting)) view.error=Busy;
        if (view.phase==Collecting) {
            const bool done=samples.count && (target.kind!=Accel || samples.posture.stable!=Posture::Unknown);
            if (done || view.error || now-since>=observeMs) {
                if (!samples.count && !view.error) view.error=NoSample;
                const int rc=write(*q,2,send);
                if (rc==QcomGlinkAgain && now-since<observeMs+500) return view;
                if (rc) {
                    view.phase=Closing;
                    if (!view.error) view.error=StopUnknown;
                } else {
                    disableAt=now;
                    view.phase=Stopping;
                    return view;
                }
            }
        }
        if (view.phase==Closing) {
            // DEL_CLIENT is a best-effort final release even when the hub
            // never answered. It does not prove sampling stopped.
            const int rc=write(*q,0,send);
            if (rc==QcomGlinkAgain && now>=since && now-since<budgetMs) return view;
            view.closed=rc==0;
            if (!view.closed) {
                // DISABLE was acknowledged, but the local QRTR release
                // was not sent. Do not publish, retry or reuse the port.
                closeLost=true;
                if (view.stopped && !view.error) view.error=ReleaseFailed;
            }
            if (!view.stopped || view.error || !samples.count || now<samples.received ||
                now-samples.received>=ageMs) {
                fail(view.error?view.error:StopUnknown,!view.stopped);
            } else {
                view.sample=samples.last;
                view.axis=samples.posture.stable;
                view.count=samples.count;
                view.received=samples.received;
                view.phase=Ready;
            }
        }
        return view;
    }

private:
    Target target{};
    Samples samples{};
    uint64_t since=0, last=0, disableAt=0, id=0;
    bool identified=false;
    uint32_t local=0;
    bool closeLost=false;
    void fail(Error e,bool uncertain) {
        view.phase=Failed;
        view.error=e;
        view.uncertain=uncertain;
        view.count=0;
        view.axis=Posture::Unknown;
        view.sample={};
        view.received=0;
        samples={};
    }
    void abort(Error e) {
        if (!view.error) view.error=e;
        // A valid enable response means a disable can be sent without
        // overlapping commands. Otherwise retire the whole client.
        if (view.phase!=Collecting) view.phase=Closing;
    }
    bool inTime(uint64_t now) {
        if (now<last || now-since>=budgetMs) {
            if (!view.error) view.error=Timeout;
            view.phase=Closing;
            return false;
        }
        last=now;
        if ((view.phase==Arming && now-since>=responseMs) ||
            (view.phase==Stopping && now-disableAt>=responseMs)) {
            abort(Timeout);
            return false;
        }
        return true;
    }
    template<class Send>
    int write(const QcomQrtr &q,unsigned tx,Send send) {
        uint8_t pb[80]{},qmi[96]{};
        uint32_t length=0;
        if (tx) {
            uint8_t payload[]={0x0d,uint8_t(target.rate),uint8_t(target.rate>>8),
                               uint8_t(target.rate>>16),uint8_t(target.rate>>24)};
            const uint32_t op=tx==2?QSH_MSGID_CLIENT_DISABLE_REQ:
                              target.rate?QSH_MSGID_STD_SENSOR_CFG:QSH_MSGID_STD_ON_CHANGE_CFG;
            const size_t n=qsh_pb_encode_client_req_proc(pb,sizeof pb,target.suid,op,payload,
                            op==QSH_MSGID_STD_SENSOR_CFG?sizeof payload:0,apss);
            if (!n || n>sizeof pb) return QcomGlinkArgument;
            length=uint32_t(qsh_qmi_encode_sns_req(qmi,sizeof qmi,uint16_t(tx),pb,uint16_t(n)));
            if (!length) return QcomGlinkArgument;
        }
        return sendClient(q,local,tx?target.port:0,tx?qmi:nullptr,length,send);
    }
};
} // namespace nx_qsh
