// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "NxWifiStream.h"
#include <assert.h>
#include <string.h>

namespace {
constexpr unsigned cb = 0x81000;
constexpr nx_wifi::DmaLayout window{0x101040000, 0x182000000, 96u << 20};
uint64_t tables[1024];
uint32_t regs[0xd0000 / 4];
struct Trace {
    struct Step { unsigned reg, value; };
    Step ops[8192]{};
    unsigned count=0;
    void record(unsigned reg,unsigned value) {
        assert(count<8192);
        ops[count++]={reg,value};
    }
    bool same(const Trace &t) const {
        if (count!=t.count || !count) return false;
        for (unsigned i=0;i<count;++i)
            if (ops[i].reg!=t.ops[i].reg || ops[i].value!=t.ops[i].value) return false;
        return true;
    }
};
Trace reference, mirror;
struct Io {
    Trace *trace=nullptr;
    bool unrelatedChange=false;
    unsigned stores = 0, reject = 0, delays = 0;
    bool on = false, corrupt = false, alias = false, maskVmid = false, stall = false;
    bool drift = false, wrongBase = false, driftCtl = false, driftLive = false;
    bool va64 = false, stuckCtl = false;
    uint32_t tcr2Delta = 0;
    unsigned tcr2Reads = 0, driftAt = 0;
    uint32_t enabled = 0xc01027, afterSync = 0, beforeRoute = 0, afterRoute = 0;
    uint32_t cr = 0x2c0406;
    nx_wifi::Report report{};
    bool idle() const { return !on; }
    bool read(unsigned off, uint32_t &out) {
        assert(!(off & 3) && off < sizeof regs);
        if (off >= 0x80000) assert((off & 4095) < 0x800 && (off & 4095) != 0x50);
        out = regs[off/4];
        if (off == cb + 0x10 && ++tcr2Reads == driftAt) out ^= 0x60;
        if (trace) trace->record(off,out);
        return true;
    }
    bool write(unsigned off, uint32_t value) {
        if (trace) trace->record(off|0x80000000u,value);
        assert(off == 0x800 || off == 0xc00 || off == 0x1804 || off == 0x1004 ||
               (off >= cb && off <= cb + 0x7f0));
        if (++stores == reject) return false;
        if (off == cb + 0x10) {
            assert(value == 0x38001);
            value ^= tcr2Delta;
        }
        if (stores == 1) {
            assert(off == cb && !value && !regs[0x1804/4] && !regs[0x1004/4]);
            if (stuckCtl) value = regs[cb/4];
        } else if (off == cb) {
            assert(value == 0xc01027);
            value = enabled;
        }
        if (va64 && off == 0x1804) {
            assert(!regs[cb/4]);
            regs[(cb+0x58)/4] = 0x400;
            regs[cb/4] |= 6;
        }
        if (off == cb + 0x7f0) regs[(cb+0x58)/4] |= afterSync;
        if (off == 0xc00) {
            if (driftLive) regs[cb/4] ^= 0x1000;
            regs[(cb+0x58)/4] |= beforeRoute;
        }
        if (off == 0x1004 && maskVmid) value &= ~255u;
        if (off == cb + 0x20 && wrongBase) value ^= 0x1000;
        if (off == cb + 0x30) assert(value == 0x80a03020);
        if (off == cb + 0x7f0 && stall) regs[(cb+0x7f4)/4] = 1;
        if (off == 0xc00 && alias) regs[0x810/4] = 0x80011400;
        if (off == 0x800) {
            assert(value == 0x80001401 && regs[0xc00/4] == 1);
            assert(regs[cb/4] == enabled && !regs[(cb+0x7f4)/4]);
            regs[(cb+0x58)/4] |= afterRoute;
            if (corrupt) tables[7] = 3;
        }
        regs[off/4] = value;
        return true;
    }
    bool clean() {
        if (unrelatedChange) regs[0x808/4]^=1;
        if (drift) regs[0] ^= 0x10000;
        if (driftCtl) regs[cb/4] ^= 0x1000;
        return true;
    }
    void delay() { ++delays; }
};
int run(Io &io, bool &retain) {
    memset(regs, 0, sizeof regs);
    regs[0] = io.cr;
    regs[0x20/4] = 0x4c017e69;
    regs[0x24/4] = 0x60000046;
    regs[0x28/4] = 0x5111;
    regs[0x808/4] = 0x80000060;
    regs[0xc08/4] = 68;
    regs[0x1000/4+68] = 0x10000;
    regs[0x1800/4+68] = 1;
    if (io.va64) {
        regs[cb/4] = 0x2792e310;
        regs[(cb+0x58)/4] = 0x200;
    }
    assert(window.build(tables));
    nx_wifi::Selection pick{};
    retain = false;
    const int rc = nx_wifi::attach(io, window, tables, pick, retain, &io.report);
    assert(regs[0x808/4] == (io.unrelatedChange?0x80000061:0x80000060) && regs[0xc08/4] == 68);
    assert(retain == (io.stores != 0));
    if (rc == 2) assert(pick.bank == 1 && pick.slot == 0 && pick.vmid && pick.asid);
    return rc;
}
}
int main() {
    bool retained = false;
    Io good;
    assert(run(good, retained) == 2 && retained && regs[0x800/4] == 0x80001401);
    for (unsigned failure=0;failure<=good.stores+1;++failure) {
        Io a{},b{};
        nx_rpc::Capture audit{};
        a.trace=&reference;
        b.trace=&mirror;
        a.trace->count=b.trace->count=0;
        b.report.rpc=&audit;
        a.reject=b.reject=failure;
        a.unrelatedChange=b.unrelatedChange=failure>good.stores;
        bool ra=false,rb=false;
        const int r1=run(a,ra);
        const int r2=run(b,rb);
        assert(ra==rb && r1==r2 && a.trace->same(*b.trace));
        assert(a.report.control==b.report.control && a.report.liveCtl==b.report.liveCtl &&
               a.report.fail==b.report.fail && a.report.skip==b.report.skip);
        nx_rpc::Snapshot s{};
        if (a.unrelatedChange) assert(r2==2 && !audit.describe(s));
        else assert(audit.describe(s) && !s.active && !s.staged && !s.sameBank);
    }
    for (unsigned i = 1; i <= good.stores; ++i) {
        Io bad;
        bad.reject = i;
        assert(run(bad, retained) < 0 && retained && !regs[0x800/4] && bad.stores == i);
    }
    Io live;
    live.on = true;
    assert(run(live, retained) == -11 && !retained);
    Io changed;
    changed.corrupt = true;
    assert(run(changed, retained) == -20 && retained);
    Io alias;
    alias.alias = true;
    assert(run(alias, retained) == -19 && !regs[0x800/4]);
    Io masked;
    masked.maskVmid = true;
    assert(run(masked, retained) == -15 && !regs[0x800/4]);
    assert(masked.report.fail == 0x1004 && masked.report.diff == 1);
    Io wrong;
    wrong.wrongBase = true;
    assert(run(wrong, retained) == -16 && !regs[0x800/4]);
    assert(wrong.report.fail == cb + 0x20 && !wrong.report.diff);
    Io alt;
    alt.cr = 0x2f0406;
    assert(run(alt, retained) == 2 && alt.report.control == alt.cr);
    Io unsafe;
    unsafe.cr = 0x3f0406;
    assert(run(unsafe, retained) == -3 && !unsafe.stores && unsafe.report.control == unsafe.cr);
    Io drift;
    drift.drift = true;
    assert(run(drift, retained) == -14 && !drift.stores && !retained);
    Io timeout;
    timeout.stall = true;
    assert(run(timeout, retained) == -17 && timeout.delays == 1000 && !regs[0x800/4]);
    Io dormantDrift;
    dormantDrift.driftCtl = true;
    assert(run(dormantDrift, retained) == -14 && !dormantDrift.stores);
    Io stale;
    stale.va64 = stale.stuckCtl = true;
    assert(run(stale, retained) == -15 && retained && stale.stores == 1 &&
           stale.report.fail == cb && stale.report.diff == 0x2792e310 && !regs[0x800/4]);
    const uint32_t goodCtl[] = {0xc01027, 0xc00027, 0x1027, 0x27};
    for (auto ctl : goodCtl) {
        Io formatted;
        formatted.va64 = true;
        formatted.enabled = ctl;
        assert(run(formatted, retained) == 2 && formatted.report.fsr == 0x400);
        assert(formatted.report.initialCtl == 0x2792e310 && formatted.report.liveCtl == ctl);
    }
    const uint32_t badCtl[] = {0, 0x26, 0x7, 0x67, 0x400027, 0x800027, UINT32_MAX};
    for (auto ctl : badCtl) {
        Io bad;
        bad.enabled = ctl;
        assert(run(bad, retained) == -18 && !regs[0x800/4] && bad.report.fail == cb);
    }
    Io unstable;
    unstable.driftLive = true;
    assert(run(unstable, retained) == -19 && !regs[0x800/4] && unstable.report.diff == 0x1000);
    Io fault;
    fault.afterSync = 0x500;
    assert(run(fault, retained) == -18 && !regs[0x800/4] && fault.report.fsr == 0x500);
    Io format;
    format.afterSync = 0x200;
    assert(run(format, retained) == -18 && !regs[0x800/4]);
    Io stalled;
    stalled.beforeRoute = 0x40000400;
    assert(run(stalled, retained) == -19 && !regs[0x800/4]);
    Io multi;
    multi.afterRoute = 0x80000400;
    assert(run(multi, retained) == -20 && retained);

    // The R3 capture stopped at TCR2. Model both known stable values,
    // including the later, independent SCTLR and FSR readback variants.
    for (unsigned mode = 0; mode < 2; ++mode) {
        Io phone;
        phone.va64 = true;
        phone.enabled = 0x27;
        phone.tcr2Delta = mode ? 0x60 : 0;
        assert(run(phone, retained) == 2 && retained && phone.tcr2Reads == 5);
        assert(phone.report.tcr2 == (mode ? 0x38061u : 0x38001u));
        assert(!phone.report.fail && !phone.report.diff);
        for (unsigned n = 2; n <= 5; ++n) {
            Io flaky;
            flaky.tcr2Delta = phone.tcr2Delta;
            flaky.driftAt = n;
            const int rc = run(flaky, retained);
            assert(rc == (n <= 3 ? -18 : n == 4 ? -19 : -20) && retained);
            assert(flaky.report.fail == cb + 0x10 && flaky.report.diff == 0x60);
            assert(flaky.report.tcr2 == phone.report.tcr2);
            if (n < 5) assert(!regs[0x800/4]);
            if (n == 2) assert(!regs[cb/4]);
        }
        for (unsigned bit = 0; bit < 32; ++bit) {
            Io bad;
            bad.tcr2Delta = phone.tcr2Delta ^ (1u << bit);
            assert(run(bad, retained) == -16 && retained && !regs[0x800/4]);
            assert(bad.report.fail == cb + 0x10 && bad.report.diff == bad.tcr2Delta);
            assert(!regs[cb/4] && !regs[(cb+0x30)/4] && !regs[0xc00/4]);
        }
    }
}
