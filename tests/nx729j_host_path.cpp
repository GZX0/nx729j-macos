// SPDX-License-Identifier: BSD-2-Clause-Patent
// Synthetic protocol evidence only. No MMIO, DMA, role swaps or link tests.
#include "NxHostPath.h"
#include <assert.h>
#include <string.h>

namespace {
using namespace nx_host_path;
using nx_port_live::Status;
constexpr uint32_t connected = 1u << 19, source = 1u << 20;
constexpr uint32_t usb = 1u << 21, dp = 1u << 22;
constexpr uint64_t now = 42000;

struct Fixture {
    Evidence e{};
    Status cc{};
    Fixture(unsigned peer=2, unsigned mode=3, bool src=false, unsigned flip=0,
            unsigned mux=1, unsigned pin=0, bool data=true) {
        e.pan = {Pan::Listening, Pan::None, 1, 1, false};
        e.alt.listening = true;
        uint8_t frame[32] = {12,128,0,0, 2,0,0,0, 0x16};
        frame[13] = uint8_t(flip);
        frame[14] = uint8_t(mux);
        if (mux == 2 || mux == 3) {
            frame[10] = 1;
            frame[11] = 255;
            frame[20] = uint8_t(pin);
        }
        assert(e.alt.observe(frame, sizeof frame, now-20));
        const uint32_t status = (peer << 29) | connected | (mode << 16) |
            (src ? source : 0) | (data ? usb : 0) | (mux == 2 || mux == 3 ? dp : 0);
        e.port = {nx_ucsi::View::Ready, 72, status, 0x110, 0, now-10};
        const unsigned rp = mode == 4 ? 4 : mode == 5 ? 2 : 8;
        nx_usb::Sense raw{2, 0x5147, 0x02ae, 2, src ? 0 : rp, flip ? 0x19u : 0x39u,
                          0xa9u | (src ? 64u : 0u) | (flip << 1)};
        cc = nx_port_live::connectedSample([&](uint32_t *g, uint32_t *s) {
            *g = e.port.generation;
            *s = e.port.status;
            return true;
        }, [&] {
            return nx_port_live::withDirection([&](unsigned off) { return off ? flip : 1u; },
                [&] { return nx_port_live::decode(raw, src ? 8 : 0); });
        }, false);
    }
    Result get(uint64_t at=now) const { return assess(e, cc, e, at); }
};

void reject(const Result &r, const char *reason=nullptr) {
    assert(!strcmp(r.path,"blocked") && !r.usb2 && !r.usb3);
    assert(r.reason[0] && strcmp(r.reason,"ok") && strlen(r.reason)<20);
    if (reason) assert(!strcmp(r.reason,reason));
}

void roles() {
    for (unsigned peer=0; peer<8; ++peer) for (unsigned mode=0; mode<8; ++mode)
    for (unsigned src=0; src<=1; ++src) for (unsigned flip=0; flip<=1; ++flip)
    for (unsigned data=0; data<=1; ++data) {
        Fixture f(peer,mode,src,flip,1,0,data);
        const auto r=f.get();
        const bool device=peer==1 && (!src || mode==3);
        const bool host=(peer==2 || peer==4) && (src || mode==3);
        if (!data || mode<1 || mode>5 || !(device || host)) {
            reject(r);
            continue;
        }
        assert(!strcmp(r.path,device?"device":src?"source-host":"pd-host"));
        assert(!strcmp(f.cc.data,device?"device":"host"));
        assert(!strcmp(r.reason,"ok") && r.usb2 && r.usb3);
    }
    reject(Fixture(3).get(),"partner");
    reject(Fixture(2,5).get(),"power"); // sink with no PD contract
    reject(Fixture(2,3,false,0,1,0,false).get(),"no-usb");
    for (unsigned flip=0; flip<=1; ++flip) for (unsigned pin=3; pin<=6; ++pin) {
        const unsigned mux=pin%2 ? 2 : 3;
        Fixture f(4,3,false,flip,mux,pin);
        f.e.port.version=0x120;
        const auto r=f.get();
        assert(!strcmp(r.path,"pd-host") && r.usb2 && r.usb3==(mux==3));
        reject(Fixture(4,3,false,flip,mux,pin,false).get(),"no-usb");
        reject(Fixture(4,3,false,flip,mux,0).get(),"alt");
    }
    reject(Fixture(2,3,false,0,0).get(),"mux");
    reject(Fixture(2,3,false,0,4).get(),"mux");
}

void stale() {
    Fixture f;
    const auto &e=f.e;
    assert(f.get(e.port.sampled+3999).usb2);
    reject(f.get(e.port.sampled+4000),"ucsi");
    reject(f.get(e.port.sampled-1),"ucsi");
    auto check=[&](Evidence bad, const char *reason) {
        reject(assess(bad,f.cc,e,now),reason);
        reject(assess(e,f.cc,bad,now),reason);
    };
    auto b=e; b.pending=true; check(b,"pending");
    b=e; b.port.generation++; check(b,"changed");
    b=e; b.port.sampled++; check(b,"changed");
    b=e; b.port.version=0x120; check(b,"changed");
    b=e; b.port.status^=source; check(b,"changed");
    b=e; b.port.phase=nx_ucsi::View::Expired; check(b,"ucsi");
    b=e; b.port.error=1; check(b,"ucsi");
    b=e; b.pan.state=Pan::Off; check(b,"pan");
    b=e; b.pan.error=Pan::Deadline; check(b,"pan");
    b=e; b.pan.waiting=true; check(b,"pan-ack");
    b=e; b.pan.notices++; check(b,"pan-ack");
    b.pan.confirmed++; check(b,"changed");
    b=e; b.alt.received=now-30000; check(b,"alt");
    b=e; b.alt.received=now+1; check(b,"alt");
    b=e; b.alt.withdraw(nx_alt::Sample::Change); check(b,"alt");
    b=e; b.alt.events++; check(b,"changed");
    b=e; b.alt.orientation^=1; check(b,"changed");
    b=e; b.alt.mux=0; check(b,"changed");
    b=e; b.alt.hpd=1; check(b,"changed");
    b=e; b.alt.received++; check(b,"changed");
    b=e; b.pan.notices=b.pan.confirmed=0;
    reject(assess(b,f.cc,b,now),"pan-ack");
    b=e; b.port.version=0x200;
    reject(assess(b,f.cc,b,now),"ucsi");
    b=e; b.port.sampled=b.alt.received;
    reject(assess(b,f.cc,b,now),"order");
    --b.port.sampled;
    reject(assess(b,f.cc,b,now),"order");
    for (unsigned bit=0; bit<16; ++bit) {
        if (!((1u<<bit)&0xd984u)) continue; // PD, CAM, partner, attachment, power or error
        auto t=f;
        t.e.port.status |= 1u<<bit;
        t.cc.ucsi=t.e.port.status;
        reject(t.get(),"changed");
    }
}

void physical() {
    Fixture f;
    auto t=f; t.cc.ucsiValid=false; reject(t.get(),"changed");
    t=f; ++t.cc.generation; reject(t.get(),"changed");
    t=f; t.cc.ucsi^=1; reject(t.get(),"changed");
    t=f; t.cc.state=-7; reject(t.get(),"pmic");
    t=f; t.cc.raw.state=-3; reject(t.get(),"pmic");
    t=f; t.cc.failedApid=0; reject(t.get(),"pmic");
    t=f; t.cc.attach=Status::Detached; reject(t.get(),"pmic");
    t=f; t.cc.pin11=-1; reject(t.get(),"direction");
    t=f; t.cc.pin11=1; reject(t.get(),"direction");
    t=f; t.e.alt.orientation=1; reject(t.get(),"direction");
    t=f; t.cc.raw.misc^=2; reject(t.get(),"direction");
    t=f; t.cc.raw.model=0; reject(t.get(),"cc");
    t=f; t.cc.raw.kind=0; reject(t.get(),"cc");
    t=f; t.cc.raw.sm=0xc0; reject(t.get(),"cc");
    t=f; t.cc.src=8; reject(t.get(),"cc");
    for (unsigned mask=1; mask<=64; mask<<=1) {
        t=f; t.cc.raw.misc^=mask;
        reject(t.get(),mask==2?"direction":"cc");
    }
    for (unsigned v=0; v<=255; ++v) {
        auto sink=f;
        sink.cc.raw.sink=v;
        assert(sink.get().usb2==(v==2 || v==4 || v==8));
        Fixture src(2,1,true);
        src.cc.src=uint8_t(v);
        assert(src.get().usb2==(v==4 || v==8 || v==36 || v==40));
    }
    Fixture pc(1,5);
    pc.cc.raw.sink=4;
    reject(pc.get(),"cc");
}
} // namespace

int main() {
    roles();
    stale();
    physical();
    return 0;
}
