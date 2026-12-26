// SPDX-License-Identifier: BSD-2-Clause-Patent
// Test the board survey with simulated device mappings. Nothing starts a DSP.
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "NxAdspLayout.h"
#include "QcomRpmh.h"
#include "QcomSmem.h"
#include "QcomSmp2p.h"
#include "NxSurveyConstants.inc"

using IOOptionBits = unsigned;
constexpr IOOptionBits kIOMapInhibitCache = 1, kIOMapReadOnly = 2;
struct Window { volatile uint8_t *va; };
Window gSmemW, gAoss, gRsc, gMutex, gIpcc;
QcomSmem gSmem;
QcomSmemPartition gPart;
int32_t native_adsp_stats[16];
int32_t nx_rsc_sample = -1;
void stage(int n) { native_adsp_stats[0] = n; }
void fail(int n, int err) { stage(-n); native_adsp_stats[1] = err; }
uint32_t smem[kSmemSize / 4], aoss[0x400 / 4], rsc[0x1000 / 4];
unsigned mode, maps, releases, failAt, logs, threads, tcsReads;
char logLine[160];

bool mapWindow(Window &w, uint64_t base, uint64_t size, IOOptionBits flags = kIOMapInhibitCache) {
    assert(flags == (kIOMapInhibitCache | kIOMapReadOnly));
    if (++maps == failAt) return false;
    if (&w == &gSmemW && base == 0x81d00000 && size == sizeof smem) w.va = reinterpret_cast<uint8_t *>(smem);
    else if (&w == &gAoss && base == 0xc300000 && size == sizeof aoss) w.va = reinterpret_cast<uint8_t *>(aoss);
    else if (&w == &gRsc && base == 0x17a20000 && size == sizeof rsc) w.va = reinterpret_cast<uint8_t *>(rsc);
    else abort();
    return true;
}
void unmap(Window &w) {
    if (w.va) ++releases;
    w = {};
}
uint32_t rd(const Window &w, uint64_t at) {
    if (&w == &gRsc && at) {
        assert(rsc[0] == 0x30000 && (at == 0xfc8 || at == 0xfcc || at == 0xd04));
        ++tcsReads;
    } else assert((&w == &gRsc && !at) || (&w == &gAoss && at <= 0x2c && !(at & 3)));
    return *reinterpret_cast<volatile uint32_t *>(w.va + at);
}
#define IOLog(...) do { ++logs; snprintf(logLine, sizeof logLine, __VA_ARGS__); } while (0)

using thread_t = void *;
using wait_result_t = int;
constexpr int KERN_SUCCESS = 0;
int kernel_thread_start(void (*fn)(void *, int), void *arg, thread_t *) {
    ++threads;
    fn(arg, 0);
    return KERN_SUCCESS;
}
void thread_deallocate(thread_t) {}
thread_t current_thread() { return nullptr; }
void thread_set_thread_name(thread_t, const char *) {}
bool PE_parse_boot_argn(const char *name, unsigned *value, size_t size) {
    assert(!strcmp(name, "adsp") && size == sizeof mode);
    *value = mode;
    return true;
}

// All of these are forbidden on the observational path.
void *gClientLock;
void *IOLockAlloc() { abort(); }
void sheng_qrtr_start() { abort(); }
void (*sheng_battery_probe)() = abort;
QcomRscLayout gLayout;
unsigned gClientCount;
struct Client { unsigned count; } gClients[1];
bool start() { abort(); }
bool startGlink() { abort(); }
unsigned waitEvents(unsigned) { abort(); }
void service(unsigned) { abort(); }
bool allowAlloc, locked;
bool lockSmem() { assert(allowAlloc && !locked); return locked = true; }
void unlockSmem() { assert(locked); locked = false; }
#include "NxSurvey.inc"

constexpr unsigned toc = (kSmemSize - 4096) / 4;
constexpr unsigned part = 4096 / 4;
void fixture(unsigned bytes = QCOM_SMP2P_ITEM_BYTES, unsigned padding = 0) {
    memset(smem, 0, sizeof smem);
    smem[toc] = 0x434f5424; smem[toc + 1] = 1; smem[toc + 2] = 1;
    smem[toc + 8] = part * 4; smem[toc + 9] = 4096;
    smem[toc + 11] = 2 << 16; smem[toc + 12] = 8;
    smem[part] = 0x54525024; smem[part + 1] = 2 << 16; smem[part + 2] = 4096;
    smem[part + 3] = 32 + 16 + bytes + padding; smem[part + 4] = 4096;
    smem[part + 8] = 0xa5a5 | (443u << 16); smem[part + 9] = bytes; smem[part + 10] = padding << 16;
    // Even truncated items have valid-looking data beyond their declared end.
    uint32_t payload[QCOM_SMP2P_ITEM_BYTES / 4] = {};
    QcomSmp2p state = {};
    qcom_smp2p_init_out(&state, payload, 2, 0);
    const int entry = qcom_smp2p_add_entry(&state, "slave-kernel");
    assert(entry == 0 && qcom_smp2p_update(&state, entry, 6, 6));
    memcpy(reinterpret_cast<uint8_t *>(&smem[part + 12]) + padding, payload, sizeof payload);
    aoss[0] = 0x4d41494c;
    aoss[3] = aoss[9] = 0xffff;
    rsc[0] = 0x30010000;
}

