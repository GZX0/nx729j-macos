// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "NxWcnDrv2.h"
#include "WcnPower.h"

static const char *omit, *conflict, *longValue;
static unsigned panelMode=3;
static bool PE_parse_boot_argn(const char *key, unsigned *value, size_t bytes) {
    assert(bytes == sizeof *value);
    if (omit && !strcmp(key, omit)) return false;
    if (conflict && !strcmp(key, conflict)) { *value = 1; return true; }
    if (!strcmp(key, "nx-panel")) { *value = panelMode; return true; }
    constexpr const char *args[] = {
        "nx-co=1", "wifi=5", "ethernet=1", "nx-dma=1", "nx-wcn-power=1", "nx-touch=2", "buttons=2",
        "adsp=2", "battery=2", "als=0", "usb=0", "audio=0", "cpufreq=0", "cam=0",
        "native-ufs-root=1", "native-ufs-coherent=0", "data-persist=2", "gpu-addon=1", "board-clock=0",
        "thermal=0", "thermal-level=0", "cpufreq-boost=0", "platform-sleep=0", "sheng-video=0",
        "memory-outside=0", "dpu-scanout=0", "log=1", "log-audio=1"
    };
    const auto n = strlen(key);
    for (auto arg : args) {
        if (strncmp(arg, key, n) || arg[n] != '=') continue;
        *value = unsigned(atoi(arg + n + 1));
        return true;
    }
    return false;
}
static bool PE_parse_boot_arg_str(const char *key, char *value, size_t bytes) {
    assert(bytes >= 3);
    if (omit && !strcmp(key, omit)) return false;
    unsigned parsed=0;
    if (!strcmp(key,"gpu-pool")) parsed=conflict && !strcmp(key, conflict);
    else if (!PE_parse_boot_argn(key,&parsed,sizeof parsed)) return false;
    value[0] = char('0'+parsed);
    value[1] = longValue && !strcmp(key,longValue) ? 'K' : 0;
    value[2] = 0;
    return true;
}
#include "NxAdspOnline.h"

using IOLock = int;
static IOLock radio;
static bool apps, available = true;
static IOLock *IOLockAlloc() { return &radio; }
static void IOLockFree(IOLock *) { abort(); }
static void IOLockLock(IOLock *l) { assert(l == &radio && !radio && !apps); radio = 1; }
static void IOLockUnlock(IOLock *l) { assert(l == &radio && radio && !apps); radio = 0; }
static bool (*sm8550_apps_smmu_lock)() = [] { assert(radio && !apps); apps = available; return apps; };
static void (*sm8550_apps_smmu_unlock)() = [] { assert(radio && apps); apps = false; };
struct AppsSmmuLock {
    bool held = sm8550_apps_smmu_lock();
    bool ready() const { return held; }
    ~AppsSmmuLock() { if (held) sm8550_apps_smmu_unlock(); }
};
static unsigned votes, maps, releases;
static uint32_t native_wifi_pmic[24], native_wifi_stats[29], native_wifi_ep[16];
static uint32_t native_wifi_pon[12], native_wifi_mhi[16];
static volatile int32_t nx_wcn_drv2[10];
static void pmicPrepare() { assert(radio); }
static int powerRails(bool shared, bool bus, bool on = true) {
    assert(radio && shared && bus && on);
    ++votes;
    return 0;
}

static bool touch, dma = true, mapOk = true;
static bool nx_touch_supply_ready() { return touch; }
namespace nx_wcn_dma { static bool ready() { return dma; } }
constexpr uint64_t kRscDrv = 0x17a20000;
constexpr unsigned kIOMapReadOnly = 1, kIOMapInhibitCache = 2;
static uint32_t table[0x2000 / 4];
struct Window { const volatile uint32_t *va; };
static bool mapWindow(Window &w, uint64_t addr, uint64_t length, unsigned flags) {
    assert(!radio && !apps && addr == kRscDrv && length == sizeof table && flags == 3);
    ++maps;
    w.va = mapOk ? table : nullptr;
    return mapOk;
}
static void release(Window &) { assert(!radio && !apps); ++releases; }
constexpr int NW_STA_UP = 6, NW_RES_OK = 0;
struct nw_wifi_status { int state, result; };
static nw_wifi_status current = {NW_STA_UP, NW_RES_OK};
static void nw_wifi_status_get(nw_wifi_status *out) { assert(!radio && !apps); *out = current; }
static struct { int stage; } nw_wifi_stats;
static unsigned starts, unit;
static void netStart() { ++starts; }
using ifnet_t = const char *;
static ifnet_t en0 = "en";
static ifnet_t sheng_ethernet_ifnet() { return en0; }
static const char *ifnet_name(ifnet_t p) { return p; }
static unsigned ifnet_unit(ifnet_t) { return unit; }
constexpr unsigned IFF_UP = 1;
static unsigned flags = IFF_UP;
static unsigned ifnet_flags(ifnet_t) { return flags; }

#include "WcnClaim.inc"

static void check(int expected, bool sealed = false) {
    uint32_t saved[sizeof table / 4];
    memcpy(saved, table, sizeof table);
    const unsigned owners = gWcnOwners;
    nx_wcn::Drv2Handoff handoff{};
    assert(nx_wifi_adsp_claim(&handoff) == expected);
    if (!expected) {
        assert(handoff.version == saved[0] && handoff.config == saved[3] &&
               handoff.irqEnable == saved[0xd00 / 4] && handoff.wait0 == saved[0xd20 / 4] &&
               handoff.wait2 == saved[0x1260 / 4]);
    } else assert(!handoff.version && !handoff.config && !handoff.irqEnable && !handoff.wait0 && !handoff.wait2);
    assert(!memcmp(saved, table, sizeof table));
    assert(maps == releases && !radio && !apps && nxWcnSealed == sealed && owners == gWcnOwners);
}

