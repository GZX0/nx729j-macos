// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "NxSensorFiles.h"
#include "NxSensorRpc.h"

static nx_ssc::Files files;
extern "C" int nx_mount(const nx_soc::Identity *id,uint8_t *storage,size_t size,nx_ssc::Sha256 sha) {
    return files.mount(*id,storage,size,sha);
}
extern "C" void nx_close() { files.close(); }
extern "C" int32_t nx_dispatch(const nx_soc::Identity *id,int up,uint8_t *heap,size_t bytes,
                              uint32_t handle,uint32_t scalar,uint32_t request,uint32_t *out) {
    return files.dispatch(*id,up!=0,heap,bytes,handle,scalar,request,*out);
}
extern "C" int32_t old_dispatch(uint8_t *heap,uint32_t scalar,uint32_t request,uint32_t *out) {
    QcomFastrpcListener other{};
    qcom_flis_init(&other,nullptr,nullptr,nullptr,nullptr,nullptr,nullptr);
    return qcom_flis_dispatch(&other,heap,FLIS_H_APPS_STD,scalar,request,out);
}

// A single synchronous transport owner in the host fixture. No MMIO.
static nx_rpc::Lease ticket{};
static nx_rpc::Snapshot routes{};
static nx_rpc::Session *session=nullptr;
struct Storage { alignas(nx_rpc::Session) uint8_t bytes[sizeof(nx_rpc::Session)]; };
static Storage backing{};
void *operator new(size_t,Storage &s) noexcept { return s.bytes; }
extern "C" int rpc_begin(const nx_soc::Identity *id,uint8_t *data,size_t length,nx_ssc::Sha256 sha,
                         uint8_t *heap,unsigned group,uint32_t iova,uint32_t slot,uint32_t first,
                         uint32_t last,unsigned fault);
extern "C" void rpc_end();
extern "C" int rpc_tx(uint64_t now,QcomFastrpcMsg *m) { return int(session->prepare(ticket,routes,now,*m)); }
extern "C" int rpc_sent(uint64_t ctx) { return int(session->submitted(ticket,routes,20,ctx)); }
extern "C" int rpc_extend(uint64_t now,uint32_t first,uint32_t last) {
    return int(session->extend(ticket,routes,now,first,last));
}
extern "C" int rpc_pending() {
    return int(session->invokeOutstanding()) | (int(session->replyPending())<<1);
}
extern "C" int rpc_cancel() { return int(session->cancel()); }
extern "C" int rpc_rx(uint64_t now,const uint8_t *p,size_t n) { return int(session->receive(ticket,routes,now,p,n)); }
extern "C" int rpc_uncertain() { return session->outstanding(); }
extern "C" int rpc_poll(uint64_t now) { return int(session->poll(ticket,routes,now)); }
extern "C" void rpc_change(unsigned fault) {
    const unsigned bit=1u<<(ticket.group<5 ? 3*ticket.group : 0);
    switch (fault) {
        case 1: ++ticket.generation; break;
        case 2: ticket.iova+=4096; break;
        case 3: ++ticket.process; break;
        case 4: ++ticket.thread; break;
        case 5: ++ticket.slot; break;
        case 6: ++ticket.group; break;
        case 7: ticket.id.subtype=1; break;
        case 8: ticket.assigned=false; break;
        case 9: ticket.exclusive=false; break;
        case 10: ticket.coherent=false; break;
        case 11: ticket.domainUp=false; break;
        case 12: ticket.linkUp=false; break;
        case 13: routes.partial=true; break;
        case 14: routes.sameBank=0; break;
        case 15: routes.active^=bit; break;
        case 16: routes.inactive|=bit; break;
        case 17: routes.bypass|=bit; break;
        case 18: routes.fault|=bit; break;
        case 19: routes.multiple|=bit; break;
        case 20: routes.staged|=bit; break;
        case 21: routes.wide|=bit; break;
        case 22: routes.peer|=bit; break;
        case 23: ticket.generation=0; break;
        case 24: ticket.process=0; break;
        case 25: ticket.thread=0; break;
        case 26: ticket.thread|=0x40000000; break;
        default: break;
    }
}
extern "C" void rpc_end() {
    if (session) {
        session->cancel();
        session->~Session();
        session=nullptr;
    }
}
extern "C" int rpc_begin(const nx_soc::Identity *id,uint8_t *data,size_t length,nx_ssc::Sha256 sha,
                         uint8_t *heap,unsigned group,uint32_t iova,uint32_t slot,uint32_t first,
                         uint32_t last,unsigned fault) {
    rpc_end();
    session=new (backing) nx_rpc::Session;
    ticket={*id,19,iova,501,502,group,slot,true,true,true,true,true};
    routes={};
    routes.sameBank=31;
    routes.active=0x7fff;
    rpc_change(fault);
    return session->begin(ticket,routes,data,length,sha,heap,FLIS_HEAP_MIN_BYTES,first,last,10,1000);
}
