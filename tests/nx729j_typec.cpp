// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "NxTypeC.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

uint32_t nx_usb::ObserverGuard::state = 0;

namespace {
using namespace nx_port_live;
bool is(const char *s, const char *expected) { return !strcmp(s, expected); }

// R5 development notes, reports/nx729j-usb-linux-comparison.md. The PD
// and USB partner states below are synthetic, not hardware observations.
constexpr nx_usb::Sense pc{2, 0x5147, 0x02ae, 2, 2, 0x19, 0xa9};
constexpr nx_usb::Sense otg{2, 0x5147, 0x02ae, 2, 0, 0x20, 0x6b};
constexpr uint32_t usb = (1u << 19) | (1u << 21), source = 1u << 20;

void unplugAndReplug() {
    auto s = decode(pc);
    assert(s.state == 2 && s.attach == Status::Attached);
    assert(is(s.cc, "cc1") && is(s.power, "sink") && is(s.vbus, "present"));
    assert(is(s.dp, "unknown") && is(s.data, "unknown"));
    link(s, true, usb | (1u << 29) | (5u << 16), false);
    assert(is(s.data, "device") && is(s.dp, "inactive"));
    auto reverse = pc;
    reverse.misc |= 2;
    s = decode(reverse);
    assert(is(s.cc, "cc2") && is(s.data, "unknown"));
    s = decode({2, 0x5147, 0x02ae, 2, 0, 0xc0, 0});
    assert(s.attach == Status::Detached && is(s.vbus, "absent"));
    link(s, true, usb | (2u << 29), false); // stale UCSI response
    assert(is(s.cc, "none") && is(s.power, "none") && is(s.data, "none"));
    s = decode(otg, 4);
    assert(is(s.power, "source") && is(s.vbus, "present") && is(s.cc, "cc2"));
    assert(is(s.data, "unknown"));
    link(s, true, usb | source | (4u << 29) | (1u << 16), false);
    assert(is(s.data, "host"));
    link(s, false, usb | source | (4u << 29), false);
    assert(is(s.data, "unknown") && !s.ucsiValid && !s.ucsi);
}

void partners() {
    // A PD dock can source power while the phone is a USB data host.
    for (unsigned p = 0; p < 8; ++p) {
        auto s = decode(pc);
        const uint32_t status = usb | (p << 29) | (3u << 16);
        link(s, true, status, true);
        assert(is(s.power, "sink") && is(s.dp, "active") && s.ucsiValid);
        assert(is(s.data, p == 1 ? "device" : p == 2 || p == 4 ? "host" : "unknown"));
        const uint32_t reject[] = {status ^ source, status ^ (1u << 19), status ^ (1u << 21),
                                   status | 0x80, status | 0x100, status | 0x800,
                                   status | 0x4000, status | 0x8000};
        for (auto v : reject) {
            link(s, true, v, false);
            assert(is(s.data, "unknown"));
        }
    }
    for (unsigned mode = 0; mode < 8; ++mode) {
        auto sink = decode(pc), src = decode(otg, 8);
        const auto st = usb | (mode << 16);
        link(sink, true, st | (2u << 29), false);
        link(src, true, st | source | (1u << 29), false);
        assert(is(sink.data, mode == 3 ? "host" : "unknown"));
        assert(is(src.data, mode == 3 ? "device" : "unknown"));
        link(src, true, st | source | (2u << 29), false);
        assert(is(src.data, mode && mode <= 5 ? "host" : "unknown"));
        link(src, true, st | source | (2u << 29) | 0x8000, false);
        assert(is(src.data, "unknown"));
    }
    for (unsigned v = 0; v < 256; ++v) {
        auto s = decode(otg, uint8_t(v));
        link(s, true, usb | source | (1u << 16) | (2u << 29), false);
        const auto peer = v & ~0x20u;
        assert(is(s.data, peer == 4 || peer == 8 ? "host" : "unknown"));
        assert((s.attach == Status::Attached) == (peer == 4 || peer == 8));
        assert(is(s.power, peer == 4 || peer == 8 ? "source" : "unknown"));
        assert(is(s.peer, peer == 4 ? "rd-ra" : peer == 8 ? "rd-open" : peer == 1 ? "audio" :
                    peer == 2 ? "ra-open" : peer == 16 ? "debug" : "unknown"));
        const auto cc = ccReport(s);
        const auto term = v & 0x1fu;
        assert(is(cc.mode, "source"));
        assert(is(cc.termination, term == 4 ? "rd-ra" : term == 8 ? "rd-open" : term == 1 ? "audio" :
                    term == 2 ? "ra-open" : term == 16 ? "debug" : "unknown"));
    }
    auto waiting = otg;
    waiting.misc &= ~32u;
    auto unpowered = decode(waiting, 8);
    link(unpowered, true, usb | source | (1u << 16) | (2u << 29), false);
    assert(is(unpowered.data, "unknown"));
    for (unsigned fault = 0; fault < 5; ++fault) {
        bool sampled = false;
        const auto role = connectedSample([&](uint32_t *g, uint32_t *v) {
            *g = 99 + (fault == 1 && sampled);
            *v = usb | (3u << 16) | (2u << 29) | (fault == 2 && sampled);
            return !(fault == 3 && !sampled) && !(fault == 4 && sampled);
        }, [&] {
            sampled = true;
            return withDirection([](unsigned off){return off ? 0u : 1u;},[](){return decode(pc);});
        }, false);
        assert(sampled && role.ucsiValid == !fault && is(role.data, fault ? "unknown" : "host"));
        assert(role.contact().valid==!fault && role.contact().generation==(fault?0u:99u));
        char report[512];
        assert(nx_port_live::format(report,sizeof report,role,snprintf)>0);
        assert(strstr(report,fault?" ucsi_gen=0":" ucsi_gen=99"));
        if (!fault) {
            const nx_qmp::Route route{nx_qmp::Mode::Usb3,nx_qmp::Data::Host,false,false,1,99,role.ucsi};
            assert(role.contact().matches(route));
            auto old=role;
            link(old,true,role.ucsi,false);
            assert(!old.contact().valid);
        }
    }
}

void onlineDirectCable() {
    // 100eb67 on this phone, PC attached. A matching TLMM direction and
    // stable local Rp must not stand in for the missing ADSP/PD reply.
    const auto role=connectedSample([](uint32_t *,uint32_t *){return false;},[](){
        return withDirection([](unsigned){return 1u;},[](){
            return decode({2,0x5147,0x02ae,2,2,0x39,0xab});
        });
    },false);
    assert(is(role.cc,"cc2") && role.directionMatches() && is(role.power,"sink"));
    assert(is(role.peer,"rp-3") && is(role.vbus,"present") && is(role.data,"unknown"));
    assert(!role.ucsiValid && !role.contact().valid && !role.generation && is(role.dp,"inactive"));
}

void poweredDock() {
    // Captured on 9def95e: PMIC sink bytes and TLMM input before
    // and after reversing the same powered dock. UCSI was offline.
    constexpr nx_usb::Sense hub[]={{2,0x5147,0x02ae,2,8,0x39,0xa9},
                                   {2,0x5147,0x02ae,2,8,0x19,0xab}};
    for(unsigned flip=0;flip<2;++flip) for(unsigned active=0;active<2;++active)
    for(unsigned fault=0;fault<=12;++fault) {
        unsigned reads=0;
        auto pin=[&](unsigned off)->uint32_t {
            assert(reads<10 && off==((reads%5)%2)*4);
            if(++reads==fault) return UINT32_MAX;
            if(!off) return 1;
            return flip ^ unsigned(fault==11 || (fault==12 && reads>5));
        };
        auto role=connectedSample([&](uint32_t *g,uint32_t *v){
            // Synthetic future PD hub, never derive this from Rp.
            *g=12; *v=0x406b0000;
            return bool(active);
        },[&](){return withDirection(pin,[&](){return decode(hub[flip]);});},false);
        assert(is(role.cc,flip ? "cc2" : "cc1") && is(role.power,"sink") &&
               is(role.vbus,"present") && is(role.peer,"rp-default"));
        assert(role.directionMatches()==!fault && role.ucsiValid==bool(active));
        assert(role.contact().valid==(active && !fault));
        assert(is(role.data,active && !fault ? "host" : "unknown"));
        char line[512]{};
        assert(nx_port_live::format(line,sizeof line,role,snprintf)>0);
        assert(strstr(line,!fault ? "cc_match=1" : fault==11 ? "cc_match=0" : "in11=na cc_match=na"));
    }
    auto empty=withDirection([](unsigned off){return off ? 0u : 1u;},
                             [](){return decode({2,0x5147,0x02ae,2,0,0xc0,0});});
    assert(empty.pin11==0 && !empty.directionMatches() && empty.attach==Status::Detached);
}

void ccEvidence() {
    // All upper flags are informational. Neither a masked Rp nor a
    // debounced CC sink awaiting VBUS qualifies as a USB data attachment.
    for (unsigned v = 0; v < 256; ++v) {
        auto r = pc;
        r.sink = v;
        auto s = decode(r);
        link(s, true, usb | (1u << 29) | (5u << 16), false);
        const auto cc = ccReport(s);
        assert(is(cc.mode, "sink"));
        const auto term = v & 0x7fu;
        assert(is(cc.termination, term == 8 ? "rp-default" : term == 4 ? "rp-1p5" :
            term == 2 ? "rp-3" : term == 1 ? "rp-short" : term == 16 ? "dam-3" :
            term == 32 ? "dam-1p5" : term == 64 ? "dam-500ma" : "unknown"));
        const bool strict = v == 2 || v == 4 || v == 8;
        assert((s.attach == Status::Attached) == strict);
        assert(is(s.power, strict ? "sink" : "unknown"));
        assert(is(s.data, v == 2 ? "device" : "unknown"));
        link(s, true, usb | (1u << 29) | (4u << 16), false);
        assert(is(s.data, v == 4 ? "device" : "unknown"));
        link(s, true, usb | (1u << 29) | (3u << 16), false);
        assert(is(s.data, strict ? "device" : "unknown"));
    }
    auto waiting = pc;
    waiting.misc &= ~32u;
    waiting.sm = 0xc0;
    auto s = decode(waiting);
    assert(is(ccReport(s).termination, "rp-3") && is(s.power, "unknown") && is(s.vbus, "unknown"));
    const nx_usb::Sense open{2, 0x5147, 0x02ae, 2, 0, 0xc0, 0};
    for (unsigned flags = 0; flags < 256; ++flags) {
        auto r = open;
        r.misc = flags;
        s = decode(r);
        const bool clear = !(flags & ~0x82u);
        assert(is(ccReport(s).mode, "open") == clear);
        assert((s.attach == Status::Detached) == !flags);
        if (flags && clear) assert(is(s.power, "unknown") && is(s.data, "unknown"));
    }
    for (unsigned sm = 0; sm < 256; ++sm) {
        auto r = open;
        r.misc = 0x80;
        r.sm = sm;
        assert(is(ccReport(decode(r)).mode, "open") == ((sm & 0xe0) == 0xc0));
    }
    auto stale = open;
    stale.sink = 2;
    assert(is(ccReport(decode(stale)).mode, "unknown"));
    stale = pc;
    stale.model ^= 1;
    assert(is(ccReport(decode(stale)).mode, "unknown"));
    stale = pc;
    stale.misc |= 16;
    assert(is(ccReport(decode(stale)).mode, "unknown"));
    stale = pc;
    stale.misc ^= 8;
    assert(is(ccReport(decode(stale)).mode, "unknown"));
    stale = pc;
    stale.sm = 0xc0;
    assert(is(ccReport(decode(stale)).mode, "unknown"));
}

void invalid() {
    for (int state = -7; state < 2; ++state) {
        auto raw = pc;
        raw.state = state;
        const auto s = decode(raw);
        assert(s.state == state && s.attach == Status::Unknown);
    }
    for (unsigned i = 0; i < 10; ++i) {
        auto raw = pc;
        switch (i) {
        case 0: raw.model = 0; break;
        case 1: raw.kind = 0; break;
        case 2: raw.misc ^= 1; break;
        case 3: raw.misc ^= 8; break;
        case 4: raw.misc |= 16; break;
        case 5: raw.sm = 0xc0; break;
        case 6: raw.sm = 0; break;
        case 7: raw.sink = 6; break;
        case 8: raw.misc = 0; raw.sm = 0; raw.sink = 0; break;
        case 9: raw.misc |= 256; break;
        }
        auto s = decode(raw);
        link(s, true, usb | (1u << 29), false);
        assert(s.attach == Status::Unknown && is(s.cc, "unknown") && is(s.power, "unknown"));
        assert(is(s.vbus, i == 4 ? "error" : "unknown") && is(s.data, "unknown"));
    }
}

void output() {
    char text[512]{};
    const auto s = decode(pc);
    const int n = nx_port_live::format(text, sizeof text, s, snprintf);
    assert(n > 0 && unsigned(n) == strlen(text));
    assert(strstr(text, "attached=yes cc=cc1 power=sink vbus=present data=unknown dp=unknown"));
    assert(strstr(text, "model=5147 kind=02ae sink=02 sm=19 misc=a9"));
    assert(strstr(text, "peer=rp-3 src=00 eusb=unknown"));
    assert(strstr(text, "ccmode=sink term=rp-3") && !strstr(text, "mismatch="));
    assert(strstr(text, "sm_e0=00 misc_bit7_raw=1"));
    assert(nx_port_live::format(text, n + 1, s, snprintf) == n);
    assert(nx_port_live::format(text, n, s, snprintf) < 0 && !text[0]);
    assert(nx_port_live::format(nullptr, 0, s, snprintf) < 0);
    auto r = pc;
    r.sink |= 0x80;
    assert(nx_port_live::format(text, sizeof text, decode(r), snprintf) > 0);
    assert(strstr(text, "attached=unknown cc=unknown power=unknown vbus=unknown data=unknown"));
    assert(strstr(text, "ccmode=sink term=rp-3"));
    assert(nx_port_live::format(text, sizeof text, decode(otg, 0xc8), snprintf) > 0);
    assert(strstr(text, "data=unknown") && strstr(text, "ccmode=source term=rd-open"));
    assert(strstr(text, "sm_e0=20 misc_bit7_raw=0"));
    for (unsigned value = 0xa9; value <= 0xab; value += 2) {
        r = pc;
        r.misc = value;
        r.sm = 0x39;
        assert(nx_port_live::format(text, sizeof text, decode(r), snprintf) > 0);
        assert(strstr(text, "sm_e0=20 misc_bit7_raw=1"));
        assert(strstr(text, value == 0xa9 ? "cc=cc1" : "cc=cc2"));
        assert(!strstr(text, "vconn_oc="));
        assert(!strstr(text, "water=") && !strstr(text, "moisture="));
    }
}

void rejected(Status s, const char *detail) {
    // A valid-looking UCSI result cannot promote the rejected CC readings.
    link(s, true, usb | (2u << 29) | (3u << 16), false);
    assert(s.state == -7 && s.attach == Status::Unknown && is(s.data, "unknown"));
    assert(!s.raw.misc && !s.raw.sm && !s.raw.sink && !s.src && is(s.repeater.state, "unknown"));
    char text[512]{};
    const int n = nx_port_live::format(text, sizeof text, s, snprintf);
    assert(n > 0 && unsigned(n) == strlen(text));
    assert(strstr(text, "st=-7 attached=unknown cc=unknown power=unknown vbus=unknown data=unknown"));
    assert(strstr(text, "ccmode=unknown term=unknown") && strstr(text, detail));
    assert(!strstr(text, "sm_e0=") && !strstr(text, "misc_bit7_raw=") && !strstr(text, "vconn_oc="));
    if (!s.mismatch.smPair) assert(!strstr(text, "untrusted_misc=") && !strstr(text, "sm_low_only="));
    assert(nx_port_live::format(text, n + 1, s, snprintf) == n);
    assert(nx_port_live::format(text, n, s, snprintf) < 0 && !text[0]);
}

void vconnFault() {
    uint32_t core[0x3000 / 4]{}, cnfg[0x4000 / 4]{};
    const br_arbiter a{core, cnfg, 0};
    core[0] = 0x70000001;
    core[BR_FEATURES / 4] = 768;
    core[BR_APID_MAP / 4] = 0x170100;
    core[BR_APID_MAP / 4 + 767] = 0x1072b00;
    core[BR_APID_MAP / 4 + 9] = 0x7fd00;
    // Even with an available repeater, valid PD status, both CC directions
    // and independent VBUS_ERROR and MISC[7], do not infer either role.
    for (unsigned flags = 0; flags <= 16; ++flags) {
        const bool src = flags & 1, error = flags & 4;
        const uint8_t misc = (src ? 0x6d : 0x2d) | (flags & 2) |
                             (error ? 16 : 0) | (flags & 8 ? 128 : 0);
        unsigned calls = 0;
        auto s = sample(a, [&](int id, uint8_t offset, uint8_t *value) {
            constexpr uint8_t off[] = {4, 5, 4, 5, 11, 6, 10, 11};
            const uint8_t bytes[] = {0x51, 0x47, 2, 0xae, misc, uint8_t(src ? 0 : 2), 0x39, misc};
            const unsigned slot = calls++ % 8;
            assert(calls <= 16 && id == (slot < 2 ? 0 : 767) && offset == off[slot]);
            *value = bytes[slot];
            if (flags == 16 && calls == 13) *value ^= 4; // fault cleared mid-sample
            return 0;
        });
        if (flags == 16) {
            assert(calls == 13);
            rejected(s, "mismatch=misc untrusted=2d/29");
            continue;
        }
        assert(calls == 16 && s.state == 2 && s.raw.misc == misc && !s.src);
        link(s, true, usb | (3u << 16) | (src ? source | (2u << 29) : (1u << 29)), false);
        assert(s.attach == Status::Unknown && is(s.power, "unknown") && is(s.data, "unknown"));
        assert(is(s.vbus, error ? "error" : "unknown") && is(s.repeater.state, "unknown"));
        assert(is(ccReport(s).mode, "unknown") && is(ccReport(s).termination, "unknown"));
        char text[512]{};
        const int n = nx_port_live::format(text, sizeof text, s, snprintf);
        assert(n > 0 && strstr(text, " vconn_oc=1") && !strstr(text, "mismatch="));
        assert(nx_port_live::format(text, n, s, snprintf) < 0 && !*text);
    }
}

void openPort() {
    uint32_t core[0x3000 / 4]{}, cnfg[0x4000 / 4]{};
    const br_arbiter a{core, cnfg, 0};
    core[0] = 0x70000001;
    core[BR_FEATURES / 4] = 768;
    core[BR_APID_MAP / 4] = 0x170100;
    core[BR_APID_MAP / 4 + 767] = 0x1072b00;
    // Open CC with a saved orientation. Reject every change, including
    // 0xc3 -> 0xc2, and distinguish changes affecting SM[7:5].
    for (unsigned move = 0; move <= 255; ++move) {
        unsigned calls = 0;
        const auto s = sample(a, [&](int id, uint8_t offset, uint8_t *value) {
            constexpr uint8_t off[] = {4, 5, 4, 5, 11, 6, 10, 11};
            constexpr uint8_t bytes[] = {0x51, 0x47, 2, 0xae, 0x82, 0, 0xc3, 0x82};
            const unsigned slot = calls % 8;
            assert(calls < 16 && id == (slot < 2 ? 0 : 767) && offset == off[slot]);
            *value = uint8_t(bytes[slot] ^ (calls == 14 ? move : 0));
            ++calls;
            return 0;
        });
        if (move) {
            assert(calls == 15);
            char detail[128];
            snprintf(detail, sizeof detail, "mismatch=sm untrusted=c3/%02x sm_e0_xor=%02x "
                     "sm_low_only=%u untrusted_misc=82/82", 0xc3u ^ move, move & 0xe0u, unsigned(move < 32));
            rejected(s, detail);
            assert(s.openHint == (move == 1));
            char text[512]{};
            assert(nx_port_live::format(text, sizeof text, s, snprintf) > 0);
            assert(bool(strstr(text, " cc_open_hint=1")) == (move == 1));
        } else {
            assert(calls == 16 && s.state == 2 && !s.mismatch.field);
            assert(is(ccReport(s).mode, "open") && s.attach == Status::Unknown);
            char text[512]{};
            assert(nx_port_live::format(text, sizeof text, s, snprintf) > 0);
            assert(strstr(text, "sm_e0=c0 misc_bit7_raw=1") && !strstr(text, "sm_low_only="));
        }
    }
    for (unsigned variant = 0; variant < 6; ++variant) {
        // Reverse transition and independent invalidations. Do not
        // reread any status byte even if only the low SM bit changed.
        unsigned calls = 0;
        auto s = sample(a, [&](int, uint8_t offset, uint8_t *value) {
            constexpr uint8_t bytes[] = {0x51,0x47,2,0xae,0x82,0,0xc2,0x82};
            *value = bytes[calls % 8];
            if (calls == 14) *value = 0xc3;
            if (offset == 6 && variant == 1) *value = 2;
            if (offset == 11 && variant == 2) *value = 0xab;
            if (offset == 11 && variant == 3) *value = 0x86;
            if (offset == 10 && variant == 4) *value ^= 0x20;
            if (offset == 10 && variant == 5) *value ^= 0x04;
            ++calls;
            return 0;
        });
        assert(calls == 15 && s.openHint == !variant);
        rejected(s, "mismatch=sm");
    }
}

void repeater() {
    uint32_t core[0x3000 / 4]{}, cnfg[0x4000 / 4]{};
    const br_arbiter a{core, cnfg, 0};
    core[0] = 0x70000001;
    core[BR_FEATURES / 4] = 768;
    core[BR_APID_MAP / 4] = 0x170100;
    core[BR_APID_MAP / 4 + 767] = 0x1072b00;
    core[BR_APID_MAP / 4 + 9] = 0x7fd00;
    unsigned calls = 0, change = 0, remap = 0, failAt = 0;
    uint8_t rp = 0, rd = 8;
    uint8_t regs[] = {0x0b,0x0e,0x80,0x80,0x40,0x40,10,3,4};
    auto read = [&](int apid, uint8_t offset, uint8_t *value) {
        const unsigned step = calls++;
        assert(step < 38);
        if (step < 18) {
            constexpr uint8_t off[] = {4,5,4,5,11,6,8,10,11};
            const uint8_t bytes[] = {0x51,0x47,2,0xae,0x6b,rp,rd,0x20,0x6b};
            assert(apid == (step % 9 < 2 ? 0 : 767) && offset == off[step % 9]);
            *value = bytes[step % 9];
        } else {
            constexpr uint8_t off[] = {4,5,8,0x46,0xe8,0xed,0x51,0x54,0x57,11};
            const bool live = regs[2]==128 && regs[3]==128;
            unsigned slot = (step-18) % (live ? 10 : 7);
            if (!live && slot==6) slot=9;
            assert(apid == (slot == 9 ? 767 : 9) && offset == off[slot]);
            *value = slot == 9 ? 0x6b : regs[slot];
        }
        if (change == calls) *value ^= 1;
        if (remap == calls) cnfg[9] = 3;
        return calls == failAt ? 2 : 0;
    };
    auto take = [&]() { calls = 0; return sample(a, read); };
    auto s = take();
    assert(calls == 38 && is(s.peer, "rd-open") && s.src == 8 && is(s.repeater.state, "forced"));
    assert(is(s.data, "unknown")); // Rp/Rd and 19.2MHz settings alone cannot establish data role
    char text[512]{};
    assert(nx_port_live::format(text, sizeof text, s, snprintf) > 0);
    assert(strstr(text, "peer=rd-open src=08 eusb=forced rep=0b0e/80/80/40/40"));
    assert(strstr(text,"tune=0a/03/04 profile=nx729j"));
    regs[6]=8; regs[8]=5;
    assert(is(take().repeater.tune.name(),"linux"));
    regs[8]=6;
    assert(is(take().repeater.tune.name(),"other"));
    regs[8]=0xff;
    assert(!take().repeater.tuned);
    regs[8]=4; regs[6]=10;
    constexpr unsigned changes[]={25u,26u,27u,35u,36u,37u};
    for(unsigned i: changes) {
        change=i;
        auto v=take();
        assert(!v.repeater.tuned && is(v.repeater.state,"changed"));
    }
    change=0;
    // Source mode alone, accessories, and conflicting Rp/Rd never touch
    // the repeater, even with apparent VBUS and a host UCSI response.
    for (unsigned word = 0; word < 256; ++word) {
        rd = uint8_t(word);
        auto check = take();
        const unsigned term = word & ~0x20u;
        const bool normal = term == 4 || term == 8;
        assert(calls == (normal ? 38u : 18u));
        link(check, true, usb | source | (3u << 16) | (2u << 29), false);
        assert(is(check.data, normal ? "host" : "unknown"));
        assert(is(check.repeater.state, normal ? "forced" : "unknown"));
    }
    rd = 8;
    rp = 2;
    auto conflict = take();
    link(conflict, true, usb | source | (3u << 16) | (2u << 29), false);
    assert(calls == 18 && conflict.attach == Status::Unknown && is(conflict.power, "unknown") &&
           is(conflict.data, "unknown") && is(conflict.repeater.state, "unknown"));
    rp = 0;
    failAt = 16;
    auto failed = take();
    assert(calls == 16 && failed.state == -4 && failed.failedPpid == 0x72b);
    failAt = 21;
    failed = take();
    assert(calls == 21 && failed.state == 2 && is(failed.repeater.state, "error") &&
           failed.failedPpid == 0x7fd);
    failAt = 28;
    failed = take();
    assert(calls == 28 && failed.state == 2 && failed.failedPpid == 0x72b);
    failAt = 0;
    regs[5] = 0;
    assert(is(take().repeater.state, "mixed"));
    regs[4] = 0;
    assert(is(take().repeater.state, "unforced"));
    regs[2] = 0;
    assert(is(take().repeater.state, "not-ready"));
    regs[3] = 0;
    assert(is(take().repeater.state, "off"));
    regs[2] = 0xff;
    assert(is(take().repeater.state, "invalid"));
    regs[2] = regs[3] = 0x80;
    cnfg[9] = 1;
    assert(is(take().repeater.state, "foreign") && calls == 18);
    cnfg[9] = 0;
    core[BR_APID_MAP / 4 + 10] = 0x7fd00;
    assert(is(take().repeater.state, "unmapped") && calls == 18);
    core[BR_APID_MAP / 4 + 10] = 0;
    change = 16;
    rejected(take(), "mismatch=src untrusted=08/09");
    assert(calls == 16);
    change = 20;
    assert(is(take().repeater.state, "type") && calls == 20);
    change = 28;
    rejected(take(), "mismatch=misc-rep1 untrusted=6b/6a");
    assert(calls == 28);
    change = 38;
    rejected(take(), "mismatch=misc-rep2 untrusted=6b/6a");
    assert(calls == 38);
    change = 34;
    assert(is(take().repeater.state, "changed"));
    change = 0; remap = 21;
    assert(is(take().repeater.state, "changed") && calls == 21);
}

void observerFailure() {
    uint32_t core[0x3000 / 4]{}, cnfg[0x4000 / 4]{}, obs[0x6000 / 4]{};
    const br_arbiter a{core, cnfg, 0};
    core[0] = 0x70000001;
    core[BR_FEATURES / 4] = 768;
    core[BR_APID_MAP / 4 + 23] = 0x170100;
    core[BR_APID_MAP / 4 + 767] = 0x1072b00;
    auto *ch = obs + 23 * BR_OBS_APID_STRIDE / 4;
    char text[512]{};
    // Stop before a transaction or after it completes. Never turn a
    // cancelled observation into a bus timeout or poison the next one.
    ch[BR_STATUS / 4] = BR_STATUS_DONE;
    ch[BR_RDATA0 / 4] = 0x51;
    for (unsigned stop = 1; stop <= 3; ++stop) {
        ch[BR_CMD / 4] = 0;
        unsigned checks = 0;
        const auto s = sampleMapped(a, obs, [&](){ return ++checks != stop; });
        assert(s.state == -9 && s.failedApid == -1 && s.attach == Status::Unknown);
        assert(ch[BR_CMD / 4] == (stop <= 2 ? 0u : br_cmd(BR_OP_EXT_READL, 4, 0)));
    }
    // FAILED, DENIED and DROPPED all return 2. Preserve all the bits,
    // including any upper bits. An error leaves the byte unchanged.
    for (unsigned flags = 2; flags <= 14; flags += 2) {
        const uint32_t status = 0x80000001u | flags;
        ch[BR_STATUS / 4] = status;
        uint8_t byte = 0xaa;
        assert(br_read8(obs, &a, 23, 4, &byte) == 2 && byte == 0xaa);
        ch[BR_CMD / 4] = 0;
        const auto s = sampleMapped(a, obs, [](){ return true; });
        assert(ch[BR_CMD / 4] == br_cmd(BR_OP_EXT_READL, 4, 0));
        assert(s.state == -4 && s.attach == Status::Unknown && s.failedApid == 23 &&
               s.failedPpid == 0x701 && s.failedReg == 4 && s.failedStatus == status);
        ch[BR_STATUS / 4] = BR_STATUS_DONE;
        const int n = nx_port_live::format(text, sizeof text, s, snprintf);
        assert(n > 0 && strstr(text, "st=-4 attached=unknown") && !strstr(text, "mismatch="));
        assert(!strstr(text, "sm_e0=") && !strstr(text, "misc_bit7_raw="));
        char expected[80];
        snprintf(expected, sizeof expected, " spmi=%08x apid=23 ppid=701 reg=04", status);
        assert(strstr(text, expected));
        assert(nx_port_live::format(text, n, s, snprintf) == -1 && !text[0]);
    }
    // Equal return codes and byte semantics with and without a status sink.
    uint32_t failure = 0;
    uint8_t byte = 0;
    ch[BR_RDATA0 / 4] = 0x51;
    assert(!br_read8_status(obs, &a, 23, 4, &byte, &failure) && byte == 0x51 && !failure);
    assert(!br_wait(ch));
    ch[BR_STATUS / 4] = 0x84;
    assert(br_read8_status(obs, &a, 23, 4, &byte, &failure) == 1 && failure == 0x84 && byte == 0x51);
    assert(br_wait(ch) == 1);
}

void live() {
    uint32_t core[0x3000 / 4]{}, cnfg[0x4000 / 4]{};
    const br_arbiter a{core, cnfg, 0};
    core[0] = 0x70000001;
    core[BR_FEATURES / 4] = 768;
    core[BR_APID_MAP / 4] = 0x170100;
    core[BR_APID_MAP / 4 + 767] = 0x1072b00;
    unsigned calls = 0;
    int error = 0;
    auto read = [&](int apid, uint8_t offset, uint8_t *value) {
        constexpr unsigned regs[] = {4, 5, 4, 5, 11, 6, 10, 11};
        constexpr uint8_t bytes[] = {0x51, 0x47, 2, 0xae, 0xa9, 2, 0x19, 0xa9};
        const unsigned i = error ? 0 : calls % 8;
        ++calls;
        assert(apid == (i < 2 ? 0 : 767) && offset == regs[i]);
        *value = bytes[i];
        return error;
    };
    {
        nx_usb::ObserverGuard held;
        assert(held.ready() && sample(a, read).state == -8 && !calls);
    }
    assert(sample(a, read).attach == Status::Attached && calls == 16);
    error = 2;
    assert(sample(a, read).state == -4 && calls == 17);
    error = 1;
    assert(sample(a, read).state == -3 && calls == 18);
    assert(sample(a, read).state == -8 && calls == 18);
}
} // namespace

int main() {
    unplugAndReplug();
    partners();
    onlineDirectCable();
    poweredDock();
    ccEvidence();
    invalid();
    output();
    vconnFault();
    openPort();
    repeater();
    observerFailure();
    live();
    return 0;
}
