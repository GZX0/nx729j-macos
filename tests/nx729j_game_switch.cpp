// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercise the production root query with a bounded mock of TLMM GPIO17/85.
#include <assert.h>
#include <string.h>
#include "../package/ThermalProbe.h"

static volatile uint32_t native_thermal_info[9];
static bool asleep, badProfile;
static bool readSleeping() { return asleep; }
static bool PE_parse_boot_arg_str(const char *key, char *dst, int n) {
    if (badProfile && !strcmp(key, "buttons")) return false;
    const char *v = "0";
    if (!strcmp(key,"buttons") || !strcmp(key,"nx-touch")) v = "2";
    if (!strcmp(key,"nx-panel")) v = "4";
    if (!strcmp(key,"wifi")) v = "5";
    if (!strcmp(key,"nx-dma") || !strcmp(key,"nx-wcn-power") || !strcmp(key,"native-ufs-root")) v = "1";
    snprintf(dst, unsigned(n), "%s", v);
    return true;
}

enum { kIOMapAnywhere = 1, kIOMapInhibitCache = 2, kIOMapReadOnly = 4 };
static unsigned live, refs, opened, fail, shortMap, pauses, action;
struct IOMemoryMap {
    uint32_t words[64];
    unsigned length;
    unsigned getLength() const { return length; }
    uintptr_t getVirtualAddress() const { return reinterpret_cast<uintptr_t>(words); }
    void release() { assert(live); --live; }
};
static IOMemoryMap regs[2];
struct IODeviceMemory {
    unsigned i;
    static IODeviceMemory *withRange(uint64_t pa, unsigned size) {
        static IODeviceMemory mem;
        assert(!refs && opened < 2 && size == 0x100);
        assert(pa == (opened ? 0xf155000 : 0xf111000));
        mem.i = opened++;
        ++refs;
        return &mem;
    }
    IOMemoryMap *map(unsigned flags) {
        assert(flags == (kIOMapAnywhere | kIOMapInhibitCache | kIOMapReadOnly));
        if (fail == i+1) return nullptr;
        regs[i].length = shortMap == i+1 ? 4 : 0x100;
        ++live;
        return &regs[i];
    }
    void release() { assert(refs); --refs; }
};

static void IOSleep(unsigned ms) {
    assert(ms == 10 && live == 2 && !refs);
    ++pauses;
    if (pauses != 3) return;
    if (action == 1) asleep = true;
    if (action == 2) native_thermal_info[0] = 1;
    if (action == 3) regs[0].words[0] ^= 1;
    if (action == 4) regs[1].words[1] ^= 1;
    if (action == 5) regs[0].words[1] = ~0u;
}
#include "../package/NxTsens.h"

static void reset() {
    assert(!refs && !live);
    asleep = badProfile = false;
    native_thermal_info[0] = opened = fail = shortMap = pauses = action = 0;
    memset(regs, 0, sizeof regs);
    regs[0].words[0] = regs[1].words[0] = 3;
    regs[1].words[1] = 1;
}

// Reject even a read of an IRQ register or the data of a non-GPIO pin.
struct Pin {
    static unsigned count, corruptAt;
    static bool mux;
    bool first;
    bool open(uint64_t pa) {
        assert(pa == 0xf111000 || pa == 0xf155000);
        first = pa == 0xf111000;
        return true;
    }
    uint32_t read(unsigned off) const {
        const unsigned step = count++ % 6;
        assert(first == !(step & 1) && off == (step == 2 || step == 3 ? 4u : 0u));
        if (mux) {
            assert(!off);
            return first ? 3 : 7;
        }
        if (count == corruptAt) return off ? 1u - unsigned(first) : 0x43u;
        return off ? unsigned(first) : 3u;
    }
};
unsigned Pin::count, Pin::corruptAt;
bool Pin::mux;

int main() {
    char text[128];
    reset();
    assert(nx_game_status(nullptr,128) == -EINVAL && nx_game_status(text,1) == -EINVAL);
    badProfile = true;
    assert(nx_game_status(text,128) == -ENOTSUP && !*text);
    badProfile = false;
    asleep = true;
    assert(nx_game_status(text,128) == -EBUSY && !*text);
    asleep = false;
    native_thermal_info[0] = 1;
    assert(nx_game_status(text,128) == -EBUSY && !*text && !opened);
    for (unsigned k = 1; k <= 2; ++k) {
        reset();
        fail = k;
        assert(nx_game_status(text,128) == -EIO && !*text && !pauses);
        reset();
        shortMap = k;
        assert(nx_game_status(text,128) == -EIO && !*text && !pauses);
    }
    for (unsigned a = 0; a < 4; ++a) for (unsigned b = 0; b < 4; ++b) {
        reset();
        regs[0].words[1] = a;
        regs[1].words[1] = b;
        const int n = nx_game_status(text,128);
        assert(n > 0 && n == int(strlen(text)) && pauses == 5 && opened == 2);
        const char *expected = !((a ^ b) & 1) ? "GAME st=equal pos=unknown" :
            a & 1 ? "GAME st=ok pos=down gpio17=1 gpio85=0" : "GAME st=ok pos=up gpio17=0 gpio85=1";
        assert(strstr(text, expected) == text && strstr(text," cfg17=003 cfg85=003"));
    }
    for (unsigned k = 1; k <= 5; ++k) {
        reset();
        action = k;
        const int n = nx_game_status(text,128);
        assert(pauses == 3);
        if (k <= 2) assert(n == -EBUSY && !*text);
        else assert(n > 0 && strstr(text, "pos=unknown gpio17=na gpio85=na") &&
                    strstr(text, k == 5 ? "st=invalid" : "st=changed"));
    }
    reset();
    assert(nx_game_status(text,4) == -EOVERFLOW && !*text && !refs && !live);
    for (unsigned cfg = 0; cfg < 2048; ++cfg)
        assert(nx_game::input(cfg) == (!(cfg & 0x3cu) && cfg < 0x200u));
    auto pause = [](unsigned ms) { assert(ms == 10); return true; };
    Pin::mux = true;
    assert(nx_game::sample<Pin>(pause).state == nx_game::State::Config && Pin::count == 2);
    Pin::mux = false;
    for (unsigned k = 0; k <= 36; ++k) {
        Pin::count = 0;
        Pin::corruptAt = k;
        const auto result = nx_game::sample<Pin>(pause);
        assert(result.state == (k ? nx_game::State::Changed : nx_game::State::Ok));
        if (!k) assert(Pin::count == 36);
    }
    return 0;
}
