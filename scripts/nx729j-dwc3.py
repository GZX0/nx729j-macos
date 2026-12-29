#!/usr/bin/env python3
"""Prepare a private USB2 peripheral build of UniXNU/QcomDwc3 at 7c13943.

Leave the shared checkout and the other OS profiles untouched. Keep the
controller class names and translation unit basename for the ABI builder.
"""
import hashlib
from pathlib import Path
import sys


SOURCE = "6b529ff9afe703a7d0cec17c1bc13f4e8e6e5f624def0b330b4f033c61f2609f"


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
    section("Region gGcc,", "void stage(", "Region gGcc, gScratch, gPhy, gTcsrMap, gQmpPhy;\n")
    section("// Rails of the eUSB2", "bool gdsc(")
    section("Region gSmmu;", "}  // namespace")
    section("// with usb=2,", "volatile uint32_t native_usb_stats", """\
// NX729J: [0] = -18 means no USB lease. [5:6] CFG_GDSCR, [33] QMP,
// [35] cable events and [44:45] role. No tablet SMMU diagnostic loop.
""")
    section("// After the module's metaclasses are registered:", 'extern "C" void qcom_dwc3_publish(',
            'extern "C" void qcom_dwc3_diag(bool) {}\n')
    # An optional weak_import would still need to resolve at static link.
    # No boot argument may synthesize board ownership.
    replace("bool bringUp() {", "bool bringUp(bool (*claimResources)()) {")
    replace("return bringUp();", "return bringUp(nullptr);")
    replace("    if (!gPhyMuxLock) gPhyMuxLock = IOLockAlloc();",
            "    if (!claimResources || !claimResources()) {stage(-18); return false;}")
    section("    stage(2);", "    stage(3);")
    section("    stage(5);", "    stage(6);")
    # These SM8550 domains use POLL_CFG_GDSCR. Do not accept the down bit
    # or a contradictory state. Require the PHY's PIPE clock even at HS.
    replace("waitBits(reg, 0x80000000u, 0x80000000u, 100)",
            "waitBits(reg + 1, 3u << 15, 2u << 15, 100)")
    replace("native_usb_stats[statIndex] = *reg;", "native_usb_stats[statIndex] = reg[1];")
    section("    sm8550_gcc_update32(gGcc.va + 0x3906c", "    wr(kQmpComPower", """\
    if (!sm8550_gcc_update32(gGcc.va + 0x3906c / 4, 3u, 0) ||
        !sm8550_gcc_update32(gGcc.va + 0x39068 / 4, 0, 1u)) return false;
""")
    replace("    native_usb_stats[33] = rd(kQmpStatus);", """\
    native_usb_stats[33] = rd(kQmpStatus);
    if (!waitBits(gGcc.va + 0x39068 / 4, 1u << 31, 0, 100)) return false;""")
    # No PS5169, no I2C on GPIO28/29, no GPIO7 reset or GPIO11 direction.
    section("// dwc3_qcom_select_utmi_clk", "void vbusOverride(")
    section("// PS5169 retimer on", "// QMP USB3/DP combo PHY")
    section("// The USB 3 path,", "}  // namespace")
    section("    gSuperSpeed = superSpeedInit();", "    stage(8);",
            "    if (!qmpInit(false)) {stage(-7); return false;}\n")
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
            '#include "QcomEusb2Phy.h"\n#include "NxUsbObserver.h"\n#include "NxEusb2.h"')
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
    # Preserve both ABI classes. Only ever route the device controller.
    section("bool gForceHost;", "void wantRole(", "QcomDwc3Nub *gDeviceNub;\n")
    replace("    gRoleWanted = role;", "    gRoleWanted = role == kRoleDevice ? kRoleDevice : kRoleNone;")
    replace("    wantRole(gForceHost ? kRoleHost : role);", "    wantRole(role);")
    section("void forceHostThread(", "void leaveRole(")
    section("    } else if (role == kRoleHost && gHostNub)", "        QcomDwc3Nub::route(gDeviceNub);", """\
    }
}
void enterRole(int role) {
    if (role == kRoleDevice) {
""")
    section("void hostStats()", "void roleThread(")
    section("            if (gRoleApplied != kRoleHost)", "        const int role = gRoleWanted;", """\
            IOLockSleep(gRoleLock, &gRoleWanted, THREAD_UNINT);
        }
""")
    replace("        if (role == kRoleHost) gDeviceStackAllowed = false;\n", "")
    replace("!gRoleLock || !mapRegion(gGlobals, kAppleWindow, 0x1000) || !mapRegion(gXhciRegs, kCore, 0x1000) ||",
            "!gRoleLock ||")
    section("// Board DisplayPort Alt-Mode", 'extern "C" void qcom_dwc3_host_load', """\
extern "C" int qcom_ps5169_set_mode(uint8_t, bool, uint16_t *) {return -19;}
extern "C" int qcom_qmp_set_dp_mode(bool, bool, bool) {return -19;}
""")
    section('extern "C" uint32_t qcom_ucsi_request_data_host(', 'extern "C" bool qcom_ucsi_connection(', """\
extern "C" uint32_t qcom_ucsi_request_data_host(uint8_t *) {return 0;}
extern "C" int qcom_ucsi_data_host(void) {return -95;}
""")
    section("        // usb-host=<seconds>", "        gRoleLock =")
    section("        if (forced &&", "        __atomic_thread_fence(")
    return src


if __name__ == "__main__":
    src, dst = map(Path, sys.argv[1:])
    if src.resolve() == dst.resolve() or dst.name != "QcomDwc3.cpp":
        raise SystemExit("expected a separate QcomDwc3.cpp build copy")
    dst.write_bytes(peripheral(src.read_text(encoding="utf-8")).encode())
