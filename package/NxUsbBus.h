// SPDX-License-Identifier: BSD-2-Clause-Patent
// One early Apps SMMU transaction. The UFS virtual address is borrowed
// only for start(), never used by the polling or devfs thread.
#pragma once
#include "NxUsbOwner.h"

namespace nx_usb {
// Only this installation's manually selected boot may become an owner.
// UFS stays in its existing non-coherent mode, scanout stays on GOP and
// the video, radio, host, sleep and camera paths cannot install domains.
// Allow the GT9916R bypass in the reserved last bank, never a wildcard.
template<class Parse>
bool acmProfile(Parse read) {
    struct Arg { const char *name; unsigned value; };
    constexpr Arg required[] = {
        {"nx-acm",1}, {"wifi",1}, {"nx-kiwi",4}, {"nx-panel",3}, {"nx-touch",2},
        {"native-ufs-root",1}, {"data-persist",2}, {"native-ufs-coherent",0},
        {"dpu-scanout",0}, {"sheng-video",0}, {"usb",0}, {"platform-sleep",0},
        {"adsp",0}, {"audio",0}, {"cam",0}, {"board-clock",0}, {"cpufreq",0}
    };
    for (const auto &a : required) {
        unsigned v = 0;
        if (!read(a.name, v) || a.value != v) return false;
    }
    constexpr const char *excluded[] = {"nx-rails","data-reset","dpu","bluetooth","fingerprint",
                                        "keyboard","native-ufs-probe","awdl","battery","nx-rsc-owner"};
    for (auto key : excluded) {
        unsigned v = 0;
        if (read(key, v) && v) return false;
    }
    return true;
}

// Linux v6.18's NX729J minimal device tree selects
// `dr_mode = "peripheral"` and `maximum-speed = "high-speed"` while
// deleting `usb-role-switch`.  This profile is the corresponding read-only
// kernel probe.  It deliberately does not request an Apps-SMMU stream, a
// DWC3 RUN_STOP transition, or the SuperSpeed glue path.  The probe only
// samples the inherited controller through nxObserveUsb(false), then leaves
// the firmware's state untouched.
template<class Parse>
bool usbPreflightProfile(Parse read) {
    struct Arg { const char *name; unsigned value; };
    constexpr Arg required[] = {
        {"nx-acm-preflight",1}, {"wifi",0}, {"nx-kiwi",0}, {"nx-panel",2},
        {"native-ufs-root",1}, {"data-persist",2}, {"native-ufs-coherent",0},
        {"dpu-scanout",0}, {"sheng-video",0}, {"usb",0},
        {"platform-sleep",0}, {"adsp",0}, {"audio",0}, {"cam",0},
        {"board-clock",0}, {"cpufreq",0}
    };
    for (const auto &a : required) {
        unsigned v = 0;
        if (!read(a.name, v) || a.value != v) return false;
    }
    // A preflight must never fall through to the DMA ACM owner.  Treat an
    // absent nx-acm switch as the normal case and reject an explicit enable.
    unsigned acm = 0;
    if (read("nx-acm", acm) && acm) return false;
    constexpr const char *excluded[] = {"nx-rails", "data-reset", "dpu", "bluetooth",
                                        "fingerprint", "keyboard", "native-ufs-probe",
                                        "awdl", "battery", "nx-rsc-owner", "nx-acm-early"};
    for (auto key : excluded) {
        unsigned v = 0;
        if (read(key, v) && v) return false;
    }
    return true;
}

// Platform supplies the exclusive, single-attempt A17 boot handoff, two
// pinned descriptors, strict identity checks and the APPS lock. Only
// the addresses selected here can make it to an MMIO write.
template<class Platform>
class EarlyBus final {
    Platform &hw;
    dma::Selection pick{};
    bool active = false, early = true, locked = false, isolated = false;
    unsigned writes = 0;
    static constexpr uint64_t id = 1; // one owner and one generation per boot
    bool held() const { return active && hw.healthy(); }
    bool scope() const { return early && locked && held(); }
    bool fresh(const dma::Selection &s) const {
        return s.state == 2 && dma::wireLayout(s.control, s.id0, s.id1, s.id2) &&
               s.slot < 105 && s.bank && s.bank < 69 && s.asid && s.asid <= 255;
    }

public:
    explicit EarlyBus(Platform &p) : hw(p) {}
    EarlyBus(const EarlyBus &) = delete;
    EarlyBus &operator=(const EarlyBus &) = delete;
    void seal() {
        early = false;
        hw.dropMapping();
    }
    uint64_t claimPeripheral(dma::Window w) {
        if (!early || active || !hw.claim(w)) return 0;
        active = true;
        return id;
    }
    bool peripheralHeld(uint64_t token) const { return token == id && held(); }
    bool isolatedVm(uint64_t token) const { return peripheralHeld(token) && isolated; }
    bool lockStream() {
        if (!early || locked || !held() || !hw.lock()) return false;
        locked = true;
        if (writes) return true; // Owner separately validates the installed domain.
        auto read = [&](uint32_t off, uint32_t &word) { return load32(off, word); };
        pick = dma::selectStream(read);
        // Fail before the first write if any S1 bank is active. Neither
        // the bootloader nor XNU's other domains are repaired/reused here.
        const auto check = fresh(pick) ? dma::inspectIsolation(read) : dma::Isolation{};
        hw.report(pick, check);
        isolated = check.state == 2 && !check.enabled && hw.exclusive();
        if (isolated) return true;
        unlockStream();
        return false;
    }
    void unlockStream() {
        if (locked) { locked = false; hw.unlock(); }
    }
    bool load32(uint32_t off, uint32_t &v) {
        if (!scope() || (off & 3) || off >= 0xc6000) return false;
        if (off >= 0x80000) {
            switch (off & 4095) {
            case 0: case 0x10: case 0x20: case 0x24: case 0x28: case 0x2c: case 0x30:
            case 0x34: case 0x38: case 0x3c: case 0x58: case 0x7f4: break;
            default: return false;
            }
        } else if (off != 0 && off != 0x20 && off != 0x24 && off != 0x28 &&
                   !(off >= 0x800 && off < 0x800 + 4 * 105) &&
                   !(off >= 0xc00 && off < 0xc00 + 4 * 105) &&
                   !(off >= 0x1000 && off < 0x1000 + 4 * 70) &&
                   !(off >= 0x1800 && off < 0x1800 + 4 * 70)) return false;
        return hw.readWord(off, v) && v != UINT32_MAX;
    }
    bool store32(uint32_t off, uint32_t v) {
        if (!scope() || !isolated || !fresh(pick) || !hw.exclusive()) return false;
        const unsigned b = pick.bank, cb = 0x80000 + b * 4096;
        const uint32_t regs[] = {0x1800 + b * 4, 0x1000 + b * 4, cb + 0x10, cb + 0x30,
            cb + 0x20, cb + 0x24, cb + 0x28, cb + 0x2c, cb + 0x38, cb + 0x3c,
            cb + 0x618, cb + 0x7f0, cb, 0xc00 + 4 * pick.slot, 0x800 + 4 * pick.slot};
        const auto root = hw.root();
        if (!root || (root & 0x3fff) || root >= (uint64_t(1) << 36)) return false;
        const uint32_t data[] = {1, 0x1f300, 0x38001, 0x803020, uint32_t(root),
            uint32_t(root >> 32) | (pick.asid << 16), 0, 0, 0xff44, 0, 0, 0,
            0xc01027, b, 0x80000000u | dma::kSid};
        static_assert(sizeof regs == sizeof data);
        if (writes >= sizeof regs / sizeof *regs || regs[writes] != off || data[writes] != v)
            return false;
        ++writes;
        return hw.writeWord(off, v);
    }
    bool load64(uint32_t, uint64_t &) { return false; }
    bool store64(uint32_t, uint64_t) { return false; }
    bool coherent(uint64_t token) { return scope() && isolatedVm(token) && hw.coherent(); }
    bool page(const void *p, dma::Page &out) { return scope() && hw.page(p, out); }
    bool cleanToPoC(void *p, unsigned bytes) { return scope() && !writes && hw.clean(p,bytes); }
    bool readPhysical(uint64_t pa, uint32_t &word) { return held() && hw.port.readPhysical(pa, word); }
    bool dualPeripheralReady(uint64_t token) {
        return isolatedVm(token) && hw.port.dualPeripheralReady();
    }
    Vbus physicalVbus(uint64_t token) {
        return isolatedVm(token) ? hw.port.physicalVbus() : Vbus::Unknown;
    }
    bool writeDualScratch(uint64_t pa, uint32_t v) {
        return held() && writes == 15 && !locked && hw.port.writeDualScratch(pa,v);
    }
    bool writeScratch(uint64_t, uint32_t) { return false; }
    bool hsPeripheralReady(uint64_t) { return false; }
    uint32_t rd(uint32_t off) { return held() && writes == 15 ? hw.port.rd(off) : UINT32_MAX; }
    void wr(uint32_t off, uint32_t v) {
        if (held() && !locked && writes == 15) hw.port.wr(off,v);
    }
    void barrier() { hw.port.barrier(); }
    uint64_t nowUs() { return hw.port.nowUs(); }
    void udelay(unsigned us) { hw.port.udelay(us); }
};
} // namespace nx_usb
