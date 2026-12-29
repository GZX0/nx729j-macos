// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J adsps.jsn, not the charger_pd listener. One local client for
// the lifetime of this manual discovery and its limited sampling window.
#pragma once
#include "NxChargerPd.h"
#include "NxSensorBurst.h"

namespace nx_qsh {
class SensorDomain final {
    using Listener=nx_battery::SensorPd;
    Listener listener{};
    Listener::Packet pending{};
    bool opened=false, online=false, retired=false, invalid=false;
    uint64_t start=0;
    unsigned notices=0;
    bool correctPeer(const QcomQrtr &q,uint32_t node,uint32_t port) const {
        if (!q.send || !q.hello_sent || !q.hello_received || q.remote_node!=node || !node ||
            node==q.local_node || node==QCOM_QRTR_NODE_BROADCAST || !port || port>=QCOM_QRTR_PORT_CTRL ||
            q.local_count>QCOM_QRTR_MAX_LOCAL || q.remote_count>=QCOM_QRTR_MAX_REMOTE) return false;
        for (unsigned i=0;i<q.local_count;++i) if (q.local[i].port==client) return false;
        unsigned count=0;
        for (unsigned i=0;i<q.remote_count;++i) {
            const auto &r=q.remote[i];
            const bool match=r.service==Listener::service && r.instance==Listener::instance;
            if (match!=(node==r.node && port==r.port)) return false;
            count+=unsigned(match);
        }
        return count==1;
    }
    bool send(QcomQrtr &q,const Listener::Packet &p) const {
        return !qcom_qrtr_send_data(&q,client,listener.peerNode(),listener.peerPort(),p.data,p.length);
    }

public:
    static constexpr uint32_t client=0x5209;
    static_assert(client>=Burst::firstPort+Count);
    enum State { Waiting, Up, Lost };
    bool active() const { return opened && !retired; }
    void interrupt() { invalid=true; retired=true; pending={}; listener.stop(); }
    bool begin(QcomQrtr &q,uint32_t node,uint32_t port,uint64_t now) {
        if (opened || retired || invalid || !correctPeer(q,node,port)) return false;
        Listener::Packet packet{};
        if (!listener.begin(q,2,2,1,now,packet) || listener.peerNode()!=node ||
            listener.peerPort()!=port) return false;
        start=now;
        opened=true;
        if (!send(q,packet)) { interrupt(); return false; }
        return true;
    }
    // Handle only replies to 0x5209. Delivery is on the ADSP thread.
    // Never enqueue an acknowledgement recursively from a data callback.
    void receive(uint64_t now,uint32_t node,uint32_t port,const uint8_t *p,uint32_t bytes) {
        if (!active() || invalid || node!=listener.peerNode() || port!=listener.peerPort()) return;
        // A reply to an indication ACK cannot be valid while that ACK
        // is still in our local outbox. REGISTER itself may reply late.
        if (pending.length && p && bytes>=QCOM_QMI_HEADER && p[0]==QCOM_QMI_RESPONSE &&
            p[3]==0x23 && !p[4]) { invalid=true; return; }
        Listener::Packet ack{};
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
    State step(QcomQrtr &q,uint64_t now,bool room) {
        if (!active() || invalid || !correctPeer(q,listener.peerNode(),listener.peerPort())) return Lost;
        const bool ready=listener.ready(now);
        if (listener.failed() || now<start || (!online && now-start>=Listener::responseMs)) return Lost;
        if (pending.length && room) {
            const auto ack=pending;
            pending={};
            if (!send(q,ack)) { invalid=true; return Lost; }
        }
        if (invalid || listener.failed() || listener.outages() || (online && !ready)) return Lost;
        if (ready) online=true;
        return online?Up:Waiting;
    }
    // The QRTR port is never reused. DEL_CLIENT is best effort and is not
    // a positive receipt for a stream disable or the notifier's shutdown.
    void end(QcomQrtr &q) {
        const bool close=active() && correctPeer(q,listener.peerNode(),listener.peerPort());
        interrupt();
        if (!close) return;
        uint8_t packet[64]{};
        const auto n=qcom_qrtr_pack_client(&q,packet,sizeof packet,client,0,nullptr,0);
        if (n) (void)q.send(q.send_context,packet,n);
    }
};
} // namespace nx_qsh
