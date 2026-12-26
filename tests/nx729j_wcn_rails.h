// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included by nx729j_wcn_host.cpp after the production observer and MMIO stubs.
#include "WcnPower.h"
#include <stdlib.h>

// Exercise the production radio-owner entry points. Even a failed first
// request must stop before clock programming or the legacy rollback path.
using IOLock = int;
IOLock *IOLockAlloc() { abort(); }
void IOLockFree(IOLock *) { abort(); }
void IOLockLock(IOLock *) { abort(); }
void IOLockUnlock(IOLock *) { abort(); }
void pmicPrepare() { abort(); }
int powerRails(bool, bool, bool = true) { abort(); }
uint32_t native_wifi_pmic[24];
#include "WcnPower.inc"

static uint8_t *const db = reinterpret_cast<uint8_t *>(cmdDb);
static uint8_t *entry(unsigned i) { return db + 144 + i * 24; }
static void put16(uint8_t *p, uint32_t v) { p[0] = uint8_t(v); p[1] = uint8_t(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, v); put16(p + 2, v >> 16); }
static void fixture() {
    reset();
    rails = 1;
    wireProfile = drvLocks = drvUnlocks = 0;
    grantDrv = true;
    for (auto &field : nx_wcn_drv2) field = 0;
    for (auto &field : nx_wcn_rails) field = 0;
    nx_wcn_rails[5] = -1;
    memset(rsc, 0, sizeof rsc);
    rsc[0] = 0x30000;
    rsc[0xd28 / 4] = 1;
    rsc[0xd04 / 4] = 6; // pending active TCS1 and TCS2 are not TCS0
    memset(cmdDb, 0, sizeof cmdDb);
    put32(db, 1);
    put32(db + 4, QCOM_CMD_DB_MAGIC);
    const char *const names[] = {
        "smpg5", "ldob15", "smpg2", "smpe4", "smpg4", "smpg6",
        "ldoe1", "ldoe3", "ldog1", "ldog3", "ldod1", "ldob17", "cx.lvl", "mx.lvl", "SN7",
    };
    for (unsigned i = 0; i < 15; ++i) {
        const unsigned kind = i < 12 ? 4 : i < 14 ? 3 : 5;
        uint8_t *slave = db + (i < 12 ? 8 : i < 14 ? 24 : 40);
        put16(slave, kind);
        put16(slave + 2, 24 * (i < 12 ? 0 : i < 14 ? 12 : 14));
        put16(slave + 4, 0x400);
        put16(slave + 6, i < 12 ? 12 : i < 14 ? 2 : 1);
        memcpy(entry(i), names[i], strlen(names[i]));
        put32(entry(i) + 16, kind * 0x10000 + 16 * i);
        if (i < 12) continue;
        put16(entry(i) + 20, 8);
        put16(entry(i) + 22, 8 * i);
        uint8_t *aux = db + 144 + 0x400 + 8 * i;
        if (kind == 3) {
            put16(aux + 2, 0x40);
            put16(aux + 4, 0x100);
        } else {
            put32(aux, 1000); // upper half zero: do not decode as ARC levels
            put16(aux + 4, 16);
        }
    }
}

static void sample(int st, int err, int wcn = 63, int guard = 63, int pcie = 7, int tcs = 1) {
    static uint32_t savedDb[sizeof cmdDb / 4], savedRsc[sizeof rsc / 4];
    memcpy(savedDb, cmdDb, sizeof cmdDb);
    memcpy(savedRsc, rsc, sizeof rsc);
    memcpy(savedGcc, gccRegs, sizeof gccRegs);
    sheng_wifi_probe();
    assert(__atomic_load_n(&nx_wcn_rails[0], __ATOMIC_ACQUIRE) == st);
    assert(nx_wcn_rails[1] == err && nx_wcn_rails[2] == wcn && nx_wcn_rails[3] == guard);
    assert(nx_wcn_rails[4] == pcie && nx_wcn_rails[5] == tcs);
    assert(lines == 5 && !strncmp(logLines[3], "NXWCN gcc ", 10) && !strncmp(logLines[4], "NXWCN rails ", 12));
    assert(!macs && !powers && native_wifi_stats[0] == 2);
    for (auto v : nx_wcn_gcc) assert(v >= 0); // independent of later cmd-db / RSC failure
    assert(railQueries == 1 && allocations == 1 && frees == unsigned(!outOfMemory));
    assert(maps == (outOfMemory ? 3u : 4u) && releases == maps);
    assert(!memcmp(savedDb, cmdDb, sizeof cmdDb) && !memcmp(savedRsc, rsc, sizeof rsc));
    assert(!memcmp(savedGcc, gccRegs, sizeof gccRegs) && !memcmp(savedTlmm, tlmmRegs, sizeof tlmmRegs));
    nxWcnReadRails();
    assert(allocations == 1 && lines == 5); // snapshot is published only once
}

