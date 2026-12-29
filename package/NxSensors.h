// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J, one bounded metadata pass on a live SSC. The QRTR owner forwards
// packets here, never installs another service/data hook or advertises a port.
#pragma once
#include "NxQsh.h"
#include "QcomGlink.h"

namespace nx_qsh {
// Worker only. Never put a sensor request or a release on the general
// IPCRTR queue. It could otherwise reach a different service generation.
template<class Send>
int sendClient(const QcomQrtr &q,uint32_t client,uint32_t port,const uint8_t *p,uint32_t n,Send send) {
    static_assert(sizeof(Packet::data)%4==0 && sizeof(Packet::data)>=40);
    uint8_t frame[QCOM_QRTR_HEADER+sizeof(Packet::data)]{};
    const auto bytes=qcom_qrtr_pack_client(&q,frame,sizeof frame,client,port,p,n);
    return bytes?send(frame,bytes):QcomGlinkArgument;
}

struct Target {
    QshSuid suid{};
    unsigned kind=Count;
    Model model=Unknown;
    uint32_t node=0, port=0, rate=0;
    bool validProfile() const {
        if (kind>=Count || !valid(suid) || !node || node==QCOM_QRTR_NODE_BROADCAST ||
            !port || port>=QCOM_QRTR_PORT_CTRL) return false;
        if (kind==Light || kind==Proximity) return model==Stk && !rate;
        if (rate<0x3f800000u || rate>0x41700000u) return false;
        if (kind==Accel || kind==Gyro) return model==Lsm || model==Icm;
        return kind==Mag ? model==Ak : model==Lps;
    }
};
struct Survey {
    static constexpr uint32_t client=0x5202;
    // Eight client ports per manual round. Keep 0x5201 permanently
    // separate for charger_pd. No port is ever reused on this boot.
    static constexpr unsigned stride=16, rounds=16;
    static_assert(client+(rounds-1)*stride+Count+1<QCOM_QRTR_PORT_CTRL);
    static constexpr bool freePorts(const QcomQrtr &q,unsigned round) {
        if (round>=rounds || q.local_count>QCOM_QRTR_MAX_LOCAL) return false;
        const auto base=client+round*stride;
        for (unsigned i=0;i<q.local_count;++i)
            if (q.local[i].port>=base && q.local[i].port<=base+Count+1) return false;
        return true;
    }
    static constexpr uint64_t budgetMs=4000, replyMs=1000, ageMs=30000;
    enum Phase : unsigned { Offline, Idle, Running, Complete, Stopped, Missing };
    enum Error : unsigned { None, Unavailable, Link, Timeout, Refused, Invalid, WrongClient, Collision, Protection };
    struct View {
        Phase phase=Offline;
        Error error=None;
        unsigned sent=0, done=0, present=0, available=0, physical=0, continuous=0, onChange=0;
        unsigned primary=0, eligible=0, incompatible=0, driKnown=0, dri=0;
        Model model[Count]{};
        uint64_t sampled=0;
        unsigned round=0;
        bool renewable=false, registryAsked=false;
        bool canRenew(uint64_t now) const {
            return renewable && (phase==Complete || phase==Missing) && round<rounds-1 &&
                   now>=sampled && now-sampled>=(phase==Missing?1000:ageMs);
        }
        bool live(uint64_t now) const { return phase==Complete && now>=sampled && now-sampled<ageMs; }
        const char *state(uint64_t now) const {
            if (phase==Running && !sent) return registryAsked?"registry":"domain";
            if (phase==Missing) return "missing";
            return phase==Idle?"idle":phase==Running?"running":phase==Stopped?"failed":
                   phase==Complete?(live(now)?"ready":canRenew(now)?"renew":"expired"):"offline";
        }
    } view{};
    bool running() const { return view.phase==Running; }
    uint32_t localPort() const { return client+view.round*stride; }
    bool ownsEndpoint(const QcomQrtr &q,uint32_t local) const {
        Endpoint current{};
        return bound && current.find(q,peer.node,local) && current==peer;
    }
    void domainClosed(bool clean) {
        view.renewable=clean && metadataClosed && (view.phase==Complete || view.phase==Missing) &&
                       view.round<rounds-1;
    }
    // Check the old and new identities before discarding any state. Only
    // the ADSP worker can start a new, explicitly requested round.
    bool renew(const QcomQrtr &q,uint32_t node,uint64_t now) {
        if (!view.canRenew(now)) return false;
        Endpoint current{};
        const auto next=view.round+1;
        if (!current.find(q,node,localPort()) || !(current==peer) || !freePorts(q,next)) {
            stop(Link); return false;
        }
        *this={};
        view.round=next;
        return true;
    }
    void lostDomain() { if (bound) stop(Protection); }
    // Only the manual metadata port. All lookup requests opted out
    // of updates, and no stream uses this port. Never retry a close
    // against a later endpoint or reuse a retired port for a new pass.
    template<class Send>
    void release(const QcomQrtr &q,Send send) {
        if (!view.registryAsked || retired ||
            (view.phase!=Complete && view.phase!=Stopped && view.phase!=Missing)) return;
        retired=true;
        if (!ownsEndpoint(q,localPort())) return;
        metadataClosed=sendClient(q,localPort(),0,nullptr,0,send)==QcomGlinkOk;
    }
    // Only the owner may consume this. Never put SUIDs in text or a sysctl.
    bool target(uint64_t now,unsigned kind,Target &out) const {
        out={};
        if (!view.live(now) || kind>=Count || !(view.eligible&(1u<<kind))) return false;
        out=candidate(kind);
        return out.validProfile();
    }
    void interrupt() {
        if (bound) stop(Link);
        else view={};
    }
    void notice(uint32_t service,uint32_t instance,uint32_t node,uint32_t port,int added) {
        if (!bound) return;
        const bool same=node==peer.node && port==peer.port;
        if ((same && (!added || service!=QSH_SNS_CLIENT_SVC_ID || instance!=peer.instance)) ||
            (!same && added && service==QSH_SNS_CLIENT_SVC_ID)) stop(Link);
    }

