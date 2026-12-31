// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J adsps.jsn, not the charger_pd listener. One local client for
// the lifetime of this manual discovery and its limited sampling window.
#pragma once
#include "NxChargerPd.h"
#include "NxSensorBurst.h"

namespace nx_qsh {
template<class Listener,uint32_t first,bool survey>
class Notifier final {
    Listener listener{};
    typename Listener::Packet pending{};
    bool opened=false, sent=false, online=false, retired=false, invalid=false;
    uint64_t start=0;
    unsigned notices=0;
    uint32_t local=client;
    bool correctPeer(const QcomQrtr &q,uint32_t node,uint32_t port) const {
        if (!q.send || !q.hello_sent || !q.hello_received || q.remote_node!=node || !node ||
            node==q.local_node || node==QCOM_QRTR_NODE_BROADCAST || !port || port>=QCOM_QRTR_PORT_CTRL ||
            q.local_count>QCOM_QRTR_MAX_LOCAL || q.remote_count>=QCOM_QRTR_MAX_REMOTE) return false;
        for (unsigned i=0;i<q.local_count;++i) if (q.local[i].port==local) return false;
        unsigned count=0;
        for (unsigned i=0;i<q.remote_count;++i) {
            const auto &r=q.remote[i];
            const bool match=r.service==Listener::service && r.instance==Listener::instance;
            if (match!=(node==r.node && port==r.port)) return false;
            count+=unsigned(match);
        }
        return count==1;
    }
    // Keep a deferred REGISTER or ACK only on this owner, never in the
    // generic queue. Retry inside the original listener deadline.
    template<class Send>
    bool flush(const QcomQrtr &q,Send send) {
        const int rc=sendClient(q,local,listener.peerPort(),pending.data,pending.length,send);
        if (rc==QcomGlinkAgain) return true;
        if (rc!=QcomGlinkOk) { invalid=true; return false; }
        sent=true;
        pending={};
        return true;
    }

public:
    static constexpr uint32_t client=first;
    static_assert(survey ? client==Burst::firstPort+Count && Survey::stride>=Count+2 :
                  client>Survey::client+(Survey::rounds-1)*Survey::stride+Count+1 &&
                  client<QCOM_QRTR_PORT_CTRL);
    uint32_t localPort() const { return local; }
    enum State { Waiting, Up, Lost };
    bool active() const { return opened && !retired; }
    bool deferred() const { return active() && pending.length; }
    void interrupt() { invalid=true; retired=true; pending={}; listener.stop(); }
    template<class Send>
    bool begin(const QcomQrtr &q,uint32_t node,uint32_t port,uint64_t now,Send send,unsigned round=0) {
        if (opened || retired || invalid || (survey ? !Survey::freePorts(q,round) : round!=0)) return false;
        local=client+round*Survey::stride;
        if (!correctPeer(q,node,port)) return false;
        if (!listener.begin(q,2,2,1,now,pending) || listener.peerNode()!=node ||
            listener.peerPort()!=port) return false;
        start=now;
        opened=true;
        if (!flush(q,send)) { interrupt(); return false; }
        return true;
    }
    // Handle only replies to this round's sensor domain port.
    // Never enqueue an acknowledgement recursively from a data callback.
    void receive(uint64_t now,uint32_t node,uint32_t port,const uint8_t *p,uint32_t bytes) {
        if (!active() || invalid || node!=listener.peerNode() || port!=listener.peerPort()) return;
        // A reply to an indication ACK cannot be valid while that ACK
        // is still in our local outbox. REGISTER itself may reply late.
        if (!sent || (pending.length && p && bytes>=QCOM_QMI_HEADER && p[0]==QCOM_QMI_RESPONSE &&
            p[3]==0x23 && !p[4])) { invalid=true; return; }
        typename Listener::Packet ack{};
        if (!listener.receive(now,node,port,p,bytes,ack)) { invalid=true; return; }
        if (ack.length) {
            if (++notices>8) { invalid=true; return; }
            if (pending.length) {
                if (pending.length!=ack.length) { invalid=true; return; }
                for (unsigned i=0;i<ack.length;++i)
                    if (pending.data[i]!=ack.data[i]) { invalid=true; return; }
            }
            pending=ack;
        }
    }
    // UP must be for the same domain, peer and transaction. An outage
    // between two polls invalidates all previously discovered SUIDs.
    template<class Send>
    State step(const QcomQrtr &q,uint64_t now,bool room,Send send) {
        if (!active() || invalid || !correctPeer(q,listener.peerNode(),listener.peerPort())) return Lost;
        const bool ready=listener.ready(now);
        if (listener.failed() || now<start || (!online && now-start>=Listener::responseMs)) return Lost;
        if (pending.length && room && !flush(q,send)) return Lost;
        if (invalid || listener.failed() || listener.outages() || (online && !ready)) return Lost;
        if (ready) online=true;
        return online?Up:Waiting;
    }
    uint32_t observation() const {
        return active() && sent && !invalid && !pending.length && !listener.outages() ?
               listener.observation() : 0;
    }
    // The QRTR port is never reused. DEL_CLIENT is best effort and is not
    // a positive receipt for a stream disable or the notifier's shutdown.
    template<class Send>
    bool end(const QcomQrtr &q,Send send) {
        const bool close=active() && sent && correctPeer(q,listener.peerNode(),listener.peerPort());
        const bool clean=close && (online || (!survey && observation())) && !invalid && !pending.length &&
                         !listener.failed() && !listener.outages() && !listener.ackOutstanding();
        interrupt();
        return close && sendClient(q,local,0,nullptr,0,send)==QcomGlinkOk && clean;
    }
};
using SensorDomain=Notifier<nx_battery::SensorPd,0x5209,true>;
} // namespace nx_qsh
