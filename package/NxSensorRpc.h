// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J A17 sensor PD, private host buffers only. This codec neither
// creates mappings nor starts a DSP. Mapping evidence must come from the
// current owner, never from the read-only boot snapshot alone.
#pragma once
#include "NxSensorFiles.h"
#include "NxSensorRoutes.h"

namespace nx_rpc {
constexpr uint32_t tail=484, page=4096, align=128;
constexpr uint32_t argsAt(unsigned n) { return (40u*n+tail+align-1u)&~(align-1u); }
static_assert(sizeof(QcomFastrpcMsg)==40 && sizeof(QcomFastrpcRemoteBuf)==16 &&
              sizeof(QcomFastrpcInvokeBuf)==8 && sizeof(QcomFastrpcPhyPage)==16 &&
              argsAt(1)==640 && argsAt(4)==768,"frpc-adsprpc.ko metadata");

struct Lease {
    nx_soc::Identity id{};
    uint64_t generation=0;     // changes on loss of domain, link, session or DMA ownership
    uint32_t iova=0;           // translated 32-bit address inside the DT pool
    uint32_t process=0, thread=0;
    unsigned group=0, slot=0;
    bool assigned=false, exclusive=false, coherent=false, domainUp=false, linkUp=false;
    bool valid(const Snapshot &live) const {
        if (!id.mtp() || !generation || group>=5 || slot>=1024 ||
            !process || !thread || (process|thread)>=0x40000000u ||
            !assigned || !exclusive || !coherent || !domainUp || !linkUp ||
            (iova&(page-1)) || iova<0x60000000 || iova>0xf8000000u-FLIS_HEAP_MIN_BYTES ||
            live.partial || !(live.sameBank&(1u<<group))) return false;
        const unsigned mask=7u<<(3*group);
        return (live.active&mask)==mask &&
            !((live.inactive|live.bypass|live.fault|live.multiple|live.staged|live.wide|live.peer)&mask);
    }
    bool same(const Lease &x) const {
        return generation==x.generation && id.same(x.id) && iova==x.iova &&
               group==x.group && process==x.process && thread==x.thread && slot==x.slot;
    }
    // The A17 driver uses the low four bits of the first IOMMU stream.
    // These are 3..7 for DT clients 10..14, not the SMMU bank number.
    uint64_t address() const { return (uint64_t(3u+group)<<32)|iova; }
};

enum class Phase : uint8_t { Idle, Attach, Init2, Open, Register, Next2, Stopped };
enum class Event : uint8_t { Denied, Ready, Submitted, Waiting, NotOurs, Progress, Complete, Stopped, NeedWindow };

// Exactly one call in flight and one local heap per session. Allocate a
// nonoverlapping sequence interval in the owning transport. After stop,
// create a fresh object only after the owner has retired the old context.
class Session {
    Lease lease{};
    Phase phase=Phase::Idle;
    uint32_t sequence=0, lastSequence=0, registration=0, resultAt=0;
    uint32_t reverseCtx=0, replyBytes=0;
    int32_t reverseResult=-1;       // Android's first next2 has no prior result
    uint64_t expected=0, lastNow=0, expires=0;
    unsigned early=0;
    bool prepared=false, waiting=false, unresolved=false, reversePending=false;
    uint8_t *scratch=nullptr;
    nx_ssc::Files files{};
    QcomFastrpcMsg tx{};
    static void clear(uint8_t *where,unsigned n) {
        for (unsigned i=0;i<n;++i) where[i]=0;
    }
    Event stop() {
        unresolved=unresolved || waiting;
        prepared=waiting=false;
        expected=0;
        phase=Phase::Stopped;
        files.close();
        scratch=nullptr;
        tx={};
        return Event::Stopped;
    }
    // Byte layout follows the vendor arrays of remote buffers, invoke
    // indices, then pages. No host virtual or physical address on the wire.
    void arg(unsigned n,unsigned i,uint32_t at,uint32_t length) {
        auto *buf=scratch+16*i;
        auto *list=scratch+16*n+8*i;
        auto *pg=scratch+24*n+16*i;
        qcom_flis_w32(list+4,i);
        if (!length) return;
        const uint64_t start=lease.address()+at;
        qcom_flis_w64(buf,start);
        qcom_flis_w64(buf+8,length);
        qcom_flis_w32(list,1);
        qcom_flis_w64(pg,start&~uint64_t(page-1));
        qcom_flis_w64(pg+8,((at&(page-1))+length+page-1)&~(page-1));
    }
    void build() {
        clear(scratch,page);
        const uint32_t a=argsAt(4);
        resultAt=0;
        tx={};
        tx.client_id=phase==Phase::Attach ? 0 : int32_t(lease.process);
        tx.tid=int32_t(lease.thread);
        expected=(uint64_t(sequence)<<16)|(uint64_t(lease.slot)<<6)|QCOM_FASTRPC_PD_SENSORS;
        tx.ctx=expected;
        tx.addr=lease.address();
        tx.size=page;
        if (phase==Phase::Attach) {
            tx.handle=1;
            tx.sc=QCOM_FASTRPC_SCALARS(0,1,0);
            arg(1,0,argsAt(1),4);
            qcom_flis_w32(scratch+argsAt(1),lease.process);
        } else if (phase==Phase::Init2) {
            tx.handle=3;
            tx.sc=QCOM_FASTRPC_SCALARS(3,0,0);
        } else if (phase==Phase::Open) {
            constexpr char name[]="adsp_default_listener";
            tx.handle=0;
            tx.sc=QCOM_FASTRPC_SCALARS(0,2,2);
            arg(4,0,a,8);
            arg(4,1,a+align,sizeof name);
            arg(4,2,a+2*align,8);
            arg(4,3,a+3*align,64);
            qcom_flis_w32(scratch+a,sizeof name);
            qcom_flis_w32(scratch+a+4,64);
            for (unsigned i=0;i<sizeof name;++i) scratch[a+align+i]=uint8_t(name[i]);
            resultAt=a+2*align;
            qcom_flis_w32(scratch+resultAt+4,UINT32_MAX);
        } else if (phase==Phase::Register) {
            tx.handle=registration;
            tx.sc=QCOM_FASTRPC_SCALARS(0,0,0);
        } else {
            tx.handle=3;
            tx.sc=QCOM_FASTRPC_SCALARS(4,2,2);
            arg(4,0,a,16);
            arg(4,1,FLIS_PREV_OFF,replyBytes);
            arg(4,2,a+align,16);
            arg(4,3,FLIS_IN_OFF,FLIS_IN_CAP);
            qcom_flis_w32(scratch+a,reverseCtx);
            qcom_flis_w32(scratch+a+4,uint32_t(reverseResult));
            qcom_flis_w32(scratch+a+8,replyBytes);
            qcom_flis_w32(scratch+a+12,FLIS_IN_CAP);
            resultAt=a+align;
            qcom_flis_w32(scratch+resultAt+12,UINT32_MAX);
            clear(scratch+FLIS_IN_OFF,FLIS_IN_CAP);
            clear(scratch+FLIS_PREV_OFF+replyBytes,FLIS_PREV_CAP-replyBytes);
        }
    }
    bool current(const Lease &in,const Snapshot &routes,uint64_t now) {
        if (!lease.same(in) || !in.valid(routes) || now<lastNow || now>=expires) return false;
        lastNow=now;
        return true;
    }
    static bool separate(const void *a,size_t n,const void *b,size_t m) {
        const auto x=reinterpret_cast<uintptr_t>(a), y=reinterpret_cast<uintptr_t>(b);
        return n<=UINTPTR_MAX-x && m<=UINTPTR_MAX-y && (x+n<=y || y+m<=x);
    }
public:
    Session()=default;
    Session(const Session &)=delete;
    Session &operator=(const Session &)=delete;
    Phase state() const { return phase; }
    // A next2 completion normally hands back a new reverse request. Even
    // without an AP submission in flight, its reply is still owed. A busy
    // transport, failed invoke or timeout cannot acknowledge that reply.
    bool invokeOutstanding() const { return waiting || unresolved; }
    bool replyPending() const { return reversePending; }
    bool outstanding() const { return invokeOutstanding() || replyPending(); }
    // A finite owner-supplied observation window. This host model never
    // releases DMA on timeout, or grants ownership based on a packet.
    bool begin(const Lease &in,const Snapshot &routes,uint8_t *catalog,size_t length,nx_ssc::Sha256 sha,
               uint8_t *local,size_t bytes,uint32_t first,uint32_t last,uint64_t now,uint64_t until) {
        if (phase!=Phase::Idle || !in.valid(routes) || !local || !catalog || bytes!=FLIS_HEAP_MIN_BYTES ||
            !first || last<first || last-first<5 || now>=until ||
            !separate(local,bytes,this,sizeof *this) || !separate(catalog,length,this,sizeof *this) ||
            !separate(local,bytes,catalog,length) || !files.mount(in.id,catalog,length,sha)) return false;
        lease=in;
        sequence=first; lastSequence=last; lastNow=now; expires=until;
        scratch=local;
        clear(local,FLIS_HEAP_MIN_BYTES);
        phase=Phase::Attach;
        return true;
    }
    Event prepare(const Lease &in,const Snapshot &routes,uint64_t now,QcomFastrpcMsg &message) {
        message={};
        if (phase==Phase::Idle || phase==Phase::Stopped) return Event::Denied;
        if (!current(in,routes,now)) return stop();
        if (!sequence) return Event::NeedWindow;
        if (waiting) return Event::Waiting;
        if (!prepared) { build(); prepared=true; }
        message=tx;
        return Event::Ready;
    }
    // Only valid after transport acceptance. A busy transport can fetch the
    // same prepared frame again without allocating another context.
    Event submitted(const Lease &in,const Snapshot &routes,uint64_t now,uint64_t ctx) {
        if (!prepared || ctx!=expected || waiting) return Event::Denied;
        prepared=false;
        waiting=true;
        early=0;
        // A transport acceptance is a lifetime boundary. If ownership
        // changed since prepare, quarantine even though no response arrived.
        if (!current(in,routes,now)) return stop();
        return Event::Submitted;
    }
    Event poll(const Lease &in,const Snapshot &routes,uint64_t now) {
        if (phase==Phase::Idle || phase==Phase::Stopped) return Event::Denied;
        if (!current(in,routes,now)) return stop();
        if (!sequence) return Event::NeedWindow;
        return waiting ? Event::Waiting : Event::Ready;
    }
    // The caller must reserve fresh sequence numbers in the same transport.
    // Never restart the listener, dispatch a request twice or reuse a context
    // to carry the reply when the finite initial interval runs out.
    Event extend(const Lease &in,const Snapshot &routes,uint64_t now,uint32_t first,uint32_t last) {
        if (phase!=Phase::Next2 || sequence || prepared || waiting || !reversePending) return Event::Denied;
        if (!current(in,routes,now)) return stop();
        if (first<=lastSequence || last<first) return Event::Denied;
        sequence=first;
        lastSequence=last;
        return Event::Ready;
    }
    Event cancel() { return stop(); }
    Event receive(const Lease &in,const Snapshot &routes,uint64_t now,const uint8_t *p,size_t size) {
        if (phase==Phase::Idle || phase==Phase::Stopped) return Event::Denied;
        if (!current(in,routes,now)) return stop();
        if (!waiting || !p || size<8 || qcom_flis_r64(p)!=expected) return Event::NotOurs;
        // 8-byte signals and the separate PD status channel never count as
        // an invoke reply. The packed 12-byte tablet reply is insufficient.
        if (size!=16 && size!=24) return stop();
        const uint32_t flags=size==24 ? qcom_flis_r32(p+12) : 0;
        if (size==24 && qcom_flis_r32(p+20)!=2) return stop();
        if (flags==1 || flags==2) {
            if (++early>4) return stop();
            return Event::Progress;
        }
        if (flags!=0 && flags!=3) return stop();
        waiting=false;
        if (qcom_flis_r32(p+8)) return stop();
        if (phase==Phase::Attach) phase=Phase::Init2;
        else if (phase==Phase::Init2) phase=Phase::Open;
        else if (phase==Phase::Open) {
            registration=qcom_flis_r32(scratch+resultAt);
            if (registration<4 || registration==UINT32_MAX || qcom_flis_r32(scratch+resultAt+4)) return stop();
            phase=Phase::Register;
        } else if (phase==Phase::Register) phase=Phase::Next2;
        else if (phase==Phase::Next2) {
            // The old bidirectional call completed. Its next request may
            // be malformed or need an error-only response. In either case
            // do not retire the listener as if it had no outstanding work.
            reversePending=true;
            const uint8_t *descriptor=scratch+resultAt;
            reverseCtx=qcom_flis_r32(descriptor);
            const uint32_t handle=qcom_flis_r32(descriptor+4), sc=qcom_flis_r32(descriptor+8);
            const uint32_t n=qcom_flis_r32(descriptor+12);
            if (n>FLIS_IN_CAP) return stop();
            reverseResult=files.dispatch(in.id,in.domainUp,scratch,FLIS_HEAP_MIN_BYTES,handle,sc,n,replyBytes);
            if (replyBytes>FLIS_PREV_CAP) return stop();
        } else return stop();
        sequence=sequence==lastSequence ? 0 : sequence+1;
        expected=0;
        if (!sequence && lastSequence==UINT32_MAX) return stop();
        return sequence ? Event::Complete : Event::NeedWindow;
    }
};
} // namespace nx_rpc
