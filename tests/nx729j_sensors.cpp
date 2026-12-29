// SPDX-License-Identifier: BSD-2-Clause-Patent
// Real QRTR with two in-memory peers. No phone, register access, timer or kernel.
#include "../package/NxSensorBurst.h"
#include "nx729j_ssc_wire.h"

namespace {
using nx_qsh::Survey;
using namespace fake_ssc;
struct Rig {
    Survey s{};
    QcomQrtr ap{}, adsp{};
    uint64_t now=500;
    Bytes wire{};
    unsigned count=0,registries=0;
    bool reject=false,autoRegistry=true;
    static int toAdsp(void *arg,const uint8_t *data,uint32_t n) {
        auto &r=*static_cast<Rig *>(arg);
        return r.reject?-1:qcom_qrtr_receive(&r.adsp,data,n);
    }
    static int toHost(void *arg,const uint8_t *data,uint32_t n) {
        return qcom_qrtr_receive(&static_cast<Rig *>(arg)->ap,data,n);
    }
    static void requestSeen(void *arg,QcomQrtr *,uint32_t port,uint32_t from,uint32_t client,
                            const uint8_t *data,uint32_t n) {
        auto &r=*static_cast<Rig *>(arg);
        assert(port==24 && from==1 && client==0x5202);
        r.wire.n=0;
        r.wire.add(data,n);
        if (n>=7 && qsh_rd16(data+1)==256) {
            const auto expected=request(256,6);
            assert(expected.n==n && !memcmp(expected.data,data,n));
            ++r.registries;
        } else ++r.count;
    }
    static void receive(void *arg,QcomQrtr *,uint32_t port,uint32_t from,uint32_t client,
                        const uint8_t *data,uint32_t n) {
        auto &r=*static_cast<Rig *>(arg);
        assert(port==0x5202);
        r.s.receive(r.now,from,client,data,n);
    }
    static void notify(void *arg,QcomQrtr *,uint32_t id,uint32_t instance,uint32_t node,uint32_t port,int add) {
        static_cast<Rig *>(arg)->s.notice(id,instance,node,port,add);
    }
    Rig() {
        qcom_qrtr_init(&ap,1,toAdsp,this);
        qcom_qrtr_init(&adsp,2,toHost,this);
        qcom_qrtr_set_data_hook(&ap,receive,this);
        qcom_qrtr_set_service_hook(&ap,notify,this);
        adsp.hello_sent=1;
        qcom_qrtr_start(&ap);
        qcom_qrtr_start(&adsp);
        assert(ap.remote_node==2 && adsp.remote_node==1 && !ap.remote_count);
        assert(poll(true).phase==Survey::Offline);
        assert(!qcom_qrtr_add_service(&adsp,400,1,24,requestSeen,this));
        assert(poll().phase==Survey::Idle && !count);
    }
    Survey::View poll(bool request=false,bool window=true,bool online=true) {
        const auto before=registries;
        auto v=s.poll(&ap,2,now,online,window,request,true,[&](const uint8_t *p,uint32_t n) {
            return toAdsp(this,p,n)?QcomGlinkNotOpen:QcomGlinkOk;
        });
        if (autoRegistry && before!=registries) {
            assert(registries==1 && v.registryAsked && !v.sent && !count);
            send(ack(256)); send(report(lookup,768,registry()));
            return poll();
        }
        return v;
    }
    void send(const Bytes &b,unsigned port=24) {
        unsigned before=count;
        assert(!qcom_qrtr_send_data(&adsp,port,1,0x5202,b.data,b.n));
        assert(count==before); // no reentrant work from callback
    }
    void check(unsigned tx,unsigned kind,unsigned sensor=0) const {
        const auto expected=request(tx,kind,sensor);
        assert(count==tx && wire.n==expected.n && !memcmp(wire.data,expected.data,expected.n));
    }
    void stopped(Survey::Error code) {
        auto v=poll(true);
        assert(v.phase==Survey::Stopped && v.error==code && !v.live(now) && !v.done && !v.present);
        const unsigned was=count;
        send(ack(1)); poll(true);
        assert(count==was && s.view.error==code);
    }
    void answer(const Bytes &reply,bool first) {
        const unsigned before=count;
        Bytes ok=ack(count);
        now+=15;
        send(first?ok:reply);
        assert(poll().phase==Survey::Running && before==count);
        now+=25;
        send(first?reply:ok);
        poll();
    }
    void discover() {
        poll(true);
        for (unsigned k=0;k<6;++k) {
            answer(report(lookup,768,names(k,100+k)),true);
            answer(report(100+k,128,props(k,k<2)),true);
        }
        assert(s.view.eligible==63);
    }
};

void registryLookup() {
    for (unsigned i=0;i<17;++i) {
        Rig r; r.autoRegistry=false;
        auto v=r.poll(true);
        assert(!strcmp(v.state(r.now),"registry") && v.registryAsked && !v.sent &&
               !r.count && r.registries==1);
        Bytes data=registry();
        switch (i) {
            case 0: data=registry(0); break;
            case 1: data.blob(2,suid(0x901)); break;
            case 2: data.blob(2,suid(0x900)); break;
            case 3: data.blob(2,suid(lookup)); break;
            case 4: data=names(0,10); break;
            case 5: data.text(1,"registry"); break;
            case 6: data.blob(2,suid(0)); break;
            case 7: for (unsigned j=0;j<4;++j) data.blob(2,suid(200+j)); break;
            case 8: --data.n; break;
            case 9: r.send(ack(1)); r.stopped(Survey::Invalid); continue;
            case 10: r.send(ack(256)); r.now+=1000; r.stopped(Survey::Timeout); continue;
            case 11: r.send(report(0x901,768,data)); r.stopped(Survey::Invalid); continue;
            case 12: r.send(ack(256,99)); r.send(report(lookup,768,data)); r.stopped(Survey::WrongClient); continue;
            case 13: r.send(report(lookup,768,data)); break;
            case 14: r.send(report(lookup,769,{})); break;
            case 15: r.send(ack(256)); break;
            case 16: r.send(ack(256)); r.send(ack(256)); r.stopped(Survey::Invalid); continue;
        }
        r.send(report(lookup,768,data));
        if ((i>=2 && i<=8) || i==13) { r.stopped(Survey::Invalid); continue; }
        if (i!=15) {
            assert(!r.poll().sent && !r.count);
            r.send(ack(256));
        }
        v=r.poll();
        if (!i) {
            assert(v.phase==Survey::Missing && !v.sent && !v.done && !v.present && !r.count);
            assert(!v.live(r.now) && !v.canRenew(r.now+5000));
        } else {
            r.check(1,0);
            if (i==15) { r.send(ack(256)); r.stopped(Survey::Invalid); continue; }
            r.answer(report(lookup,768,names(0,i==1?0x901:0x900)),true);
            r.stopped(Survey::Collision);
        }
    }
}

void surveyAll() {
    for (unsigned bits=0;bits<64;++bits) {
        Rig r;
        assert(r.poll(true,false).phase==Survey::Idle && !r.count);
        assert(r.poll(true).phase==Survey::Running);
        unsigned n=0;
        for (unsigned k=0;k<6;++k) {
            const bool found=bool(bits&(1u<<k));
            r.check(++n,k);
            r.send(ack(n),33);
            r.s.receive(r.now,3,24,nullptr,0);
            r.answer(report(lookup,768,names(k,found?100+k:0)),k&1);
            if (found) {
                r.check(++n,k,100+k);
                r.answer(report(100+k,128,props(k,k<2,k!=3,k!=2)),!(k&1));
            }
        }
        const auto v=r.poll(true,false);
        assert(v.phase==Survey::Complete && v.sent==n && r.count==n && !v.error && v.live(r.now));
        assert(v.done==63 && v.present==bits && v.available==(bits&~8u) && v.physical==(bits&~4u));
        assert(v.continuous==(bits&60) && v.onChange==(bits&3));
        assert(v.primary==bits);
        assert(v.eligible==(bits&~12u));
        nx_qsh::Target target{};
        for (unsigned k=0;k<6;++k) {
            bool ok=r.s.target(r.now,k,target);
            assert(ok==bool(v.eligible&(1u<<k)));
            if (ok) assert(target.suid.low==100+k && target.rate==(k<2?0:0x41200000));
        }
        assert(!r.s.target(r.now+30000,0,target) && !target.validProfile());
        constexpr unsigned modelsExpected[]={1,1,2,2,4,5};
        for (unsigned k=0;k<6;++k)
            assert(unsigned(v.model[k])==((bits>>k)&1?modelsExpected[k]:0));
        assert(!v.live(v.sampled-1) && v.live(v.sampled+29999) && !v.live(v.sampled+30000));
        assert(!strcmp(v.state(v.sampled+30000),"expired"));
        r.now+=30001;
        assert(!r.poll(true).live(r.now) && r.count==n);
        r.s.notice(400,1,2,24,0);
        r.stopped(Survey::Link);
    }
}
void failures() {
    for (unsigned fault=0;fault<19;++fault) {
        Rig r;
        switch (fault) {
            case 0: r.ap.local_count=1; r.ap.local[0].port=0x5202; break;
            case 1: r.ap.remote[0].port=0; break;
            case 2: r.ap.remote[0].node=4; break;
            case 3: r.ap.remote[0].port=0xfffffffe; break;
            case 4: r.ap.remote[0].service=0x42; break;
            case 5: r.ap.remote_node=1; break;
            case 6: r.ap.hello_received=0; break;
            case 7: r.ap.hello_sent=0; break;
            case 8: r.ap.remote_count=QCOM_QRTR_MAX_REMOTE+1; break;
            case 9: r.ap.local_count=QCOM_QRTR_MAX_LOCAL+1; break;
            case 10: r.ap.send=nullptr; break;
            case 11: r.ap.remote[0].port=0xffffffff; break;
            case 12: assert(!qcom_qrtr_add_service(&r.adsp,400,2,25,nullptr,nullptr)); break;
            case 13: r.ap.remote_count=QCOM_QRTR_MAX_REMOTE; break;
            case 14: r.ap.remote[0].instance=0; break;
            case 15: r.ap.remote[0].instance=0x10102; break;
            case 16: r.ap.remote[0].instance=0x300; break;
            case 17: case 18:
                r.ap.remote_count=2;
                r.ap.remote[1]=r.ap.remote[0];
                r.ap.remote[fault-17].service=0x42;
                break;
        }
        assert(r.poll(true).phase==Survey::Offline && !r.registries && !r.count);
    }
    Rig numbered;
    numbered.ap.remote[0].instance=0x4a01;
    numbered.discover();
    assert(numbered.s.view.eligible==63);
    for (unsigned fault=0;fault<18;++fault) {
        Rig r;
        r.poll(true);
        r.check(1,0);
        Survey::Error code=Survey::Invalid;
        switch (fault) {
            case 0: r.send(ack(2)); break;
            case 1: r.send(ack(1,cookie,1)); break;
            case 2: r.send(ack(1,cookie,0,1)); break;
            case 3: r.send(ack(1)); r.send(ack(1)); break;
            case 4: r.send(ack(1)); r.send(report(lookup,768,names(0),99)); code=Survey::WrongClient; break;
            case 5: r.send(report(lookup,768,names(1))); break;
            case 6: r.send(report(2,768,names(0))); break;
            case 7: r.send(report(lookup,1025,names(0))); break;
            case 8: r.send(report(lookup,768,names(0,lookup))); break;
            case 9: r.now+=1000; r.send(ack(1)); code=Survey::Timeout; break;
            case 10: --r.now; code=Survey::Timeout; break;
            case 11: r.poll(false,false); code=Survey::Link; break;
            case 12: r.poll(false,true,false); code=Survey::Link; break;
            case 13: r.ap.remote[0].instance=3; code=Survey::Link; break;
            case 14: r.s.interrupt(); code=Survey::Link; break;
            case 15: assert(!qcom_qrtr_add_service(&r.adsp,400,1,25,nullptr,nullptr)); code=Survey::Link; break;
            case 16: r.s.notice(34,1,2,24,1); code=Survey::Link; break;
            case 17: r.send(report(lookup,769,names(0))); break;
        }
        r.stopped(code);
        assert(r.count==1);
    }
    Rig rejected;
    rejected.reject=true; rejected.poll(true);
    rejected.stopped(Survey::Refused);
    assert(!rejected.count);
    Rig collision;
    collision.poll(true);
    collision.answer(report(lookup,768,names(0,98)),true);
    collision.answer(report(98,128,props(0,1)),true);
    collision.answer(report(lookup,768,names(1,98)),true);
    collision.stopped(Survey::Collision);
    Rig slow;
    slow.poll(true);
    for (unsigned k=0;k<5;++k) {
        slow.now+=760;
        slow.send(ack(k+1,0)); slow.send(report(lookup,768,names(k))); slow.poll();
    }
    assert(slow.count==6 && slow.s.running());
    slow.now+=200;
    slow.stopped(Survey::Timeout);
}
void malformed() {
    using nx_qsh::Message;
    // A17 client ID is optional only on a response. An explicit zero
    // still identifies a client. A jumbo header cannot carry a short IND.
    {
        Bytes id{}, value{}, status{}, body{};
        id.fixed(0,8); value.fixed(1,2); value.byte(1); status.fixed(0,4);
        Message m{};
        auto parse=[&](const Bytes &raw) { return Message::parse(raw.data,raw.n,1,m); };
        body.tlv(2,status);
        assert(parse(qmi(2,1,32,body)) && m.reply && !m.identified);
        body.tlv(16,id);
        assert(parse(qmi(2,1,32,body)) && m.reply && m.identified && !m.client);
        body.tlv(17,status);
        assert(body.n==25 && parse(qmi(2,1,32,body)));
        body.byte(0);
        assert(!parse(qmi(2,1,32,body)));
        body={}; body.tlv(2,value);
        assert(!parse(qmi(4,0,33,body)) && !m.payload);
        body.tlv(1,id);
        assert(parse(qmi(4,0,33,body)) && m.identified && !m.client);
        assert(!parse(qmi(4,0,34,body)));
        body.tlv(1,id);
        assert(!parse(qmi(4,0,33,body)));
        Bytes data{}; data.n=1000;
        assert(ind(data).n==1023 && parse(ind(data)) && m.bytes==1000);
        data.byte(0);
        assert(!parse(ind(data)) && !m.payload);
    }
    for (unsigned reply=0;reply<2;++reply) {
        Bytes frame=reply?ack(1):report(lookup,768,names(0));
        Message m{};
        for (unsigned n=0;n<frame.n;++n)
            assert(!Message::parse(frame.data,n,1,m) && !m.payload);
        assert(Message::parse(frame.data,frame.n,1,m) && m.identified && m.client==cookie);
        auto reject=[&](Bytes value) {assert(!Message::parse(value.data,value.n,1,m) && !m.payload);};
        Bytes tmp=frame; tmp.data[3]++; reject(tmp);
        tmp=frame; tmp.data[7]++; reject(tmp);
        tmp=frame; tmp.data[8]++; reject(tmp);
        tmp=frame; tmp.data[5]++; reject(tmp);
        tmp=frame; tmp.byte(0); ++tmp.data[5]; reject(tmp);
        tmp=frame; tmp.add(frame.data+7,frame.n-7); tmp.data[5]=uint8_t(tmp.n-7); reject(tmp);
        if (!reply) { tmp=frame; --tmp.data[21]; reject(tmp); }
    }
    for (unsigned fault=0;fault<12;++fault) {
        Rig r;
        r.poll(true);
        r.answer(report(lookup,768,names(0,10)),true);
        r.check(2,0,10);
        Bytes p=props(0,1),pb{};
        unsigned msg=128;
        switch (fault) {
            case 0: p=props(1,1); break;
            case 1: p=props(0,3); break;
            case 2: p=props(0,1,2); break;
            case 3: p=props(0,1,1,2); break;
            case 4: { auto other=p; p.add(other.data,other.n); break; }
            case 5: msg=768; break;
            case 6: p.byte(0); break;
            case 7: --p.n; break;
            case 8: pb.blob(1,suid(10)); break;
            case 9: pb.blob(2,event(128,p)); break;
            case 10: pb.byte(0x80); break;
            case 11: msg=769; break;
        }
        pb.blob(2,event(msg,p)); pb.blob(1,suid(10));
        r.send(ind(pb));
        r.stopped(Survey::Invalid);
    }
    Rig wrong;
    wrong.poll(true);
    wrong.answer(report(lookup,768,names(0,10)),true);
    wrong.send(report(11,128,props(0,1)));
    wrong.stopped(Survey::Invalid);
    Rig bad;
    bad.poll(true);
    Bytes pb{}; pb.blob(2,event(768,names(0))); pb.blob(1,suid(3));
    bad.send(ind(pb));
    bad.stopped(Survey::Invalid);
    Rig partial;
    partial.poll(true);
    partial.answer(report(lookup,768,names(0,42)),true);
    partial.send(ack(2));
    partial.send(report(42,128,{}));
    partial.now+=1000;
    partial.stopped(Survey::Timeout);
    Rig valid;
    valid.poll(true);
    valid.send(report(lookup,769,{}));
    valid.answer(report(lookup,768,names(0,32)),true);
    valid.send(report(lookup,769,{})); // standalone lookup DONE in a later packet
    valid.answer(report(32,128,props(0,99)),false);
    assert(valid.s.view.present==1 && !valid.s.view.onChange && !valid.s.view.continuous);
    for (unsigned fault=0;fault<3;++fault) {
        Bytes payload{},value{},integer{},group{};
        integer.byte(33); integer.fixed(fault==1,8);
        value.blob(1,integer);
        if (fault==2) value.blob(1,integer);
        group.field(1,19); group.blob(2,value); payload.blob(1,group);
        nx_qsh::Attributes parsed{};
        assert(parsed.parse({128,19200000,payload.data,payload.n},2));
        assert(parsed.bodyZero==(fault==0) && !parsed.hwZero && !parsed.complete());
    }
}
void compatibility() {
    uint8_t pb[128]{};
    for (unsigned k=0;k<6;++k) {
        const auto reference=request(1,k,0,0);
        const size_t bytes=qsh_pb_encode_suid_lookup(pb,sizeof pb,types[k]);
        assert(bytes==reference.n-12 && !memcmp(pb,reference.data+12,bytes));
        nx_qsh::Packet p{};
        assert(!p.make(0,k) && !p.make(1,6));
        const QshSuid invalid{};
        assert(!p.make(1,k,&invalid));
    }
    using namespace nx_qsh;
    assert(modelFor((const uint8_t *)"STK3\0abc",8)==Unknown);
    assert(modelFor((const uint8_t *)"STK3\n",5)==Unknown);
    assert(modelFor((const uint8_t *)"ICM42688",8)==Icm);
    assert(modelFor((const uint8_t *)"icm4lsm6",8)==Unknown);
    for (const auto &m:models) assert(modelFor((const uint8_t *)m,strlen(m))!=Unknown);
    const char *bad[]={"STK3", "stk3a8x", "lps2test", "ICM4168", "glsm6dso",
                       "lsm6dsox", "ICM42688+LSM6DSO", "icm4x6xx/icm4x6xx", "ak09920"};
    for (const auto &m:bad) assert(modelFor((const uint8_t *)m,strlen(m))==Unknown);
}
void permissions() {
    for (unsigned bad=0;bad<64;++bad) for (unsigned dri=0;dri<4;++dri) {
        Rig r;
        r.poll(true);
        for (unsigned k=0;k<6;++k) {
            r.answer(report(lookup,768,names(k,100+k)),true);
            auto body=props(k,k<2);
            Bytes incompatible{},irq{};
            incompatible.field(5,(bad>>k)&1);
            attribute(body,30,incompatible);
            if (k<2) { irq.field(5,(dri>>k)&1); attribute(body,13,irq); }
            r.answer(report(100+k,128,body),false);
        }
        auto &v=r.s.view;
        assert(v.phase==Survey::Complete && v.incompatible==bad && v.driKnown==3 && v.dri==dri);
        const unsigned allowed=63u&~(bad|(dri^2));
        assert(v.eligible==allowed);
        for (unsigned k=0;k<6;++k) {
            nx_qsh::Target t{};
            assert(r.s.target(r.now,k,t)==bool(allowed&(1u<<k)));
        }
    }
    for (unsigned j=0;j<8;++j) {
        const unsigned id=(j&1)?13:30;
        Bytes value{}, attr{};
        if (j<2) value.field(5,2);
        else if (j<4) { value.byte(33); value.fixed(0,8); }
        else if (j<6) value.field(5,1);
        attribute(attr,id,value);
        if (j==4 || j==5) attribute(attr,id,value);
        nx_qsh::Attributes parsed{};
        assert(!parsed.parse({128,19200000,attr.data,attr.n},0));
    }
}
#include "nx729j_ssc_burst.inc"
} // namespace
int main() {
    registryLookup(); surveyAll(); failures(); malformed(); compatibility(); permissions();
    decodeTests(); physicalConfigTests(); sampleTests(); burstFaults();
}
