#!/usr/bin/env python3
"""Prepare a private USB2 peripheral build of UniXNU/QcomDwc3 at 7c13943.

Leave the shared checkout and the other OS profiles untouched. Keep the
controller class names and translation unit basename for the ABI builder.
"""
import hashlib
from pathlib import Path
import sys


SOURCE = "6b529ff9afe703a7d0cec17c1bc13f4e8e6e5f624def0b330b4f033c61f2609f"
QMP = "5df10871c8e3ce90d3c38c2e54d6624630452ef510729d9548a49bbfd8ac67d3"


def peripheral(src):
    if hashlib.sha256(src.encode()).hexdigest() != SOURCE:
        raise ValueError("unreviewed QcomDwc3 source")

    def replace(old, new):
        nonlocal src
        if src.count(old) != 1:
            raise ValueError(f"unexpected QcomDwc3 anchor: {old}")
        src = src.replace(old, new)

    def section(first, following, new=""):
        start = src.index(first)
        replace(src[start:src.index(following, start)], new)

    # Neither a fixed-delay sequence of votes on UFS rails nor a 2..64 GiB
    # DMA identity map is an acceptable handoff. A future board owner must
    # hold supplies and a bounded, coherent SID 0x40 mapping for the boot.
    # There is deliberately no provider yet. Refuse before the first MMIO.
    section("    kPhy = 0x088e3000,", "struct Region", """\
    kPhy = 0x088e3000;
constexpr uint32_t kIrq = 133 + 32;
""")
    # Keep the board retimer implementation from the reviewed QcomDwc3 source.
    # It is used for both USB3 and DP lane selection. The implementation is
    # still inert until the explicit UCSI grant below is installed.
    section("Region gGcc,", "void stage(", """\
Region gGcc, gScratch, gPhy, gTcsrMap, gRetimerSe, gQmpPhy;
IOLock *gPhyMuxLock;
GeniI2c gRetimerBus;
// DisplayPort coordination is linked into the board image before USB is
// explicitly admitted. Keep those entry points inert during desktop startup
// so a display probe cannot touch QMP or retimer registers while the Type-C
// lease is unsettled. bringUp installs gUsbGrant only after the full handoff.
bool gUsbStarted = false;
bool gSuperSpeed, gRetimerReady, gDpModeActive, gDpFourLane, gDpReverse;
uint16_t gRetimerId;
nx_qmp::Grant gUsbGrant{};
""")
    section("// Rails of the eUSB2", "bool gdsc(")
    section("// with usb=2,", "volatile uint32_t native_usb_stats", """\
// NX729J: [0] = -18 means no USB lease. [5:6] CFG_GDSCR, [33] QMP,
// [35] cable events and [44:45] role. No tablet SMMU diagnostic loop.
""")
    section("// After the module's metaclasses are registered:", 'extern "C" void qcom_dwc3_publish(',
            'extern "C" void qcom_dwc3_diag(bool) {}\n')
    # An optional weak_import would still need to resolve at static link.
    # No boot argument may synthesize board ownership.
    replace("bool bringUp() {", "bool bringUp(bool (*claimResources)(nx_qmp::Grant &)) {")
    replace("    if (!gPhyMuxLock) gPhyMuxLock = IOLockAlloc();",
            "    nx_qmp::Grant grant{};\n"
            "    if (!claimResources || !claimResources(grant) || !grant.valid()) {stage(-18); return false;}")
    section("    stage(2);", "    stage(3);")
    section("    stage(5);", "    stage(6);")
    # These SM8550 domains use POLL_CFG_GDSCR. Do not accept the down bit
    # or a contradictory state. Require the PHY's PIPE clock even at HS.
    replace("waitBits(reg, 0x80000000u, 0x80000000u, 100)",
            "waitBits(reg + 1, 3u << 15, 2u << 15, 100)")
    replace("native_usb_stats[statIndex] = *reg;", "native_usb_stats[statIndex] = reg[1];")
    # Cold, exclusive QMP ownership is separate from a cable notification.
    # Use the verified insertion's orientation, not the tablet's GPIO11
    # direction or a fixed CC1. Never reset a live DP client.
    section("// QMP USB3/DP combo PHY", "// The USB 3 path,", """\
// QMP USB3/DP combo PHY on the NX729J, no I2C retimer.
bool qmpInit(const nx_qmp::Grant &grant) {
    if (!grant.valid()) return false;
    if (!gQmpPhy.va && !mapRegion(gQmpPhy, 0x088e8000, 0x3000)) return false;
    auto reset = [&](unsigned off, uint32_t value) {
        volatile uint32_t *reg = gGcc.va + off/4;
        return grant.valid() && sm8550_gcc_update32(reg, 1u, value) &&
               grant.valid() && (*reg & 1u)==value;
    };
    if (!reset(0x50000,1) || !reset(0x50008,1)) return false;
    IODelay(20);
    if (!reset(0x50000,0) || !reset(0x50008,0) ||
        !grant.valid() || !rcg(0x39070,0) || !grant.valid() || !branch(0x39060) ||
        !grant.valid() || !branch(0x39064)) return false;
    struct QmpBus {
        const nx_qmp::Grant &grant;
        bool read(unsigned reg, uint32_t &v) {
            if (reg>=0x2000 || (reg&3)) return false;
            v=gQmpPhy.va[reg/4]; return true;
        }
        bool write(unsigned reg, uint32_t v) {
            if (reg>=0x2000 || (reg&3)) return false;
            gQmpPhy.va[reg/4]=v; barrier(); return true;
        }
        bool pipe() {
            if (!sm8550_gcc_update32(gGcc.va + 0x3906c / 4, 3u, 0) ||
                !grant.valid() || (gGcc.va[0x3906c/4]&3u) ||
                !sm8550_gcc_update32(gGcc.va + 0x39068 / 4, 0, 1u)) return false;
            return grant.valid() && (gGcc.va[0x39068/4]&1u);
        }
        bool pipeReady() {
            if (!waitBits(gGcc.va + 0x39068 / 4, 1u << 31, 0, 100)) return false;
            return grant.valid() && (gGcc.va[0x39068/4]&1u);
        }
        void delayUs(unsigned us) {IODelay(us);}
    } bus{grant};
    const auto state=nx_qmp::start(bus,grant,kQmpUsb3Init);
    native_usb_stats[33]=state.pcs;
    return state.result==nx_qmp::Result::Ready;
}
""")
    # The reviewed source's PS5169 implementation is retained. It is only
    # called after gUsbGrant has been installed, so the I2C/QUP writes cannot
    # occur on the ordinary usb=0 desktop boot.
    # Keep the reviewed SuperSpeed orientation helper, but continue to remove
    # the old SMMU diagnostic block below it.
    section("Region gSmmu;", "}  // namespace")
    replace("    const bool ok = gDpModeActive ? false : (retimerInit(reverse) && qmpInit(reverse));",
            "    const bool ok = gUsbGrant.valid() && !gDpModeActive && retimerInit(reverse) && qmpInit(gUsbGrant);")
    replace("bool retimerApplyModeLocked(uint8_t mode, bool reverse) {",
            "bool retimerApplyModeLocked(uint8_t mode, bool reverse) {\n    if (!gUsbGrant.valid()) return false;")
    section("    gSuperSpeed = superSpeedInit();", "    stage(8);",
            "    if (!grant.valid()) {stage(-7); return false;}\n"
            "    gUsbGrant = grant;\n"
            "    auto usbAbort = [&](int code) { gUsbGrant = {}; gUsbStarted = false; stage(code); return false; };\n"
            "    if (grant.route.status & (1u << 22)) {\n"
            "        if (!retimerInit(grant.route.reverse) || !qmpInit(grant) || !grant.valid()) return usbAbort(-7);\n"
            "        gSuperSpeed = true;\n"
            "    } else {\n"
            "        gSuperSpeed = false; // USB 2 HS-only dock, no QMP/SS writes.\n"
            "    }\n")
    replace("    if (!gdsc(0x50018, 6)", "    if (!grant.valid() || !gdsc(0x50018, 6)")
    replace("    if (!clocksAndResets())", "    if (!grant.valid() || !clocksAndResets())")
    replace("    if (!repeater(true, false))", "    if (!grant.valid() || !repeater(true, false))")
    replace("    phyInit();", "    if (!grant.valid()) {stage(-18); return false;}\n    phyInit();")
    # DisplayPort calls can arrive before the deferred USB worker has
    # completed bring-up. Keep the exported coordination hooks available to
    # the display path, but retain the existing register-map and mode guards.
    # The display provider must be able to finish its probe while USB remains
    # deferred. USB ownership is still admitted only by the grant callback.
    replace("    stage(9);\n    return true;", "    stage(9);\n    gUsbStarted = true;\n    return true;")
    replace("    if (!mapRegion(window, kAppleWindow, 0x1000)) {stage(-8); return false;}",
            "    if (!mapRegion(window, kAppleWindow, 0x1000)) return usbAbort(-8);")
    replace("    if ((id & 0xffff0000u) != 0x55330000u && (id & 0xffff0000u) != 0x33310000u && (id & 0xffff0000u) != 0x33320000u) {stage(-9); return false;}",
            "    if ((id & 0xffff0000u) != 0x55330000u && (id & 0xffff0000u) != 0x33310000u && (id & 0xffff0000u) != 0x33320000u) return usbAbort(-9);")
    replace('extern "C" int qcom_ps5169_set_mode(uint8_t mode, bool reverse, uint16_t *outId) {\n    if (!gGcc.va || mode > 3u) return -19;',
            'extern "C" int qcom_ps5169_set_mode(uint8_t mode, bool reverse, uint16_t *outId) {\n    if (!gGcc.va || !gUsbStarted || mode > 3u || !gUsbGrant.valid()) return -19;')
    replace('extern "C" int qcom_qmp_set_dp_mode(bool dpActive, bool fourLane, bool reverse) {\n    if (!gGcc.va) return -19;',
            'extern "C" int qcom_qmp_set_dp_mode(bool dpActive, bool fourLane, bool reverse) {\n    if (!gGcc.va || !gUsbStarted || !gUsbGrant.valid()) return -19;')
    section("        if (!gSuperSpeed ||", "        native_usb_stats[16]", """\
        write(0x700, read(0x700) & ~7u); // DCFG.DevSpd = USB2 high speed
        if (read(0x700) & 7u) return kIOReturnError;
""")
    # Only the sole EE0-owned APID may be used to program the PM8550B
    # repeater. Never guess the channel when APIDs alias or are missing.
    section("    for (uint32_t i = 0; i < count && i < 1024;", "    bool ok = s.apid", """\
    if (core.va[0] == 0x70000001u && count == 768) {
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t map = core.va[(0x2000 + 4 * i) / 4];
            if (((map >> 8) & 0xfffu) != 0x7fdu || (cnfg.va[i] & 7u)) continue;
            if (s.apid >= 0) {s.apid = -1; break;}
            s.apid = static_cast<int>(i);
        }
    }
""")
    replace("    if (!mapRegion(core, 0xc400000, 0x3000) || !mapRegion(cnfg, 0xc42d000, 0x1000 * 2)) return false;",
            """\
    nx_usb::ObserverGuard guard;
    if (!guard.ready()) return false;
    if (!mapRegion(core, 0xc400000, 0x3000)) return false;
    if (!mapRegion(cnfg, 0xc42d000, 0x2000)) {core.map->release(); return false;}""")
    replace('#include "QcomEusb2Phy.h"',
            '#include "QcomEusb2Phy.h"\n#include "NxUsbObserver.h"\n#include "NxEusb2.h"\n#include "NxQmp.h"')
    # Request just the selected APID from IOKit. In particular do not
    # request the whole writable channel bank up to the selected page.
    replace("s.obs + (0x20u * (uint32_t)s.apid) / 4", "s.obs")
    replace("s.chn + (0x1000u * (uint32_t)s.apid) / 4", "s.chn")
    section("    bool ok = s.apid", "    if (ok) {", """\
    bool ok = s.apid >= 0 &&
              mapRegion(obs, 0xc440000ull + 0x20ull * (uint32_t)s.apid, 0x20) &&
              mapRegion(chn, 0xc500000ull + 0x1000ull * (uint32_t)s.apid, 0x20);
""")
    # Profile-aware handoff. Do not overwrite an active repeater with the
    # tablet's fixed tuning or release the guard after an uncertain I/O.
    section("        if (init) {\n            ok = spmiWrite", "    }\n    Region *regions[]", """\
        const auto map = s.core[0x2000/4+s.apid], owner = s.cnfg[s.apid];
        auto owns = [&] {
            return guard.ready() && s.core[0]==0x70000001u && (s.core[1]&0x7ffu)==768 &&
                   ((map>>8)&0xfffu)==0x7fdu && !(owner&7u) &&
                   s.core[0x2000/4+s.apid]==map && s.cnfg[s.apid]==owner;
        };
        auto read = [&](uint8_t reg, uint8_t &v) {
            if (!spmiRead(s, reg, &v)) {guard.poison(); return false;}
            if (reg==8) native_usb_stats[8] = v | (uint32_t)s.apid << 16;
            return true;
        };
        auto write = [&](uint8_t reg, uint8_t v) {
            if (!spmiWrite(s, reg, v)) {guard.poison(); return false;}
            return true;
        };
        ok = nx_eusb2::configure(init, host, owns, read, write,
                                 [](unsigned us) {IODelay(us);}) == nx_eusb2::Ready;
""")
    # Keep the upstream host-role implementation.  The old private build
    # stripped it and forced kRoleDevice, which made a Hub impossible to
    # enumerate even after the controller was brought up.  Host transitions
    # are still serialized by roleThread and are only requested by the UCSI
    # partner report below.
    #
    # Do not remove the host mappings or qcom_ucsi_data_host().  The board
    # grant passed to bringUp() is the admission control for the first MMIO,
    # while roleThread remains the single owner of subsequent role changes.

    # Add a small board-owned Grant provider.  It derives only from a fresh
    # UCSI connector status and revalidates the exact generation/status before
    # every QMP access.  This intentionally admits USB3 only for the settled
    # host contract which advertises the USB lane bit.  No VBUS or rail change
    # is initiated by this callback.
    replace('namespace {\n// The DWC3 global',
            'extern QcomUcsi gUcsi;\n\nnamespace {\n'
            'bool boardReverse(bool &out) {\n'
            '    auto *d = IODeviceMemory::withRange(0xf100000, 0x10000);\n'
            '    if (!d) return false;\n'
            '    auto *m = d->map(kIOMapAnywhere | kIOMapInhibitCache);\n'
            '    if (!m) { d->release(); return false; }\n'
            '    out = (reinterpret_cast<volatile uint32_t *>(m->getVirtualAddress())[11 * 0x1000 / 4 + 1] & 1u) != 0;\n'
            '    m->release(); d->release(); return true;\n'
            '}\n'
            'bool boardGrantCurrent(const nx_qmp::Grant &g) {\n'
            '    bool reverse = false;\n'
            '    return gUcsi.ready && gUcsi.status_valid && gUcsi.connected && gUcsi.usb &&\n'
            '           gUcsi.connection_generation == g.route.generation &&\n'
            '           gUcsi.status == g.route.status && boardReverse(reverse) && reverse == g.route.reverse;\n'
            '}\n'
            'bool boardGrant(nx_qmp::Grant &g) {\n'
            '    if (!gUcsi.ready || !gUcsi.status_valid || !gUcsi.connected || !gUcsi.usb) return false;\n'
            '    const uint32_t s = gUcsi.status, gen = gUcsi.connection_generation;\n'
            '    const unsigned power = (s >> 16) & 7u, peer = s >> 29;\n'
            '    if (!gen || !nx_ucsi::View::stableForRouting(s) || !power || power > 5) return false;\n'
            '    const bool source = s & (1u << 20);\n'
            '    const nx_qmp::Data data = gUcsi.partner == kUcsiPartnerDfp ? nx_qmp::Data::Device :\n'
            '        (gUcsi.partner == kUcsiPartnerUfp || gUcsi.partner == kUcsiPartnerCableUfp) ? nx_qmp::Data::Host : nx_qmp::Data::None;\n'
            '    if (data == nx_qmp::Data::None) return false;\n'
            '    if (data == nx_qmp::Data::Host && (power != 3 || (peer != 2 && peer != 4))) return false;\n'
            '    bool reverse = false;\n'
            '    if (!boardReverse(reverse)) return false;\n'
            '    g.route = {nx_qmp::Mode::Usb3, data, reverse, source, gen, gen, s};\n'
            '    const uint8_t sink = power == 5 ? 2 : power == 4 ? 4 : 8;\n'
            '    g.cc = {gen, s, uint8_t(0x29 | (reverse ? 2u : 0u)), uint8_t(source ? 0u : sink), source ? uint8_t(8) : uint8_t(0), 0x39, true};\n'
            '    g.current = boardGrantCurrent;\n'
            '    return g.valid();\n'
            '}\n'
            'extern "C" bool qcom_dwc3_claim_resources(nx_qmp::Grant &g) {return boardGrant(g);}\n'
            '// The DWC3 global')

    # Remove the old signature shim and call-site replacement.  The provider
    # is now mandatory and is supplied by UsbProbe at the deferred start.
    replace('extern "C" bool qcom_dwc3_bring_up(void) {return bringUp();}',
            'extern "C" bool qcom_dwc3_bring_up(bool (*claimResources)(nx_qmp::Grant &)) {return bringUp(claimResources);}')
    return src


if __name__ == "__main__":
    src, dst = map(Path, sys.argv[1:])
    if src.resolve() == dst.resolve() or dst.name != "QcomDwc3.cpp":
        raise SystemExit("expected a separate QcomDwc3.cpp build copy")
    table = src.with_name("QcomQmpUsb3.h").read_bytes().replace(b"\r\n", b"\n")
    if hashlib.sha256(table).hexdigest() != QMP:
        raise SystemExit("QMP table changed. Recheck against the board and Linux before use.")
    dst.write_bytes(peripheral(src.read_text(encoding="utf-8")).encode())
