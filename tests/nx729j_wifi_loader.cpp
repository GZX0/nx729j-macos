// SPDX-License-Identifier: BSD-2-Clause-Patent
// Run the actual WiFi callbacks with a synthetic QMI peer and inert storage.
#include "NxWifiLoader.h"
#include <assert.h>
#include <errno.h>

static unsigned sleeps;
static void IOSleep(unsigned milliseconds) { assert(milliseconds == 500); ++sleeps; }
static int macFile(const uint8_t **, size_t *) { return -1; }
static void IOLog(const char *, ...) {}
static void native_wifi_logf(int, const char *, ...) {}
#include "Callbacks.inc"
extern "C" int request(unsigned fault, const NxWifiCaps *caps);
extern "C" int fetch(int board, int transfer_error);
extern "C" void test_rx(void);

constexpr uint32_t pci = 0x110717cb, tcsr = 0x40170200;
constexpr NxWifiCaps target{2, 4, 0x0a, tcsr};
static const char *names[] = {"amss.bin", "regdb.bin", "board.bin", "m3.bin"};
static const char *paths[] = {"image/kiwi/amss20.bin", "image/kiwi/regdb.bin",
                              "image/kiwi/bdwlan.e0a", "image/kiwi/phy_ucode20.elf"};
static const size_t sizes[] = {6008896, 24278, 88792, 299660};
static uint8_t payload[6008896 + 24278 + 88792 + 299660];
static uint8_t *buffers[] = {payload, payload + 6008896, payload + 6008896 + 24278,
                             payload + 6008896 + 24278 + 88792};
static unsigned calls, reads[4], lookups;
static unsigned unavailable;
static int storageError;
static unsigned linuxReads;
extern "C" int nx_wifi_linux_read(const char *name, uint8_t **bytes, size_t *size) {
    static const size_t lengths[] = {6090816, 24310, 88760, 299660};
    if (unavailable) { --unavailable; return EAGAIN; }
    for (unsigned i = 0; i < 4; ++i) if (!strcmp(name, names[i])) {
        assert(!(linuxReads & (1u << i)));
        linuxReads |= 1u << i;
        *bytes = payload;
        *size = lengths[i];
        return 0;
    }
    assert(false);
    return ENOENT;
}

extern "C" int nx_wifi_storage_read(uint32_t id, uint32_t version, const NxWifiCaps *caps,
                                    NxWifiPart part, uint8_t **bytes, size_t *size) {
    assert(id == pci && version == tcsr);
    assert(part >= NxWifiAmss && part <= NxWifiPhy);
    assert((part == NxWifiAmss) == (caps == nullptr));
    if (caps)
        assert(caps->board == target.board && caps->chip == target.chip &&
               caps->family == target.family && caps->soc == target.soc);
    NxWifiFile file{};
    assert(nx_wifi_select(id, version, caps, part, &file) == NxWifiOk);
    const unsigned i = unsigned(part) - 1;
    assert(!strcmp(file.path, paths[i]) && file.bytes == sizes[i]);
    ++calls;
    ++reads[i];
    *bytes = nullptr;
    *size = 0;
    if (unavailable) { --unavailable; return ENXIO; }
    if (storageError) return storageError;
    *bytes = buffers[i];
    *size = sizes[i];
    return 0;
}

extern "C" int lookup(const char *name) {
    ++lookups;
    const uint8_t *out = nullptr;
    size_t size = 0;
    return pFwGet(name, &out, &size);
}

static void denied(const char *name) {
    const unsigned before = calls;
    const uint8_t *out = payload;
    size_t size = 1;
    assert(nxLoader.get(name, &out, &size) != 0);
    assert(!out && !size && calls == before);
}

static void blocked() {
    for (unsigned i = 1; i < 4; ++i) denied(names[i]);
}

static void cached(unsigned i) {
    const unsigned before = calls;
    const uint8_t *out = nullptr;
    size_t size = 0;
    assert(pFwGet(names[i], &out, &size) == 0);
    assert(out == buffers[i] && size == sizes[i] && calls == before);
}

