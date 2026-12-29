// SPDX-License-Identifier: BSD-2-Clause-Patent
// Independent synthetic SSC frames. No driver encoders in this fixture.
#pragma once
#include <assert.h>
#include <stdint.h>
#include <string.h>

namespace fake_ssc {
struct Bytes {
    uint8_t data[1152]{};
    unsigned n=0;
    void add(const void *p, unsigned size) {
        assert(size<=sizeof(data)-n && (p || !size));
        if (size) memcpy(data+n,p,size);
        n+=size;
    }
    void byte(unsigned v) { assert(n<sizeof data); data[n++]=uint8_t(v); }
    void fixed(uint64_t v,unsigned count) {
        assert(count<=8);
        for (unsigned i=0;i<count;++i) byte(unsigned(v>>(8*i)));
    }
    void var(uint64_t v) {
        do {
            byte(unsigned(v&127)|(v>=128?128:0));
            v>>=7;
        } while (v);
    }
    void field(unsigned id,uint64_t value) { var(id<<3); var(value); }
    void blob(unsigned id,const Bytes &value) {
        var(id<<3|2); var(value.n); add(value.data,value.n);
    }
    void text(unsigned id,const char *s,bool nul=false) {
        Bytes value{};
        value.add(s,unsigned(strlen(s))+unsigned(nul));
        blob(id,value);
    }
    void tlv(unsigned type,const Bytes &value) {
        byte(type); fixed(value.n,2); add(value.data,value.n);
    }
};
constexpr uint64_t lookup=0xababababababababULL;
constexpr uint64_t cookie=0x2030405060708091ULL;
constexpr const char *types[]={"ambient_light","proximity","accel","gyro","mag","pressure"};
constexpr const char *models[]={"STK3A7X","stk3a7x_ps","lsm6dso","LSM6DSO_GYRO","AK0991x","lps22df"};
inline Bytes suid(uint64_t low) {
    Bytes p{};
    p.byte(9); p.fixed(low,8);
    p.byte(17); p.fixed(low==lookup?low:low?~low:0,8);
    return p;
}
inline Bytes qmi(unsigned type,unsigned transaction,unsigned id,const Bytes &body) {
    Bytes p{};
    p.byte(type); p.fixed(transaction,2); p.fixed(id,2); p.fixed(body.n,2); p.add(body.data,body.n);
    return p;
}
inline Bytes request(unsigned tx,unsigned kind,uint64_t sensor=0,unsigned processor=1) {
    assert(kind<6);
    Bytes pb{},susp{},std{},inner{},tlv{},length{};
    pb.blob(1,suid(sensor?sensor:lookup));
    pb.byte(21); pb.fixed(sensor?1:512,4);
    susp.field(1,processor); susp.field(2,1);
    pb.blob(3,susp);
    if (!sensor) {
        inner.text(1,types[kind]); inner.field(2,0); inner.field(3,1); std.blob(2,inner);
    }
    pb.blob(4,std);
    length.fixed(pb.n,2); length.add(pb.data,pb.n); tlv.tlv(1,length);
    return qmi(0,tx,32,tlv);
}
inline Bytes ack(unsigned tx,uint64_t client=cookie,unsigned error=0,unsigned status=0) {
    Bytes result{},tlv{},id{},st{};
    result.fixed(error,4); tlv.tlv(2,result);
    if (client) { id.fixed(client,8); tlv.tlv(16,id); }
    st.fixed(status,4); tlv.tlv(17,st);
    return qmi(2,tx,32,tlv);
}
inline Bytes ind(const Bytes &pb,uint64_t client=cookie) {
    Bytes tlv{},id{},value{};
    if (client) { id.fixed(client,8); tlv.tlv(1,id); }
    value.fixed(pb.n,2); value.add(pb.data,pb.n); tlv.tlv(2,value);
    return qmi(4,0,33,tlv);
}
inline Bytes event(unsigned msg,const Bytes &payload,uint64_t t=19200000) {
    Bytes e{};
    e.byte(13); e.fixed(msg,4); e.byte(17); e.fixed(t,8); e.blob(3,payload);
    return e;
}
inline Bytes report(uint64_t source,unsigned msg,const Bytes &payload,uint64_t client=cookie) {
    Bytes pb{};
    pb.blob(1,suid(source)); pb.blob(2,event(msg,payload));
    return ind(pb,client);
}
inline Bytes names(unsigned index,uint64_t id=0) {
    assert(index<6);
    Bytes ev{};
    ev.text(1,types[index],index&1);
    if (id) ev.blob(2,suid(id));
    return ev;
}
inline void attribute(Bytes &out,unsigned id,const Bytes &datum) {
    Bytes a{},v{};
    a.field(1,id); v.blob(1,datum); a.blob(2,v); out.blob(1,a);
}
inline Bytes props(unsigned kind,unsigned mode,unsigned available=1,unsigned physical=1) {
    assert(kind<6);
    Bytes ev{},name{},atype{},status{},stream{},real{},hw{},body{};
    name.text(2,models[kind],true); attribute(ev,0,name);
    atype.text(2,types[kind]); attribute(ev,2,atype);
    status.field(5,available); attribute(ev,3,status);
    if (mode!=99) { stream.byte(33); stream.fixed(mode,8); attribute(ev,16,stream); }
    real.field(5,physical); attribute(ev,21,real);
    hw.byte(33); hw.fixed(0,8); attribute(ev,18,hw);
    body.byte(33); body.fixed(0,8); attribute(ev,19,body);
    return ev;
}
} // namespace fake_ssc