static void checkDomains() {
    const unsigned cfg[] = {0x6b008, 0x6c004, 0x39008, 0x5001c};
    const unsigned cbcr[] = {0x39018, 0x39088, 0x3908c, 0x39028, 0x39024};
    for (unsigned mask = 0; mask < 32; ++mask) {
        fixture();
        for (unsigned i = 0; i < 4; ++i) {
            const unsigned pair = (mask + i) % 4;
            // GDSCR.PWR_ON intentionally contradicts CFG_GDSCR.POWER_UP_COMPLETE.
            gccRegs[(cfg[i] - 4) / 4] = (pair & 2) ? 0 : 0x80000000u;
            gccRegs[cfg[i] / 4] = 0xfffe7fffu | (pair << 15);
        }
        gccRegs[0x39000 / 4] = 0xfffffffeu | (mask & 1);
        for (unsigned i = 0; i < 5; ++i)
            gccRegs[cbcr[i] / 4] = (mask & (1u << i)) ? 0xffffffffu : 0u;
        sample(2, 0);
        assert(__atomic_load_n(&native_wifi_stats[0], __ATOMIC_ACQUIRE) == 2);
        assert(native_wifi_stats[3] == gccRegs[0x6b004 / 4]); // preserve the PE format
        for (unsigned i = 0; i < 4; ++i) assert(nx_wcn_gcc[i] == int((mask + i) % 4));
        assert(nx_wcn_gcc[4] == int(mask & 1) && nx_wcn_gcc[5] == int(mask));
    }
    assert(!strcmp(logLines[3], "NXWCN gcc pcie=3/0 usb=1/2 reset=1 off=1f\n"));
}

static void checkRails() {
    for (unsigned radio = 0; radio < 3; ++radio) {
        const int error = radio == 2 ? EINVAL : ENOTSUP;
        assert(sheng_wcn_power_get(radio) == error);
        assert(sheng_wcn_power_put(radio) == error);
    }
    assert(!gWcnOwners && !gWcnLock);
    fixture();
    stage = 2;
    sheng_wifi_probe();
    assert(!starts && !maps && !allocations && !railQueries);
    for (auto v : nx_wcn_gcc) assert(v == -1);
    fixture();
    rails = 2;
    sheng_wifi_probe();
    assert(starts == 1 && maps == 2 && !allocations && !nx_wcn_rails[0]);
    for (auto v : nx_wcn_gcc) assert(v == -1);
    checkDomains();
    assert(!nx_wcn_drv2[0] && !drvLocks);
    fixture();
    wireProfile = 4;
    rsc[0xc / 4] = (16u << 27) | (8u << 12);
    rsc[0xd00 / 4] = 1;
    rsc[0xfc8 / 4] = rsc[0x1268 / 4] = 1;
    rsc[0x1260 / 4] = 7;
    sample(2, 0);
    assert(drvLocks == 1 && drvUnlocks == 1);
    assert(nx_wcn_drv2[0] == -6 && nx_wcn_drv2[1] == 0x104 && nx_wcn_drv2[2] == -1);
    assert(nx_wcn_drv2[4] == 1 && nx_wcn_drv2[5] == 6 && nx_wcn_drv2[8] == 7);
    fixture();
    wireProfile = 4;
    grantDrv = false;
    sample(2, 0);
    assert(drvLocks == 1 && !drvUnlocks && nx_wcn_drv2[0] == -1 && nx_wcn_drv2[2] == -1);
    fixture();
    sample(2, 0);
    fixture();
    outOfMemory = true;
    sample(-1, -12, 0, 0, 0);
    fixture();
    failMap = 3;
    sample(-1, -5, 0, 0, 0);
    fixture();
    failMap = 4;
    sample(-1, -5, 63, 63, 7, -1);
    fixture();
    cmdDb[1] = 0;
    sample(-2, QcomRpmhNoDb, 0, 0, 0);
    for (unsigned i = 0; i < 15; ++i) {
        fixture();
        entry(i)[0] = 'z';
        int masks[3] = {63, 63, 7};
        masks[i / 6] &= ~(1 << (i % 6));
        sample(-2, QcomRpmhMissing, masks[0], masks[1], masks[2]);
    }
    fixture();
    put32(entry(4) + 16, 0x40074); // smpg4 aliases ldoe3 enable offset
    sample(-2, QcomRpmhCorrupt, 47, 61);
    fixture();
    put32(entry(0) + 16, 0x30010);
    sample(-2, QcomRpmhCorrupt, 62);
    fixture();
    put16(db + 46, 2); // duplicate SN7 record
    memcpy(entry(15), entry(14), 24);
    sample(-2, QcomRpmhCorrupt, 63, 63, 3);
    fixture();
    put16(db + 144 + 0x400 + 14 * 8 + 4, 0);
    sample(-2, QcomRpmhCorrupt, 63, 63, 3);
    fixture();
    put16(db + 144 + 0x400 + 12 * 8 + 4, 0xff);
    sample(-2, QcomRpmhNoLevel, 63, 63, 6);
    fixture();
    put16(db + 14, 65535);
    sample(-2, QcomRpmhCorrupt, 0, 0, 0);
    fixture();
    rsc[0] = 0x20000;
    sample(-3, -95, 63, 63, 7, -1);
    for (unsigned state = 0; state < 8; ++state) {
        fixture();
        rsc[0xd28 / 4] = state & 1;
        rsc[0xd2c / 4] = state & 2 ? 0x80 : 0;
        rsc[0xd04 / 4] |= state >> 2;
        sample(state == 1 ? 2 : -3, state == 1 ? 0 : -16, 63, 63, 7, int(state));
    }
}