static void load(unsigned i) {
    const uint8_t *out = payload;
    size_t size = 1;
    assert(!reads[i]);
    storageError = ENOENT;
    assert(pFwGet(names[i], &out, &size) == -ENOENT);
    assert(!out && !size && reads[i] == 1);
    assert(!nxLoader.files[i].bytes && !nxLoader.files[i].size);
    storageError = 0;
    if (i == 1 || i == 2) {
        assert(fetch(i == 2, 0) == 0);
    } else {
        assert(pFwGet(names[i], &out, &size) == 0);
        assert(out == buffers[i] && size == sizes[i]);
    }
    assert(reads[i] == 2);
    cached(i);
}

static void readiness() {
    Fw fw{payload, 1};
    assert(!findFirmware(fw) && !fw.image && !fw.amssSize && !calls && !sleeps);
    assert(nxLoader.identify(pci, tcsr));
    // Positive storage errno, including XNU EFTYPE and EAUTH.
    const int terminal[] = {EINVAL, ENOENT, ENOMEM, ENODEV, EIO, 79, 80};
    for (const int error : terminal) {
        const unsigned before = calls;
        storageError = error;
        assert(!findFirmware(fw) && calls == before + 1 && !sleeps);
        assert(!fw.image && !fw.amssSize && !nxLoader.files[0].bytes);
    }
    unsigned before = calls;
    unavailable = 2;
    storageError = EIO;
    assert(!findFirmware(fw) && calls == before + 3 && sleeps == 2);
    assert(!fw.image && !fw.amssSize && !nxLoader.files[0].bytes);
    before = calls;
    sleeps = storageError = 0;
    unavailable = 14;
    assert(!findFirmware(fw) && calls == before + 13 && sleeps == 12 && unavailable == 1);
    assert(!fw.image && !fw.amssSize && !nxLoader.files[0].bytes);
    before = calls;
    sleeps = 0;
    unavailable = 12;
    assert(findFirmware(fw) && calls == before + 13 && sleeps == 12);
    assert(fw.image == payload && fw.amssSize == sizes[0]);
    assert(findFirmware(fw) && calls == before + 13 && sleeps == 12);
    assert(reads[0] == calls && !reads[1] && !reads[2] && !reads[3]);
    nxLoader = {};
    reads[0] = calls = sleeps = 0;
}

static void profiles() {
    const NxWifiCaps def{2, 4, 0xff, tcsr};
    const bool profilesToTest[] = {false, true};
    for (bool addon : profilesToTest) {
        nxLoader = {};
        nx_wifi_match = -1;
        assert(nxLoader.identify(pci, tcsr, pci, addon));
        if (addon) {
            unavailable = 2;
            Fw fw{};
            assert(findFirmware(fw) && sleeps == 2 && fw.amssSize == 6090816);
        } else nxLoader.files[0] = {payload, sizes[0]};
        assert(request(6, &target) == 0); // omitted board => default, not 0x0a
        assert(nx_wifi_match == 1 && nx_wifi_qmi[4] == 5 && nx_wifi_qmi[2] == 0xff);
        assert(nxLoader.target.board == 0xff && nxLoader.ready);
        assert(request(5, &def) != 0); // chip information is required
        blocked();
        assert(request(4, &def) == 0); // success takes precedence over error
        assert(request(7, &def) == 0 && nxLoader.target.soc == tcsr);
        if (addon) {
            for (unsigned i = 1; i < 4; ++i) assert(lookup(names[i]) == 0);
            assert(linuxReads == 15);
        }
        assert(request(0, &target) != 0); // no cross-board cache
        assert(!nxLoader.identify(pci, tcsr, pci, !addon));
        denied("amss.bin");
        blocked();
    }
    nxLoader = {};
    assert(nxLoader.identify(pci, tcsr + 1));
    nxLoader.files[0] = {payload, sizes[0]};
    assert(request(7, &def) != 0); // unrecognised TCSR cannot fill in a missing SoC
    nxLoader = {};
    assert(nxLoader.identify(pci, tcsr, pci, true));
    nxLoader.files[0] = {payload, 6090816};
    assert(request(0, &target) != 0); // no matching Linux file for a numbered board
    assert(!calls);
    nxLoader = {};
    nx_wifi_match = -1;
    sleeps = lookups = 0;
}

