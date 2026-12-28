// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "NxBtSession.h"
#if NX729J_WCN
#include "NxBtStorage.h"
#else
#include "BluetoothFirmware.h"
#endif
#include <assert.h>
#include <stdio.h>
#include <string.h>

struct qbt { qbt_info info; };
extern "C" void qbt_get_info(const qbt *q, qbt_info *out) { *out = q->info; }

static constexpr char patch[] = "qca/hmtbtfw20.tlv";
static constexpr char nvm[] = "qca/hmtnv20.b14";
static constexpr char wide[] = "qca/hmtnv20.b104";
static constexpr char generic[] = "qca/hmtnv20.bin";
static unsigned opens;
static bool damaged;

// Stub storage and the digest callback. Exercise the real selector, TLV
// validator and nx_bt_read without shipping or reading device firmware.
static int unused(void *, uint64_t, void *, size_t) { assert(false); return -1; }
extern "C" int fat_open(FatVolume *, const char *name, FatFile *file) {
    ++opens;
    if (!strcmp(name, "image/hmtbtfw20.tlv")) *file = {1, 220428, 0};
    else if (!strcmp(name, "image/hmtnv20.b14")) *file = {2, 9084, 0};
    else if (!strcmp(name, "image/hmtnv20.b104")) *file = {3, 9153, 0};
    else return FatNotFound;
    return 0;
}
extern "C" int fat_read(FatVolume *, const FatFile *file, uint64_t offset, void *out, size_t bytes) {
    assert(!offset && file->size == bytes);
    auto *buf = static_cast<uint8_t *>(out);
    memset(buf, 0, bytes);
    auto le = [buf](unsigned at, size_t word) {
        for (unsigned i = 0; i < 4; ++i) buf[at + i] = uint8_t(word >> (8 * i));
    };
    if (file->first_cluster == 1) {
        le(0, ((bytes - 4) << 8) | 1);
        le(4, bytes - 36);
        le(8, bytes - 72);
        le(12, 1 | (3 << 16));
        le(16, 0x19 | (0x200 << 16));
        le(20, 0x587b);
    } else {
        le(0, ((bytes - 4) << 8) | 2);
        le(4, 2 | (6 << 16));
        le(22, 17 | (3 << 16));
        le(37, 27 | ((bytes - 49) << 16));
    }
    return 0;
}
static int digest(const uint8_t *, size_t length, uint8_t out[32]) {
    const char *hex = length == 220428 ? "472d33520e92fa8f3ec5df2fdffeb62b2530e6d0c1c40c80c4af8affaf7f28df" :
                      length == 9084 ? "c8ad459c4ff83d8d70be9cbab51638fb0e65c47c3d1b4ddc57376533fa6a51ad" :
                      "0f83bf48f6ce886e36c7c68f202704769056bbac1cf19860963657a17e9a6aed";
    auto digit = [](char c) { return c < 'a' ? c - '0' : c - 'a' + 10; };
    for (unsigned i = 0; i < 32; ++i) out[i] = uint8_t(16 * digit(hex[2*i]) + digit(hex[2*i + 1]));
    if (damaged) out[0] ^= 1;
    return 0;
}

// The actual callbacks and the qbt_boot call site in BluetoothProbe.cpp.
// Neither test configuration runs the rest of powerOn or any hardware code.
namespace {
#include "Callbacks.inc"
static int boot(qbt *core) {
    struct { qbt *core; uint8_t address[6]; bool initializing; } bt{core, {}, true};
    int e = 0;
#include "BootCall.inc"
    assert(!bt.initializing);
    return e;
}
}