    // The client ID is mandatory on reports, optional on responses.
    // Once known, it must agree across both. No response,
    // unsupported jumbo or malformed data can advance the next lookup.
    void receive(uint64_t now,uint32_t node,uint32_t port,const uint8_t *data,unsigned bytes) {
        if (!running() || !waiting || node!=peer.node || port!=peer.port || !inTime(now)) return;
        Message message{};
        if (!Message::parse(data,bytes,view.sent?view.sent:registryTx,message)) { stop(Invalid); return; }
        if (message.identified) {
            if (identified && message.client!=clientId) { stop(WrongClient); return; }
            identified=true;
            clientId=message.client;
        }
        if (message.reply) {
            if (reply) { stop(Invalid); return; }
            reply=true;
        } else if (!view.sent) {
            Registry next=registry;
            bool found=reported;
            const bool ok=events(message,lookup,[&](const Event &event) {
                if (event.id==legacyLookupDone) return !event.length;
                if (found || !next.parse(event)) return false;
                found=true;
                return true;
            });
            if (!ok) { stop(Invalid); return; }
            registry=next;
            reported=found;
        } else {
            // The lookup service may finish discovery after this client
            // has advanced to the sensor's attribute request. A standalone
            // DONE for the lookup SUID is not a proximity sample or a reply.
            if (attributes && events(message,lookup,[](const Event &event) {
                    return event.id==legacyLookupDone && !event.length;
                })) return;
            // Parse into scratch copies. Reject the whole packet, including
            // earlier events, on a duplicate field or source mismatch.
            auto nextId=identity;
            auto nextAttr=attr;
            bool found=reported;
            const QshSuid source=attributes?identity.sensor:lookup;
            const bool ok=events(message,source,[&](const Event &event) {
                if (attributes) {
                    if (!nextAttr.parse(event,index)) return false;
                    found=nextAttr.complete();
                    return true;
                }
                if (event.id==legacyLookupDone) return !event.length;
                if (found || !nextId.parse(event,index)) return false;
                found=true;
                return true;
            });
            if (!ok) { stop(Invalid); return; }
            identity=nextId;
            attr=nextAttr;
            reported=found;
        }
        // Never submit GLINK or QRTR work inside a receive callback.
    }