int main() {
    test_rx();
    nx_wlan_step(3, -110);
    assert(nx_wifi_fw >> 16 == 3 && int16_t(nx_wifi_fw) == -110);
    readiness();
    profiles();
    assert(nx_wifi_match == -1 && nx_wifi_owner == -1);
    for (const auto name : names) denied(name);
    assert(!nxLoader.identify(pci ^ 1, tcsr));
    denied("amss.bin");
    assert(!nxLoader.identify(pci, 0x40170100));
    denied("amss.bin");
    assert(nxLoader.identify(pci, tcsr));
    assert(request(0, &target) != 0); // No verified AMSS yet.
    assert(nx_wifi_match == 0 && nx_wifi_qmi[0] == target.chip && nx_wifi_qmi[1] == target.family &&
           nx_wifi_qmi[2] == target.board && nx_wifi_qmi[3] == target.soc);
    blocked();
    load(0);
    blocked();
    const NxWifiCaps unsupported[] = {{3, 4, 10, tcsr}, {2, 5, 10, tcsr}, {2, 4, 10, tcsr + 1},
                                      {2, 4, 0, tcsr}, {2, 4, 5, tcsr}, {2, 4, 0x1ff, tcsr},
                                      {2, 4, 0x10a, tcsr}};
    for (const auto &cap : unsupported) {
        assert(request(0, &cap) != 0);
        blocked();
    }
    assert(nx_wifi_match == 0 && nx_wifi_qmi[2] == target.board); // first reply retained
    nx_wifi_match = -1; // fresh diagnostics for a supported first reply
    assert(!nxLoader.bound && request(0, &target) == 0 && nx_wifi_match == 1);
    load(1);
    load(2);
    load(3);
    assert(calls == 8 && lookups == 2);
    assert(fetch(1, -37) == -37 && lookups == 3); // No retry after QMI rejects BDF.
    const char *forbidden[] = {nullptr, "", "BOARD.BIN", "board-2.bin", "amss2.bin", "amss20.bin",
                               "join.txt", "firmware-2.bin", "board.bin.old", "bdwlan.e0a",
                               "wlan_mac.bin", "caldata.bin", "../board.bin"};
    for (const auto name : forbidden) denied(name);
    assert(lookup("ath12k/WCN7850/hw2.0/board-2.bin") != 0);
    assert(lookup("ath12k/WCN7850/hw2.0/board.bin") == 0);
    const uint8_t *out = nullptr;
    size_t size = 0;
    assert(nxLoader.get("m3.bin", nullptr, &size) != 0);
    assert(nxLoader.get("m3.bin", &out, nullptr) != 0);

    // A failed transaction must revoke access even with all four files cached.
    for (unsigned fault = 1; fault <= 7; ++fault) {
        if (fault == 4 || fault == 7) {
            assert(request(fault, &target) == 0);
            continue;
        }
        assert(request(fault, &target) != 0);
        blocked();
        cached(0);
        assert(request(0, &target) == 0);
        for (unsigned i = 0; i < 4; ++i) cached(i);
    }
    const NxWifiCaps other{2, 4, 1, tcsr};
    NxWifiFile file{};
    assert(nx_wifi_select(pci, tcsr, &other, NxWifiBdf, &file) == NxWifiOk);
    assert(request(0, &other) != 0);
    blocked();
    assert(request(0, &target) == 0);
    assert(!nxLoader.identify(pci, tcsr + 1));
    denied("amss.bin");
    blocked();
    assert(nxLoader.identify(pci, tcsr));
    cached(0);
    blocked();
    assert(request(0, &target) == 0);
    for (unsigned i = 0; i < 4; ++i) cached(i);
    assert(calls == 8);
    return 0;
}