#if NX729J_WCN
enum class Case { Good, OpenError, BadMount, BeforePatch, NoNvm, BadNvm, AfterNvm, HeldPatch, HeldNvm };
static Case scenario;
static unsigned mounts, closes, boots;
static uint8_t probeBytes[220428];
static FatVolume mounted;
extern "C" int nx_bt_storage_open(NxBtStorage *s) {
    assert(!s->volume && !s->hash && !s->scratch && !s->capacity && !s->mount);
    assert(mounts == closes);
    ++mounts;
    mounted.read = unused;
    *s = {&mounted, digest, probeBytes, sizeof probeBytes, &mounted};
    if (scenario == Case::BadMount) s->hash = nullptr;
    return scenario == Case::OpenError ? ENOMEM : 0;
}
extern "C" void nx_bt_storage_close(NxBtStorage *s) {
    assert(nxFirmware.session.idle() && s->mount == &mounted && mounts == closes + 1);
    ++closes;
    *s = {};
}
extern "C" int qbt_boot(qbt *core, uint32_t speed, const uint8_t address[6]) {
    assert(core && speed == 3200000 && address && mounts == closes + 1);
    ++boots;
    if (scenario == Case::BeforePatch) return -ENXIO;
    const uint8_t *data = nullptr;
    size_t length = 0;
    assert(!firmware(nullptr, patch, &data, &length));
    assert(data == probeBytes && length == sizeof probeBytes);
    if (scenario == Case::HeldPatch) return -EAGAIN;
    firmwarePut(nullptr, data, length);
    assert(mounts == closes + 1);
    if (scenario == Case::NoNvm) return 0;
    if (scenario == Case::BadNvm) {
        assert(firmware(nullptr, generic, &data, &length) < 0 && !data && !length);
        return 0;
    }
    assert(!firmware(nullptr, nvm, &data, &length));
    assert(data == probeBytes && length == 9084);
    if (scenario == Case::HeldNvm) return 0;
    firmwarePut(nullptr, data, length);
    assert(mounts == closes + 1);
    return scenario == Case::AfterNvm ? -ENXIO : 0;
}
static void checkBoot(qbt *core) {
    const struct { Case test; int result; } cases[] = {
        {Case::OpenError, -ENOMEM}, {Case::BadMount, -EINVAL}, {Case::BeforePatch, -ENXIO},
        {Case::NoNvm, -EIO}, {Case::BadNvm, -EIO}, {Case::AfterNvm, -ENXIO}, {Case::Good, 0},
    };
    for (const auto &c : cases) {
        scenario = c.test;
        const auto old = mounts, called = boots;
        assert(boot(core) == c.result);
        assert(mounts == old + 1 && mounts == closes);
        assert(boots == called + (scenario != Case::OpenError && scenario != Case::BadMount));
    }
    // Preserve a loan on either a controller error or incomplete success.
    const Case held[] = {Case::HeldPatch, Case::HeldNvm};
    for (Case test : held) {
        scenario = test;
        const size_t n = test == Case::HeldPatch ? sizeof probeBytes : 9084;
        assert(boot(core) == (test == Case::HeldPatch ? -EAGAIN : -EIO));
        const unsigned old = mounts, called = boots;
        assert(boot(core) == -EBUSY);
        firmwarePut(nullptr, probeBytes + 1, n);
        firmwarePut(nullptr, probeBytes, n - 1);
        assert(boot(core) == -EBUSY);
        assert(mounts == old && mounts == closes + 1 && boots == called);
        firmwarePut(nullptr, probeBytes, n);
        assert(mounts == closes);
        firmwarePut(nullptr, probeBytes, n);
        scenario = Case::Good;
        assert(!boot(core) && mounts == closes && mounts == old + 1);
    }
}
#else
static uint8_t addon;
static unsigned releases;
extern "C" int sheng_bt_firmware_read(const char *name, uint8_t **bytes, size_t *length) {
    if (strcmp(name, generic)) return ENOENT;
    *bytes = &addon;
    *length = 1;
    return 0;
}
extern "C" void sheng_bt_firmware_release(uint8_t *data, size_t size) {
    assert(data == &addon && size == 1);
    ++releases;
}
extern "C" int qbt_boot(qbt *core, uint32_t speed, const uint8_t address[6]) {
    assert(core && speed == 3200000 && address);
    const uint8_t *data = nullptr;
    size_t n = 0;
    assert(firmware(nullptr, patch, &data, &n) == -ENOENT);
    assert(!firmware(nullptr, generic, &data, &n));
    firmwarePut(nullptr, data, n);
    return -EAGAIN;
}
static void checkBoot(qbt *core) { assert(boot(core) == -EAGAIN && releases == 1); }
#endif

