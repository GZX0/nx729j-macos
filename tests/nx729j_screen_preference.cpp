// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host-only format checks. All OCTET STRINGs below are synthetic padding.
#include <assert.h>
#include "../package/NxScreenPreference.h"
#include "../package/NxScreenPolicy.h"

using nx_screen::Preference;
using nx_screen::Result;
using nx_screen::parse;

static void reject(const uint8_t *buf, size_t size) {
    Preference before{8765,true};
    assert(!parse(buf,size,before) && before.seconds==8765 && before.acm);
}

struct Bytes {
    uint8_t data[1040]{};
    size_t size=0;
    void add(uint8_t b) {
        assert(size<sizeof data);
        data[size++]=b;
    }
    void tlv(uint8_t tag, const Bytes &body) {
        add(tag);
        if (body.size>=256) { add(0x82); add(uint8_t(body.size>>8)); }
        else if (body.size>=128) add(0x81);
        add(uint8_t(body.size));
        for (size_t i=0;i<body.size;++i) add(body.data[i]);
    }
    void period(uint32_t seconds, unsigned width) {
        Bytes field, value;
        field.tlv(0x0c,Bytes{{'g','p'},2});
        if (width==5) { value.add(0); --width; }
        while (width) value.add(uint8_t(seconds>>(8*--width)));
        field.tlv(0x02,value);
        tlv(0x30,field);
    }
    void opaque(bool acm, size_t count) {
        Bytes field, padding;
        field.tlv(0x0c,acm ? Bytes{{'a','c','m','h'},4} : Bytes{{'p'},1});
        for (size_t i=0;i<count;++i) padding.add(uint8_t(i));
        field.tlv(0x04,padding);
        tlv(0x30,field);
    }
    void check(uint32_t seconds, bool acm) const {
        Bytes doc;
        doc.tlv(0x31,*this);
        Preference out{~seconds,!acm};
        assert(parse(doc.data,doc.size,out) && out.seconds==seconds && out.acm==acm);
        for (size_t n=0;n<doc.size;++n) reject(doc.data,n);
        doc.add(0);
        reject(doc.data,doc.size);
    }
    void invalid() const {
        Bytes doc;
        doc.tlv(0x31,*this);
        reject(doc.data,doc.size);
    }
};

// No real user pointers or storage. The caller may lose its administrative
// authorization during copy, independently of either OCTET STRING's presence.
struct PolicyMock {
    Bytes request;
    uint64_t input[3]={uint64_t(-3),0x100000040ull,0};
    unsigned checks=0, copies=0, attempts=0;
    bool admin=true, revoke=false, copyOk=true, storeOk=true;
    uint32_t stored=17;

    PolicyMock(uint32_t seconds=0, bool acm=false, size_t padding=4) {
        Bytes fields;
        fields.period(seconds,seconds<128 ? 1 : seconds<32768 ? 2 : seconds<0x800000 ? 3 : 4);
        fields.opaque(acm,padding);
        request.tlv(0x31,fields);
        input[2]=request.size;
    }
    bool authorized() {
        assert(checks==copies && checks<2 && !attempts);
        ++checks;
        return admin;
    }
    bool copy(uint64_t address, uint8_t *dest, size_t n) {
        assert(checks==1 && admin && !copies && !attempts);
        assert(address==0x100000040ull && n==request.size && n<=nx_screen::maxBytes);
        ++copies;
        for (size_t i=0;i<n;++i) dest[i]=request.data[i];
        if (revoke) admin=false;
        return copyOk; // Even a complete, well-formed buffer must be ignored on failure.
    }
    bool persist(uint32_t seconds) {
        assert(checks==2 && admin && copies==1 && copyOk && !attempts);
        assert(seconds==0 || seconds==nx_screen::never);
        ++attempts;
        if (storeOk) stored=seconds;
        return storeOk;
    }
    void expect(Result rc, unsigned auth, unsigned reads, uint32_t count=3, uint32_t outputs=0) {
        assert(nx_screen::set(*this,input,count,outputs)==rc);
        assert(checks==auth && copies==reads);
        assert(attempts==unsigned(rc==Result::Saved || rc==Result::Fault));
        if (rc!=Result::Saved) assert(stored==17);
    }
};