void run(unsigned arg, unsigned failMap = 0) {
    static uint32_t before[kSmemSize / 4];
    memcpy(before, smem, sizeof before);
    memset(native_adsp_stats, 0, sizeof native_adsp_stats);
    mode = arg; failAt = failMap;
    maps = releases = logs = threads = tcsReads = 0;
    sheng_adsp_probe();
    assert(!gSmemW.va && !gAoss.va && !gRsc.va && !gMutex.va && !gIpcc.va);
    assert(!gSmem.base && !gPart.size && !gClientLock);
    assert(!memcmp(before, smem, sizeof before));
    if (arg != 1) { assert(!threads && !logs && !maps); return; }
    assert(threads == 1 && logs == 1 && strstr(logLine, "NXADSP survey ") == logLine);
    assert(maps == (failMap ? failMap : 3) && releases == maps - (failMap ? 1 : 0));
    assert(tcsReads == ((!failMap && rsc[0] == 0x30000) ? 3u : 0u));
    if (!tcsReads) assert(nx_rsc_sample == -1);
    sheng_adsp_probe();
    assert(threads == 1 && logs == 1);
}

// Use a real pre-existing SMEM entry. qcom_smem_alloc reports Exists even
// for entries smaller than requested. Neither lookup nor reuse may change it.
void inherited(uint16_t id, uint32_t bytes, unsigned padding, bool valid) {
    fixture(bytes, padding);
    smem[toc + 9] = smem[part + 2] = smem[part + 4] = 65536;
    smem[part + 8] = 0xa5a5 | (uint32_t(id) << 16);
    static uint32_t before[kSmemSize / 4];
    memcpy(before, smem, sizeof smem);
    gSmemW.va = reinterpret_cast<uint8_t *>(smem);
    gSmem = {gSmemW.va, sizeof smem};
    assert(!qcom_smem_partition(&gSmem, QCOM_SMEM_HOST_APPS, kRemotePid, &gPart));
    uint32_t actual = 0;
    volatile uint8_t *data = item(id, &actual);
    assert((data != nullptr) == valid && actual == (valid ? bytes : 0));
    if (id == kItemOut || id == kItemGlinkDesc || id == kItemGlinkTx) {
        const unsigned request = id == kItemOut ? QCOM_SMP2P_ITEM_BYTES : id == kItemGlinkDesc ? 32 : kGlinkFifo;
        allowAlloc = true;
        data = gSmemW.va;
        actual = UINT32_MAX;
        const int rc = nxOutputItem(id, request, data, &actual);
        allowAlloc = false;
        assert(!locked && rc == (valid ? 0 : QcomSmemCorrupt));
        assert((data != nullptr) == valid && actual == (valid ? bytes : 0));
        if (valid) assert(data == gSmemW.va + (part + 12) * 4 + padding);
    }
    assert(!memcmp(before, smem, sizeof smem));
    gPart = {};
    gSmem = {};
    gSmemW = {};
}
int main() {
    fixture();
    run(0); run(3); run(UINT32_MAX);
    rsc[0] = 0x30000;
    for (int mask = 0; mask < 8; ++mask) {
        rsc[0xfc8 / 4] = 0x80 | (mask & 1);
        rsc[0xfcc / 4] = (mask & 2) ? 0x8000 : 0;
        rsc[0xd04 / 4] = (mask & 4) ? 0x7 : 0x5;
        run(1);
        assert(nx_rsc_sample == mask);
    }
    for (unsigned step = 1; step <= 3; ++step) {
        run(1, step);
        assert(native_adsp_stats[0] == -StMapped && native_adsp_stats[3] == -1);
    }
    fixture();
    run(1);
    assert(!strcmp(logLine, "NXADSP survey stage=2 err=0 slave=6 items=101 aoss=1300 rsc=30010000\n"));
    fixture(QCOM_SMP2P_ITEM_BYTES - 1);
    run(1);
    assert(native_adsp_stats[3] == -1 && native_adsp_stats[4] == 0x100);
    fixture(QCOM_SMP2P_ITEM_BYTES, 1);
    run(1);
    assert(native_adsp_stats[3] == -1 && native_adsp_stats[4] == 0x100);
    fixture();
    smem[part + 12] = 0;
    run(1);
    assert(native_adsp_stats[3] == -1);
    smem[toc + 2] = 0;
    run(1);
    assert(native_adsp_stats[0] == -StSurveyed && native_adsp_stats[1] == QcomSmemNoPartition);
    assert(native_adsp_stats[3] == -1 && !native_adsp_stats[4]);
    smem[toc] = 0;
    run(1);
    assert(native_adsp_stats[1] == QcomSmemNoTable);
    inherited(kItemOut, QCOM_SMP2P_ITEM_BYTES, 0, true);
    inherited(kItemOut, QCOM_SMP2P_ITEM_BYTES - 1, 0, false);
    inherited(kItemOut, QCOM_SMP2P_ITEM_BYTES, 2, false);
    inherited(kItemGlinkDesc, 32, 0, true);
    inherited(kItemGlinkDesc, 32, 4, true);
    inherited(kItemGlinkDesc, 32, 2, false);
    inherited(kItemGlinkDesc, 16, 0, false);
    inherited(kItemGlinkDesc, 40, 0, false);
    inherited(kItemGlinkTx, 16384, 0, true);
    inherited(kItemGlinkTx, 32768, 0, true);
    inherited(kItemGlinkTx, 16376, 0, false);
    inherited(kItemGlinkTx, 16385, 0, false);
    inherited(kItemGlinkRx, 4096, 0, true);
    inherited(kItemGlinkRx, 32, 0, true);
    inherited(kItemGlinkRx, 24, 0, false);
    inherited(kItemGlinkRx, 4095, 0, false);
}