int main(int argc, char **argv) {
    assert(argc == 4);
    assert(nx_online::allowed());
    panelMode=2; assert(!nx_online::allowed());
    panelMode=5; assert(!nx_online::allowed());
    panelMode=4; assert(nx_online::allowed());
    native_wifi_stats[0] = 17;
    native_wifi_stats[15] = 0x110717cb;
    native_wifi_stats[20] = 0x3f;
    native_wifi_stats[21] = table[0] = 0x30000;
    native_wifi_stats[26] = table[3] = (16u << 27) | (8u << 12);
    native_wifi_stats[27] = table[0xd00 / 4] = unsigned(atoi(argv[3]));
    native_wifi_pon[9] = 0x80000400;
    native_wifi_ep[0] = 4;
    native_wifi_mhi[0] = 21;
    table[0xd28 / 4] = table[0xfc8 / 4] = table[0x1268 / 4] = 1;
    table[0xd20 / 4] = unsigned(atoi(argv[1]));
    table[0x1260 / 4] = unsigned(atoi(argv[2]));
    assert(!sheng_wcn_power_get(SHENG_WCN_WLAN));
    check(-EAGAIN);
    nw_wifi_stats.stage = 3;
    startup(0);
    assert(!starts && !nxWcnStackStarted);
    nw_wifi_stats.stage = 4;
    startup(-1);
    assert(starts == 1 && !nxWcnStackStarted);
    startup(0);
    assert(starts == 2 && nxWcnStackStarted);
    check(-EAGAIN);
    touch = true;
    const char *required[] = {"nx-co", "wifi", "nx-dma", "nx-wcn-power", "ethernet", "nx-touch", "nx-panel", "cpufreq",
                              "audio", "usb", "cam", "sheng-video", "platform-sleep", "dpu-scanout", "board-clock", "gpu-pool"};
    for (auto key : required) { omit = key; check(-EINVAL); }
    omit = nullptr;
    for (auto key : required) { longValue = key; check(-EINVAL); }
    longValue = nullptr;
    const char *blocked[] = {"bluetooth", "nx-rsc-owner", "nx-kiwi", "nx-rails", "nx-acm", "nx-lfw", "keyboard",
                             "fingerprint", "wifi", "cpufreq", "audio", "usb", "cam", "sheng-video", "platform-sleep",
                             "adsp", "battery", "als", "nx-batt-ps", "data-reset", "gpu-pool"};
    for (auto key : blocked) { conflict = key; check(-EINVAL); }
    conflict = nullptr;
    dma = false; check(-EAGAIN); dma = true;
    uint32_t *fields[] = {native_wifi_stats, native_wifi_stats + 15, native_wifi_stats + 20,
                          native_wifi_pon + 9, native_wifi_ep, native_wifi_mhi};
    for (auto field : fields) {
        const auto saved = *field;
        *field = 0; check(-EAGAIN); *field = saved;
    }
    current.state = 1; check(-EAGAIN); current.state = NW_STA_UP;
    current.result = 1; check(-EAGAIN); current.result = NW_RES_OK;
    en0 = nullptr; check(-EAGAIN);
    en0 = "awdl"; check(-EAGAIN); en0 = "en";
    unit = 1; check(-EAGAIN); unit = 0;
    flags = 0; check(-EAGAIN); flags = IFF_UP;
    auto lock = sm8550_apps_smmu_lock;
    sm8550_apps_smmu_lock = nullptr; check(-ENXIO); sm8550_apps_smmu_lock = lock;
    assert(!maps);
    mapOk = false; check(-ENXIO); mapOk = true;
    available = false; check(-EBUSY); available = true;
    gWcnOwners = 0; check(-EBUSY);
    gWcnOwners = 3; check(-EBUSY);
    gWcnOwners = 1;
    assert(!nx_wcn_drv2[0]);
    assert(nx_wifi_adsp_claim(nullptr) == -EINVAL && !nxWcnSealed);
    table[0xd04 / 4] = 1;
    check(-EBUSY);
    assert(nx_wcn_drv2[0] == int(nx_wcn::Drv2State::Pending) && nx_wcn_drv2[5] == 1);
    table[0xd04 / 4] = 0;
    constexpr struct {unsigned offset, bad;} changes[] = {
        {0, 0x20000}, {0, 0x30001}, {12, 0}, {12, (8u << 27) | (8u << 12)},
        {0xd00, 0}, {0xd00, 5}, {0xd00, 9}, {0xd04, 1}, {0xd04, 2}, {0xd04, 4},
        {0xd20, 2}, {0xd24, 1}, {0xd28, 0}, {0xd2c, 1},
        {0xfc0, 1}, {0xfc4, 1}, {0xfc8, 0}, {0xfcc, 1},
        {0x1260, 1}, {0x1264, 1}, {0x1268, 0}, {0x126c, 1}
    };
    for (auto test : changes) {
        auto &word = table[test.offset / 4];
        const auto saved = word;
        word = test.bad; check(-EBUSY); word = saved;
    }
    check(0, true);
    check(-EALREADY, true);
    assert(nx_wcn_drv2[0] == int(nx_wcn::Drv2State::Pending) && nx_wcn_drv2[5] == 1);
    for (unsigned dev = 0; dev < 2; ++dev) {
        assert(sheng_wcn_power_get(dev) == EBUSY);
        assert(sheng_wcn_power_put(dev) == EBUSY);
    }
    assert(votes == 1 && sheng_wcn_power_owners() == 1 && !radio && !apps);
}