static void screenPolicy() {
    const uint64_t handles[]={uint64_t(-3),uint64_t(uint32_t(-3))};
    const uint32_t supported[]={0,nx_screen::never};
    for (auto handle:handles) for (auto seconds:supported) for (unsigned acm=0;acm<2;++acm) {
        PolicyMock good(seconds,acm);
        good.input[0]=handle;
        good.expect(Result::Saved,2,1);
        assert(good.stored==seconds);
        PolicyMock denied(seconds,acm);
        denied.admin=false;
        denied.expect(Result::Denied,1,0);
        PolicyMock revoked(seconds,acm);
        revoked.revoke=true;
        revoked.expect(Result::Denied,2,1);
        PolicyMock failed(seconds,acm);
        failed.storeOk=false;
        failed.expect(Result::Fault,2,1);
    }
    PolicyMock nullInput;
    assert(nx_screen::set(nullInput,nullptr,3,0)==Result::Invalid);
    assert(nullInput.checks==1 && !nullInput.copies && !nullInput.attempts);
    PolicyMock unauthorized;
    unauthorized.admin=false;
    unauthorized.expect(Result::Denied,1,0,0,1); // Check the caller first.
    const uint32_t counts[]={0,1,2,4,UINT32_MAX};
    for (auto n:counts) PolicyMock().expect(Result::Invalid,1,0,n);
    PolicyMock().expect(Result::Invalid,1,0,3,1);
    const uint64_t otherHandles[]={0,1,uint64_t(-501),0xfffd,0x1fffffffdull,UINT64_MAX};
    for (auto handle:otherHandles) {
        PolicyMock other;
        other.input[0]=handle;
        other.expect(Result::Unsupported,1,0);
    }
    const uint64_t lengths[]={0,nx_screen::maxBytes+1,0x100000020ull,UINT64_MAX};
    for (auto n:lengths) {
        PolicyMock invalid;
        invalid.input[2]=n;
        invalid.expect(Result::Invalid,1,0);
    }
    PolicyMock zero, overflow;
    zero.input[1]=0;
    zero.expect(Result::Invalid,1,0);
    overflow.input[1]=UINT64_MAX-overflow.input[2]+1;
    overflow.expect(Result::Invalid,1,0);
    PolicyMock boundary(0,true,997);
    assert(boundary.request.size==nx_screen::maxBytes);
    boundary.expect(Result::Saved,2,1);
    assert(boundary.stored==0);
    PolicyMock fault, malformed;
    fault.copyOk=false;
    fault.expect(Result::Invalid,1,1);
    malformed.request.data[0]=0x30;
    malformed.expect(Result::Invalid,1,1);
    PolicyMock(0,true,0).expect(Result::Invalid,1,1);
    const uint32_t unsupported[]={1,60,300,3600,0x8000,0x800000,nx_screen::never-1};
    for (auto seconds:unsupported) PolicyMock(seconds,true).expect(Result::Unsupported,1,1);
}

int main() {
    screenPolicy();
    reject(nullptr,0);
    reject(nullptr,19);
    const uint8_t tiny=0x31;
    reject(&tiny,SIZE_MAX);
    struct Period { uint32_t seconds; unsigned width; };
    const Period valid[]={{0,1},{5,1},{127,1},{128,2},{300,2},{0x8000,3},{0x800000,4},{0x7fffffff,4}};
    for (auto v:valid) {
        Bytes p, acm;
        p.period(v.seconds,v.width); p.opaque(false,1); p.check(v.seconds,false);
        acm.opaque(true,4); acm.period(v.seconds,v.width); acm.check(v.seconds,true);
    }
    // Cover length transitions at each nesting level. With gp=5 and acmh
    // the largest fixture uses exactly 1024 bytes, including all headers.
    const size_t lengths[]={1,108,109,119,120,127,128,200,234,235,246,247,255,256,300,997};
    for (auto n:lengths) {
        Bytes b;
        b.period(5,1); b.opaque(true,n); b.check(5,true);
    }
    Bytes tooBig;
    tooBig.period(5,1); tooBig.opaque(true,998); tooBig.invalid();
    const Period invalid[]={{0,0},{0,2},{127,2},{0x7fff,3},{0x80,1},{0xff,1},
                            {0x80000000,4},{0x80000000,5},{0x7fffffff,5}};
    for (auto v:invalid) {
        Bytes b;
        b.opaque(false,2); b.period(v.seconds,v.width); b.invalid();
    }
    Bytes gp;
    gp.invalid(); gp.period(5,1); gp.invalid(); gp.period(6,1); gp.invalid();
    for (unsigned acm=0;acm<2;++acm) {
        Bytes only, empty, both, duplicate;
        only.opaque(acm,2); only.invalid(); only.opaque(!acm,1); only.invalid();
        empty.period(0,1); empty.opaque(acm,0); empty.invalid();
        both.period(0,1); both.opaque(acm,2); both.opaque(!acm,1); both.invalid();
        duplicate.opaque(acm,1); duplicate.opaque(acm,1); duplicate.invalid();
    }
    // Any change to these tag, length and key bytes must be refused.
    uint8_t doc[]={0x31,17,0x30,7,0x0c,2,'g','p',2,1,0,0x30,6,0x0c,1,'p',4,1,0};
    Preference out{};
    assert(parse(doc,sizeof doc,out));
    for (size_t at=0;at<sizeof doc;++at) {
        if (at==10 || at==18) continue;
        const auto original=doc[at];
        for (unsigned b=0;b<=255;++b) {
            if (b==original) continue;
            doc[at]=uint8_t(b);
            reject(doc,sizeof doc);
        }
        doc[at]=original;
    }
    // Non-minimal length, with the enclosing lengths repaired.
    const size_t offsets[]={1,3,5,9,12,14,17};
    for (auto at:offsets) {
        for (unsigned extra=1;extra<=2;++extra) {
            Bytes bad;
            for (size_t i=0;i<sizeof doc;++i) {
                if (i==at) { bad.add(uint8_t(0x80+extra)); if (extra==2) bad.add(0); }
                bad.add(doc[i]);
            }
            if (at>1) bad.data[1]+=extra;
            if (at>3 && at<11) bad.data[3]+=extra;
            if (at>12) bad.data[12]+=extra;
            reject(bad.data,bad.size);
        }
    }
    // A value >=128 still cannot use two length bytes with a leading zero.
    Bytes large, overlong;
    large.period(5,1); large.opaque(true,200);
    assert(large.size>=128 && large.size<256);
    overlong.add(0x31); overlong.add(0x82); overlong.add(0); overlong.add(uint8_t(large.size));
    for (size_t i=0;i<large.size;++i) overlong.add(large.data[i]);
    reject(overlong.data,overlong.size);
    // Extra DER content inside an otherwise length-correct SEQUENCE.
    const uint8_t extra[]={0x31,19,0x30,7,0x0c,2,'g','p',2,1,0,0x30,8,0x0c,1,'p',4,1,0,5,0};
    reject(extra,sizeof extra);
}