    // Called from one ADSP thread after the PMIC client. Passive while not
    // requested. A battery refresh, lost doorbell or conflicting client
    // ends an active pass. Never reuse the port after a partial transaction.
    template<class Send>
    View poll(const QcomQrtr *router,uint32_t adspNode,uint64_t now,bool healthy,bool window,bool request,
              bool domainReady,Send send) {
        if (view.phase==Stopped) return view;
        Endpoint provider{};
        if (!healthy || !router || !provider.find(*router,adspNode,localPort())) {
            if (bound) stop(Link);
            else view={};
            return view;
        }
        if (bound && !(provider==peer)) { stop(Link); return view; }
        if (view.phase==Complete || view.phase==Missing) {
            if (now<last) stop(Timeout);
            else last=now;
            return view;
        }
        if (!bound) {
            view.phase=Idle;
            // A lost scheduling window before submission has no side effects.
            if (!request || !window) return view;
            peer=provider;
            bound=true;
            start=last=now;
            view.phase=Running;
        }
        if (!window) { stop(Link); return view; }
        if (!inTime(now)) return view;
        // The registration and first UP share the original four-second
        // budget. Never submit a lookup before this client's UP.
        if (!domainReady) {
            if (view.registryAsked) stop(Protection);
            return view;
        }
        if (waiting) {
            if (!reply || !reported) return view;
            waiting=false;
            if (!view.sent) {
                if (!registry.count) {
                    // Explicit empty lookup. Do not claim six missing
                    // devices. Close both clients before any manual renewal.
                    view.phase=Missing;
                    view.sampled=now;
                    return view;
                }
            } else if (identity.present && !attributes) {
                if (registry.contains(identity.sensor)) { stop(Collision); return view; }
                for (unsigned i=0;i<index;++i) {
                    if (qsh_suid_eq(known[i],identity.sensor)) { stop(Collision); return view; }
                }
                known[index]=identity.sensor;
                attributes=true;
            } else {
                const unsigned bit=1u<<index;
                if (attributes) {
                    view.present|=bit;
                    if (attr.available) view.available|=bit;
                    if (attr.physical) view.physical|=bit;
                    if (attr.incompatible) view.incompatible|=bit;
                    if (attr.hasDri()) view.driKnown|=bit;
                    if (attr.dri) view.dri|=bit;
                    if (attr.hwZero && attr.bodyZero) view.primary|=bit;
                    if (attr.mode==0) view.continuous|=bit;
                    if (attr.mode==1) view.onChange|=bit;
                    if (attr.mode==0) rates[index]=attr.rate;
                    view.model[index]=attr.model;
                }
                view.done|=bit;
                identity={}; attr={}; attributes=false;
                if (++index==Count) {
                    view.sampled=now;
                    view.phase=Complete;
                    for (unsigned k=0;k<Count;++k)
                        if (candidate(k).validProfile()) view.eligible|=1u<<k;
                    return view;
                }
            }
        }
        Packet p{};
        const bool first=!view.registryAsked;
        if (view.sent>=Count*2 || !(first?p.makeRegistry():
            p.make(uint16_t(view.sent+1),index,attributes?&identity.sensor:nullptr))) {
            stop(Invalid); return view;
        }
        // The 4 s overall limit does not move. Start the per-reply timer
        // only after the FIFO accepted DATA. On Again there is no DATA
        // and no reply to match yet, so retry exactly the same transaction.
        const int rc=sendClient(*router,localPort(),peer.port,p.data,p.size,send);
        if (rc==QcomGlinkAgain) return view;
        if (rc!=QcomGlinkOk) { stop(Refused); return view; }
        if (first) view.registryAsked=true;
        else ++view.sent;
        sentAt=now;
        waiting=true;
        reply=reported=false;
        return view;
    }

private:
    struct Endpoint {
        uint32_t node=0,port=0,instance=0;
        bool operator==(const Endpoint &e) const {
            return node==e.node && port==e.port && instance==e.instance;
        }
        bool find(const QcomQrtr &q,uint32_t expected,uint32_t local) {
            if (!q.send || !q.hello_sent || !q.hello_received || q.remote_node!=expected ||
                !expected || expected==q.local_node || expected==QCOM_QRTR_NODE_BROADCAST ||
                // A saturated registry cannot rule out a second SSC that
                // was dropped by the underlying fixed-size service table.
                q.remote_count>=QCOM_QRTR_MAX_REMOTE || q.local_count>QCOM_QRTR_MAX_LOCAL) return false;
            for (uint32_t i=0;i<q.local_count;++i) if (q.local[i].port==local) return false;
            for (uint32_t i=0;i<q.remote_count;++i) {
                const auto &r=q.remote[i];
                if (r.service!=QSH_SNS_CLIENT_SVC_ID) continue;
                // QRTR packs the service index above the version byte.
                if (port || r.node!=expected || !r.port || r.port>=QCOM_QRTR_PORT_CTRL ||
                    (r.instance&0xffu)!=serviceVersion) return false;
                node=r.node; port=r.port; instance=r.instance;
            }
            for (uint32_t i=0;i<q.remote_count;++i) {
                const auto &r=q.remote[i];
                if (r.node==node && r.port==port && r.service!=QSH_SNS_CLIENT_SVC_ID) return false;
            }
            return port!=0;
        }
    } peer{};
    bool bound=false, waiting=false, attributes=false, reply=false, reported=false, identified=false, retired=false;
    bool metadataClosed=false;
    unsigned index=0;
    uint64_t start=0,last=0,sentAt=0,clientId=0;
    Identity identity{};
    Registry registry{};
    Attributes attr{};
    QshSuid known[Count]{};
    uint32_t rates[Count]{};
    Target candidate(unsigned k) const {
        const unsigned mode=k==Light || k==Proximity ? view.onChange : view.continuous;
        if (!(mode & view.primary & view.available & view.physical & view.present & (1u<<k))) return {};
        if (view.incompatible&(1u<<k)) return {};
        // STK3A7x in the NX registry uses polling for ambient light
        // and a data-ready interrupt for proximity. Reject conflicts.
        if (k<=Proximity && (view.driKnown&(1u<<k)) &&
            bool(view.dri&(1u<<k))!=(k==Proximity)) return {};
        // Both motion functions share a chip on the reviewed boards. A
        // disagreement is evidence that the defaults do not identify it.
        if ((k==Accel || k==Gyro) && (view.present&0x0c)==0x0c &&
            view.model[Accel]!=view.model[Gyro]) return {};
        return {known[k],k,view.model[k],peer.node,peer.port,rates[k]};
    }
    void stop(Error error) {
        if (view.phase==Stopped) return;
        const auto sent=view.sent;
        const auto asked=view.registryAsked;
        const auto round=view.round;
        view={};
        view.phase=Stopped;
        view.round=round;
        view.registryAsked=asked;
        view.error=error;
        view.sent=sent;
        waiting=false;
    }
    bool inTime(uint64_t now) {
        if (now<last || now-start>=budgetMs || (waiting && now-sentAt>=replyMs)) {
            stop(Timeout); return false;
        }
        last=now;
        return true;
    }
};
} // namespace nx_qsh
