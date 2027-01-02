// SPDX-License-Identifier: BSD-2-Clause-Patent
// Synthetic SPMI observer. No hardware access, no firmware or power votes.
#include "NxHostRails.h"
#include <assert.h>
#include <string.h>

namespace {
using nx_usb::hostrails::Report;
constexpr unsigned ppid[] = {0x6aa, 0x1cf, 0x4c1, 0x4c3, 0x1c5};
constexpr unsigned mv[] = {1856, 1800, 896, 1200, 3104};
// L5B 04b3 and all VSET_VALID/status bytes are simulated.
constexpr unsigned kind[] = {0x1c11, 0x04ae, 0x04ad, 0x04ad, 0x04b3};
constexpr unsigned order[] = {0, 1, 2, 3, 4, 4, 3, 2, 1, 0};
constexpr uint8_t offsets[] = {4, 5, 8, 0x46, 0x40, 0x41, 0x42, 0x43, 8, 0x46, 4, 5};
struct Fixture {
    uint32_t core[0x3000 / 4]{}, cnfg[0x4000 / 4]{};
    br_arbiter arb{core, cnfg, 0};
    int apid[5] = {767, 8, 0, 124, 512};
    uint8_t regs[5][0x47]{};
    unsigned calls = 0, fault = 120, remap = 0;
    int error = 0;
    uint8_t flip = 0;
    uint32_t &map(int id) { return core[BR_APID_MAP / 4 + id]; }
    void set(unsigned i, unsigned req, unsigned valid) {
        auto *r = regs[i];
        r[0x40] = uint8_t(req); r[0x41] = uint8_t(req >> 8);
        r[0x42] = uint8_t(valid); r[0x43] = uint8_t(valid >> 8);
    }
    Fixture() {
        core[0] = 0x70000001;
        core[1] = 768;
        for (unsigned i = 0; i < 5; ++i) {
            map(apid[i]) = 0x1000000 | (ppid[i] << 8);
            cnfg[apid[i]] = 2;
            regs[i][4] = uint8_t(kind[i] >> 8);
            regs[i][5] = uint8_t(kind[i]);
            regs[i][8] = i ? 0x80 : 0x87;
            regs[i][0x46] = 0x80;
            set(i, mv[i], mv[i]);
        }
        map(768) = map(767);
    }
    Report run() {
        calls = 0;
        return nx_usb::hostrails::inspect(arb, [&](int id, uint8_t reg, uint8_t *out) {
            const unsigned n = calls++;
            assert(n < 120 && reg == offsets[n % 12] && out);
            const unsigned i = order[n / 12];
            assert(id == apid[i] && ((map(id) >> 8) & 0xfff) == ppid[i]);
            *out = regs[i][reg];
            if (n != fault) return 0;
            *out ^= flip;
            if (remap == 1) map(id) ^= 1u << 24;
            if (remap == 2) cnfg[id] ^= 1;
            if (remap == 3) --core[1];
            if (remap == 4) map(apid[(i + 1) % 5]) ^= 1u << 8;
            if (remap == 5) { map(44) = map(id); cnfg[44] = 1; }
            return error;
        });
    }
    void reject(int state, unsigned page, unsigned n) {
        const auto r = run();
        assert(!r.ready() && r.state == state && r.page == page && calls == n);
    }
};

void routing() {
    assert(!Report{}.ready());
    Fixture f, baseline;
    const auto r = f.run();
    assert(r.ready() && r.state == Report::Stable && !r.page && f.calls == 120);
    assert(!memcmp(f.core, baseline.core, sizeof f.core) &&
           !memcmp(f.cnfg, baseline.cnfg, sizeof f.cnfg) &&
           !memcmp(f.regs, baseline.regs, sizeof f.regs));
    for (unsigned i = 0; i < 5; ++i) {
        const auto &v = r.rail[i];
        assert(v.kind == kind[i] && v.requested == mv[i] && v.applied == mv[i]);
        assert(v.enable == 0x80 && v.status == (i ? 0x80808080 : 0x87878787));
        Fixture bad;
        if (i == 0) bad.arb.ee = 1;
        if (i == 1) bad.arb.core = nullptr;
        if (i == 2) bad.arb.cnfg = nullptr;
        if (i == 3) ++bad.core[0];
        if (i == 4) ++bad.core[1];
        bad.reject(Report::Layout, 0, 0);
        Fixture absent, invalid, duplicate;
        absent.map(absent.apid[i]) = 0;
        absent.reject(Report::Channel, ppid[i], 0);
        invalid.cnfg[invalid.apid[i]] = UINT32_MAX;
        invalid.reject(Report::Channel, ppid[i], 0);
        duplicate.map(44) = duplicate.map(duplicate.apid[i]);
        duplicate.cnfg[44] = 1;
        duplicate.reject(Report::Channel, ppid[i], 0);
        duplicate.cnfg[44] = duplicate.cnfg[duplicate.apid[i]] = 0;
        duplicate.reject(Report::Channel, ppid[i], 0);
        duplicate.cnfg[duplicate.apid[i]] = 2;
        duplicate.apid[i] = 44;
        assert(duplicate.run().ready());
    }
    f.regs[4][8] = 0; // No sampled readiness survives between invocations.
    f.reject(Report::NotReady, ppid[4], 51);
}

void integrity() {
    for (unsigned n = 0; n < 120; ++n) {
        const unsigned i = order[n / 12], p = ppid[i];
        for (int code = 1; code <= 2; ++code) {
            Fixture f;
            f.fault = n; f.error = code;
            f.reject(code == 1 ? Report::TimedOut : Report::ReadError, p, n + 1);
        }
        for (unsigned mode = 1; mode <= 4; ++mode) {
            Fixture f;
            f.fault = n; f.remap = mode;
            f.reject(Report::Unstable, mode == 4 ? ppid[(i + 1) % 5] : p, n + 1);
        }
        Fixture f;
        f.fault = n; f.flip = 1;
        const unsigned off = offsets[n % 12];
        if (off == 4 || off == 5) {
            f.reject(n < 60 && n % 12 < 2 ? Report::Type : Report::Unstable,
                     p, n + 1 + unsigned(off == 4));
        } else if (off == 8) {
            f.reject(Report::Unstable, p, n < 60 && n % 12 == 2 ? n + 7 : n + 1);
            f.flip = 8;
            if (i == 0) {
                const auto r = f.run();
                assert(r.ready() && r.rail[0].status != 0x87878787);
            } else f.reject(Report::Unstable, p, n < 60 && n % 12 == 2 ? n + 7 : n + 1);
        } else if (off == 0x46) f.reject(Report::NotReady, p, n + 1);
        else f.reject(Report::Unstable, p, 120 - i * 12);
    }
    Fixture changed;
    changed.fault = 119; changed.remap = 5;
    changed.reject(Report::Unstable, ppid[0], 120);
    Fixture subtype;
    subtype.fault = 59; subtype.flip = 0xb3 ^ 0x90;
    subtype.reject(Report::Unstable, ppid[4], 60);
}

void grouped() {
    // Five rails, forward and reverse. TYPE:SUBTYPE, brackets,
    // VSET/VSET_VALID, brackets, TYPE:SUBTYPE = seven transactions.
    constexpr unsigned width[]={2,1,1,4,1,1,2}, reg[]={4,8,0x46,0x40,8,0x46,4};
    const auto run=[&](Fixture &f,unsigned cut=70,int error=0,unsigned change=0) {
        return nx_usb::hostrails::inspect<true>(f.arb,[&](int id,uint8_t off,unsigned n,uint32_t *v) {
            const unsigned at=f.calls++,i=order[at/7];
            assert(at<70 && id==f.apid[i] && n==width[at%7] && off==reg[at%7]);
            *v=0;
            for (unsigned j=0;j<n;++j) *v|=uint32_t(f.regs[i][off+j])<<(8*j);
            if (at!=cut) return 0;
            if (change==1) f.map(id)^=0x1000000;
            if (change==2) f.cnfg[id]^=1;
            if (change==3) f.map(44)=f.map(id);
            if (change==4) *v^=1;
            if (change==5) *v|=1u<<31;
            return error;
        });
    };
    Fixture f,ref;
    const auto compact=run(f), full=ref.run();
    assert(f.calls==70 && ref.calls==120 && compact.ready() && !memcmp(&compact,&full,sizeof compact));
    for (unsigned n=0;n<70;++n) {
        for (int rc=1;rc<=2;++rc) {
            Fixture broken;
            auto r=run(broken,n,rc);
            assert(!r.ready() && r.page==ppid[order[n/7]] && broken.calls==n+1);
            assert(r.state==(rc==1?Report::TimedOut:Report::ReadError));
        }
        for (unsigned change=1;change<=5;++change) {
            Fixture bad;
            const auto result=run(bad,n,0,change);
            assert(!result.ready() && result.page==ppid[order[n/7]]);
            if (change<=2) assert(bad.calls==n+1);
        }
    }
    // One scan must agree with the original per-PPID search including
    // competing foreign owners and multiple local owners.
    for (unsigned i=0;i<5;++i) for (unsigned mask=0;mask<64;++mask) {
        Fixture t;
        for (int j=0;j<3;++j) {
            const int id=41+j;
            if (mask&(1u<<j)) t.map(id)=t.map(t.apid[i]);
            t.cnfg[id]=(mask&(8u<<j))?0:3;
        }
        bool local=false;
        const int id=nx_wcn::observerId(t.arb,768,ppid[i],local);
        nx_usb::sense_detail::Channel channels[5]{};
        unsigned page=0;
        bool valid=nx_usb::hostrails::select(t.arb,channels,page);
        assert(valid==(id>=0));
        assert(valid?channels[i].apid==id:page==ppid[i]);
    }
}

void limits() {
    for (unsigned i = 0; i < 5; ++i) {
        const unsigned p = ppid[i];
        constexpr uint8_t flags[] = {0, 0x7f, 0xa0, 0xc0, 0xff};
        for (auto bad : flags) {
            Fixture f;
            f.regs[i][8] = bad;
            f.reject(Report::NotReady, p, 12 * i + 3);
            f.regs[i][8] = 0x80;
            f.regs[i][0x46] = bad;
            f.reject(Report::NotReady, p, 12 * i + 4);
        }
        Fixture mismatch;
        mismatch.set(i, mv[i], mv[i] + 8);
        mismatch.reject(Report::Mismatch, p, 120);
        constexpr unsigned levels[] = {0, 872, 880, 884, 888, 896, 904, 912, 920, 1200, 1792,
                                       1800, 1808, 1856, 1900, 2000, 2008, 3096, 3104, 3112, 65535};
        for (unsigned v : levels) {
            Fixture f;
            f.set(i, v, v);
            const bool ok = i == 0 ? v >= 1800 && v <= 2000 && !(v % 8) :
                            i == 2 ? v >= 880 && v <= 912 && !(v % 8) : v == mv[i];
            if (ok) assert(f.run().ready());
            else f.reject(Report::Range, p, 120);
        }
    }
    for (unsigned sub = 0; sub <= 255; ++sub) {
        Fixture f;
        f.regs[4][5] = uint8_t(sub);
        if ((sub >= 99 && sub <= 102) || (sub >= 122 && sub <= 125) ||
            (sub >= 144 && sub <= 147) || sub == 179) assert(f.run().ready());
        else f.reject(Report::Type, ppid[4], 50);
    }
}
void nonIntegral() {
    // All selectors are simulations, including the two nearest 8 mV steps.
    Fixture f;
    f.set(0,1860,1856);
    auto r=f.run();
    assert(r.ready() && r.verifiedStep && r.rail[0].requested==1860 && r.rail[0].applied==1856);
    f.regs[0][8]=0x80;
    f.reject(Report::Mismatch,ppid[0],120);
    f.regs[0][8]=0x8f;
    for (unsigned v=1792; v<=2008; ++v) {
        f.set(0,1860,v);
        r=f.run();
        assert(r.ready()==(v==1856 || v==1864) && r.verifiedStep==r.ready());
        assert(r.rail[4].requested==3104 && r.rail[4].applied==3104);
    }
    f.set(0,1860,1864);
    f.set(1,1800,1808);
    f.reject(Report::Mismatch,ppid[1],120);
    f.set(1,1800,1800);
    const auto packed=[&](unsigned fault,unsigned code) {
        f.calls=0;
        return nx_usb::hostrails::inspect<true>(f.arb,[&](int id,uint8_t reg,unsigned width,uint32_t *v) {
            unsigned i=0;
            while (i<5 && f.apid[i]!=id) ++i;
            assert(i<5);
            *v=0;
            const auto n=f.calls++;
            if (n>=67 && n<71) assert(i==0 && width==1 && reg==0x40+n-67);
            for (unsigned k=0;k<width;++k) *v|=uint32_t(f.regs[i][reg+k])<<(8*k);
            if (fault==n) { *v^=1; return int(code); }
            return 0;
        });
    };
    assert(packed(74,0).ready() && f.calls==74);
    for (unsigned n=67;n<71;++n) for (unsigned code=0;code<3;++code) {
        r=packed(n,code);
        assert(!r.ready() && r.page==ppid[0] && f.calls==n+1 && !r.rail[0].requested);
        assert(r.state==(code==1 ? Report::TimedOut : code==2 ? Report::ReadError : Report::Unstable));
    }
    f.set(0,1864,1860);
    f.reject(Report::Mismatch,ppid[0],120);
    f.set(0,1900,1904);
    f.reject(Report::Mismatch,ppid[0],120);
}
void comboRails() {
    using namespace nx_usb::hostrails;
    static_assert(pages[L3F]==0x5c3 && ComboCount==6 && Count==5);
    Fixture f;
    unsigned calls=0, fault=~0u, value=912, type=0xad, ready=0x80, enable=0x80;
    auto check=[&]() {
        calls=0;
        return inspect<true,true>(f.arb,[&](int id,uint8_t off,unsigned n,uint32_t *v) {
            ++calls;
            if (calls==fault) return 2;
            if (id==79) {
                assert(calls>=36 && calls<=49);
                if (off==4 && n==2) *v=4|(type<<8);
                else if (off==8 && n==1) *v=ready;
                else if (off==0x46 && n==1) *v=enable;
                else if (off==0x40 && n==4) *v=value|(value<<16);
                else assert(false);
            } else {
                unsigned i=0;
                while (i<5 && f.apid[i]!=id) ++i;
                assert(i<5 && off+n<=sizeof f.regs[i]);
                *v=0;
                for (unsigned k=0;k<n;++k) *v|=uint32_t(f.regs[i][off+k])<<(8*k);
            }
            return 0;
        });
    };
    auto absent=check();
    assert(absent.state==Report::Channel && absent.page==0x5c3 && !calls && f.run().ready());
    f.map(79)=0x1000000|(0x5c3u<<8); f.cnfg[79]=0;
    auto result=check();
    assert(result.ready() && calls==84 && result.rail[L3F].applied==912 && f.run().ready());
    for (fault=1;fault<=84;++fault) {
        auto r=check();
        assert(r.state==Report::ReadError && r.page && calls==fault);
        if (fault>=36 && fault<=49) assert(r.page==0x5c3);
    }
    for (value=850;value<930;++value)
        assert(check().ready()==(value>=880 && value<=912 && !(value&7)));
    value=896;
    type=0xae; assert(check().state==Report::Type);
    type=0xad; ready=0xa0; assert(check().state==Report::NotReady);
    ready=0x80; enable=0; assert(check().state==Report::NotReady);
    assert(f.run().ready());
    enable=0x80;
    f.map(99)=f.map(79); f.cnfg[99]=0;
    assert(check().state==Report::Channel && !calls && f.run().ready());
}
} // namespace

int main() { routing(); integrity(); grouped(); limits(); nonIntegral(); comboRails(); }