int main() {
#if NX729J_WCN
    const unsigned inactive[] = {0, 1, 3, 1}, active[] = {4, 5, 7, 4};
#else
    const unsigned inactive[] = {1, 1, 3, 3}, active[] = {5, 5, 7, 7};
#endif
    for (unsigned i = 0; i < 4; ++i) {
        assert(uartPinConfig(76 + i, false) == inactive[i]);
        assert(uartPinConfig(76 + i, true) == active[i]);
    }
    static uint8_t scratch[220428];
    FatVolume fat{};
    fat.read = unused;
    qbt core{};
    const qbt_info initial{1, 0, 3200000, 0x19, 0x40170200, 0x0200, 0x43fb, {}};
    nx_bt::Session session;
    qbt_platform ops{};
    ops.context = &session;
    ops.firmware_get = nx_bt::Session::get;
    ops.firmware_put = nx_bt::Session::put;
    auto begin = [&] {
        core.info = initial;
        assert(session.begin(&core, &fat, digest, scratch, sizeof scratch));
        assert(session.failure() == NxBtOk && !session.failurePart());
    };
    auto reject = [&](const char *name, bool opened = false) {
        const uint8_t *data = scratch;
        size_t length = 123;
        unsigned before = opens;
        assert(ops.firmware_get(ops.context, name, &data, &length) < 0);
        assert(!data && !length && opens == before + unsigned(opened));
    };
    auto accept = [&](const char *name, size_t expected, bool release = true) {
        const uint8_t *data = nullptr;
        size_t length = 0;
        assert(!ops.firmware_get(ops.context, name, &data, &length));
        assert(data == scratch && length == expected);
        if (release) ops.firmware_put(ops.context, data, length);
    };
    reject(patch);
    assert(!session.begin(nullptr, &fat, digest, scratch, sizeof scratch));
    assert(!session.begin(&core, &fat, nullptr, scratch, sizeof scratch));
    core.info = initial;
    assert(session.begin(&core, &fat, digest, scratch, sizeof scratch - 1));
    reject(patch);
    assert(!session.end());
    begin();
    accept(patch, sizeof scratch);
    assert(!session.begin(&core, &fat, digest, scratch, sizeof scratch));
    reject(nvm);
    assert(!session.end());
    begin();
    accept(patch, sizeof scratch);
    accept(nvm, 9084);
    assert(session.end());
    reject(nvm);
    begin();
    accept(patch, sizeof scratch);
    accept(wide, 9153);
    assert(session.end());

    const char *wrong[] = {nullptr, "", nvm, generic, "qca/hmtbtfw10.tlv", "qca/HMTBTFW20.TLV",
                           "image/hmtbtfw20.tlv", "qca/hmtbtfw20.tlv.bin", "qca/../qca/hmtbtfw20.tlv"};
    for (const char *name : wrong) {
        begin();
        reject(name);
        reject(patch);
        assert(!session.end());
    }
    const char *aliases[] = {nullptr, patch, generic, "qca/hmtnv20.b", "qca/hmtnv20.b1",
        "qca/hmtnv20.b014", "qca/hmtnv20.b0104", "qca/hmtnv20.b14.bin", "qca/hmtnv20.b1E",
        "qca/hmtnv20.b15", "qca/hmtnv20.b00", "qca/hmtnv20.bffff", "qca/hmtnv20.b14/..",
        "qca/hmtnv10.b14", "qca/hmtnv20.b+14", "qca/hmtnv20.b0x14"};
    for (const char *name : aliases) {
        begin();
        accept(patch, sizeof scratch);
        reject(name);
        reject(nvm);
        assert(!session.end());
    }
    // A valid board ID with no file, and an integrity failure. Linux can
    // retry a default .bin after either error. Neither may open a second file.
    const bool faults[] = {false, true};
    for (bool bad : faults) {
        begin();
        accept(patch, sizeof scratch);
        damaged = bad;
        reject(bad ? nvm : "qca/hmtnv20.b1e", true);
        damaged = false;
        reject(generic);
        reject(nvm);
        assert(!session.end());
        assert(session.failurePart() == NxBtNvm);
        assert(session.failure() == (bad ? NxBtBadDigest : NxBtReadError));
    }
    for (unsigned i = 0; i < 6; ++i) {
        begin();
        if (i == 5) accept(patch, sizeof scratch);
        switch (i) {
        case 0: core.info.product |= 0x10000; break;
        case 1: core.info.soc = 0x40210200; break;
        case 2: core.info.rom = 0x0210; break;
        case 3: core.info.state = 2; break;
        case 4: core.info.error = -1; break;
        case 5: core.info.patch++; break;
        }
        reject(i == 5 ? nvm : patch);
        assert(!session.end());
    }
    // A loan blocks another request and prevents reusing the scratch on
    // another boot, including after an invalid release.
    begin();
    accept(patch, sizeof scratch, false);
    reject(nvm);
    ops.firmware_put(ops.context, scratch + 1, sizeof scratch);
    ops.firmware_put(ops.context, scratch, sizeof scratch - 1);
    assert(!session.end());
    assert(!session.begin(&core, &fat, digest, scratch, sizeof scratch));
    ops.firmware_put(ops.context, scratch, sizeof scratch);
    reject(nvm);
    assert(!session.end());
    begin();
    accept(patch, sizeof scratch);
    assert(!session.end());
    begin();
    reject(nvm);
    assert(!session.end());
    begin();
    accept(patch, sizeof scratch);
    accept(nvm, 9084);
    reject(wide);
    assert(!session.end());
    core.info = initial;
    checkBoot(&core);
}
