// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J APPS DRV2. Command database addresses, not CPU addresses.
// No mapped registers, command execution entry point or implicit AP floor.
#pragma once
#include "NxAdspBandwidth.h"

namespace nx_adsp {
class Requests {
    using BW = Bandwidth;
    using State = ProxyChange::State;
public:
    // v6.18.66 tcs.h, bcm-voter.c, rpmh.c and rpmh-rsc.c. For active
    // rpmh_write_batch only the last BCM in a VCD requests a response.
    // The synchronous rail helper in QcomRpmh.c requests replies for all
    // commands and is unsuitable for a BCM batch. This is NOT the
    // RSC_DRV_CMD_WAIT_FOR_CMPL register (a separate sequencing policy).
    static constexpr uint32_t commit=1u<<30, valid=1u<<29;
    struct Command {
        uint32_t address, value, old;
        bool response;
        uint32_t message() const { return response ? 0x10108u : 0x10008u; }
    };
    struct Packet {
        Command command[BW::capacity]{};
        unsigned count=0, replies=0;
        bool add(uint32_t addr,uint32_t after,uint32_t before,bool reply) {
            if (count==BW::capacity) return false;
            if (reply) replies|=1u<<count;
            command[count++]={addr,after,before,reply};
            return true;
        }
    };
    // An absent baseline permits only a shape check. Never return command
    // data from this path. PreviewOnly does not authorize a physical send.
    static int preview(const Plan &p,unsigned clients,BW &out) {
        const int rc=out.preview(p,clients);
        if (rc) return rc;
        for (unsigned i=0;i<out.batches;++i) {
            Packet packet{};
            if (!encode(p,out,nullptr,i,packet)) { out={}; return BW::Invalid; }
        }
        return BW::Ok;
    }
    // Assemble both halves together from the same aggregate. Limit this
    // operation to acquisition OR release. Replacing one user by another
    // requires acquiring the new path before dropping the old one.
    int prepare(const Plan &p,State from,State to,const ProxyChange::Peers &peers,unsigned slots) {
        if (state!=Empty) return BW::Invalid;
        const bool acquiring=(to.paths&~from.paths) || (to.proxy && !from.proxy);
        const bool releasing=(from.paths&~to.paths) || (from.proxy && !to.proxy);
        if (acquiring==releasing || !slots || slots>BW::capacity) return BW::Invalid;
        ProxyChange next{},previous{};
        int rc=next.transition(p,from,to,peers,slots);
        if (rc) return rc;
        rc=previous.transition(p,to,from,peers,slots);
        if (rc) return rc;
        if (next.changed!=previous.changed || next.bandwidth.count!=previous.bandwidth.count ||
            next.bandwidth.batches!=previous.bandwidth.batches) return BW::Invalid;
        // qcom_pas_start: lpass -> proxy domains -> XO. Reverse at
        // handover. SCM requests can be nested while LPASS stays active.
        if ((!acquiring && !rails(p,next,false)) ||
            !paths(p,next.bandwidth,previous.bandwidth) ||
            (acquiring && !rails(p,next,true))) {
            count=0;
            return BW::Invalid;
        }
        state=Prepared;
        return BW::Ok;
    }

    enum Reply { NotQueued, Completed, Uncertain };
    enum Outcome { Empty, Prepared, Applying, Applied, Unchanged, RolledBack, Retain };
    unsigned size() const { return count; }
    Outcome outcome() const { return state; }

    // Caller owns the AP aggregate for the entire operation. It must
    // recheck this exact snapshot, owner, epoch, TCS1 and pending IRQs
    // inside submit as well. No partially queued packet may be called
    // NotQueued. Retain is terminal and cannot trigger a second attempt.
    template<class Current,class Send>
    Outcome apply(Current current,Send submit) {
        if (state!=Prepared) return state;
        state=Applying;
        unsigned done=0;
        while (done<count) {
            if (!current()) return state=done?Retain:Unchanged;
            const Reply rc=submit(static_cast<const Packet &>(packets[done]),false);
            if (rc==NotQueued) break;
            if (rc!=Completed || !current()) return state=Retain;
            ++done;
        }
        if (done==count) return state=Applied;
        if (!done) return state=Unchanged;
        while (done) {
            if (!current()) return state=Retain;
            const Packet &packet=packets[--done];
            // Preserve increasing VCD order and the commit bit within each
            // packet. Reverse only the order of fully completed packets.
            Packet undo{};
            for (unsigned i=0;i<packet.count;++i) {
                const auto &c=packet.command[i];
                if (!undo.add(c.address,c.old,c.value,c.response)) return state=Retain;
            }
            if (submit(static_cast<const Packet &>(undo),true)!=Completed || !current())
                return state=Retain;
        }
        return state=RolledBack;
    }
private:
    static constexpr unsigned limit=LinkCount+3;
    Packet packets[limit]{};
    unsigned count=0;
    Outcome state=Empty;
    static bool address(const uint32_t *addresses,unsigned n,unsigned i,unsigned kind) {
        if (i>=n || (addresses[i]>>16)!=kind || (addresses[i]&3)) return false;
        for (unsigned j=0;j<n;++j) if (i!=j && addresses[i]==addresses[j]) return false;
        return true;
    }
    static uint32_t data(const BW::Row &r) {
        return (r.commit?commit:0u) | ((r.x || r.y)?valid:0u) | (r.x<<14) | r.y;
    }
    static bool encode(const Plan &p,const BW &next,const BW *previous,unsigned batch,Packet &packet) {
        packet={};
        for (unsigned i=0;i<next.count;++i) {
            const auto &r=next.row[i];
            if (r.batch!=batch) continue;
            if (!address(p.linkAddress,LinkCount,r.link,nx_wcn::Bcm) ||
                r.commit!=(i+1==next.count || next.row[i+1].vcd!=r.vcd)) return false;
            const auto &old=previous?previous->row[i]:r;
            if (old.link!=r.link || old.vcd!=r.vcd || old.batch!=batch || old.commit!=r.commit ||
                !packet.add(p.linkAddress[r.link],data(r),data(old),r.commit)) return false;
        }
        return packet.count && (packet.replies&(1u<<(packet.count-1)));
    }
    bool paths(const Plan &p,const BW &next,const BW &previous) {
        for (unsigned i=0;i<next.batches;++i) {
            if (count>=limit || !encode(p,next,&previous,i,packets[count])) return false;
            ++count;
        }
        return true;
    }
    bool rails(const Plan &p,const ProxyChange &c,bool acquire) {
        // The two proxy domains are enabled in DT order. Never discard a
        // pre-existing nonzero client when releasing or rolling back.
        const int old[]={c.before.xo,c.before.lcx,c.before.lmx};
        const int next[]={c.after.xo,c.after.lcx,c.after.lmx};
        constexpr unsigned start[]={1,2,0}, stop[]={0,1,2};
        for (unsigned n=0;n<3;++n) {
            const unsigned i=acquire?start[n]:stop[n];
            if (!(c.changed&(1u<<i))) continue;
            if (count>=limit || !address(p.arcAddress,3,i,nx_wcn::Arc) ||
                old[i]<0 || next[i]<0 || (old[i]<next[i])!=acquire) return false;
            Packet &packet=packets[count++];
            packet={};
            if (!packet.add(p.arcAddress[i],uint32_t(next[i]),uint32_t(old[i]),true)) return false;
        }
        return true;
    }
};
} // namespace nx_adsp
