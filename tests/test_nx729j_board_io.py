"""Local MMIO and protocol simulations. No kernel build or device connection."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")
QMP = Path(os.environ.get("NX729J_DWC3", ROOT / "drivers/QcomDwc3/QcomDwc3.cpp")).with_name("QcomQmpUsb3.h")
UFS = Path(os.environ.get("NX729J_UFS_SOURCE", ROOT / "drivers/ShengUfs"))
GOP = Path(os.environ.get("NX729J_GOP_SOURCE", ROOT / "drivers/GopFramebuffer"))


@unittest.skipUnless(CXX, "requires a C++17 compiler")
class BoardIO(unittest.TestCase):
    def exercise(self, name, extra=()):
        with tempfile.TemporaryDirectory() as folder:
            if name=="dp_client":
                # Substitute only the OS headers and import declarations.
                # All production class methods, including start/stop and
                # asynchronous vblank delivery, compile and run together.
                ext=(ROOT/"package/ShengExternalDisplay.cpp").read_text(encoding="utf-8")
                ext=ext[:ext.index('extern "C" {')] + ext[ext.index("namespace {"):]
                ext="\n".join(line for line in ext.splitlines() if not
                    line.startswith(('#include <','#include "OriginalLegacyFramebufferABI.h"')))
                ext=ext.replace(" override {"," {").replace('__attribute__((section("__DATA_CONST,__const")))', '')
                (Path(folder)/"nx_display_class.inc").write_text(ext,encoding="utf-8")
                extra=(*extra,"-I",folder,"-I",GOP,"-DNX729J_PANEL=1","-DNX729J_DESKTOP=1")
            if name in ("dp_display", "dp_buffers", "dp_training"):
                source = (ROOT / "package/ShengDp.cpp").read_text(encoding="utf-8")
                ext = (ROOT / "package/ShengExternalDisplay.cpp").read_text(encoding="utf-8")
                def body(begin,end):
                    i = source.index(begin)
                    return source[i:source.index(end,i)]
                pieces = (body("struct MmioWin {","// Keep static __DATA"),
                          body("bool nxDpCurrent(","\n#endif"),
                          body("void dpDpuProgramSspp(","void dpQuiesceLinkLocked("),
                          body("bool dpDpuStartLocked(","bool trainAndStartLocked("),
                          body("bool sheng_dp_is_ready(","bool sheng_dp_set_mode(") +
                          body("bool sheng_dp_dpu_start(","uint32_t sheng_dp_dpu_frame_count(") +
                          body("void notifyHotplugUnlocked(","void teardownDpLocked(") +
                          body("void sheng_dp_set_hotplug_cb(","uint32_t sheng_dp_max_pclk_khz("),
                          ext[ext.index("    void handleHotplugOnGate("):ext.index("    void publishBaselineLimits(")] +
                          ext[ext.index("    IOReturn setDigitalOutMode("):ext.index("    bool validateSwap(")])
                for i,piece in enumerate(pieces):
                    (Path(folder)/f"nx_ext{i}.inc").write_text(piece,encoding="utf-8")
                if name=="dp_training":
                    train=(body("int dpAuxTransferOnce(","\n#ifdef NX729J_PANEL\nbool dpReadEdidBlock")+
                           body("bool dpCtrlSetPattern(","\n#ifdef NX729J_PANEL\nbool nxDpCurrent("))
                    (Path(folder)/"nx_train.inc").write_text(train,encoding="utf-8")
                if name == "dp_buffers":
                    parts=(ext[ext.index("constexpr unsigned kExtSmmuSlotBase"):ext.index("// [0]=conn")],
                           ext[ext.index("    struct DirectSlot {"):ext.index("    struct SwapInfo {")] +
                           ext[ext.index("    DirectSlot directSlots["):ext.index("    static constexpr unsigned kValidatedCap")] +
                           ext[ext.index("    bool releaseScratch("):ext.index("    bool publishEdidProperties(")])
                    for i,piece in enumerate(parts):
                        (Path(folder)/f"nx_slots{i}.inc").write_text(piece,encoding="utf-8")
                    if (UFS / "SmmuTakeover.h").is_file():
                        layout=(UFS / "SmmuTakeover.h").read_text(encoding="utf-8")
                        defs="\n".join(line for line in layout.splitlines()
                                       if line.startswith("static constexpr uint32_t kDpuSmmu"))
                        (Path(folder)/"nx_layout.inc").write_text(defs,encoding="utf-8")
                        extra=(*extra,"-DNX_UFS_LAYOUT=1")
                extra=(*extra,"-I",folder)
            cc = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
            exe = Path(folder) / ("board.exe" if os.name == "nt" else "board")
            subprocess.run([*cc, *extra, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                            "-fno-exceptions", "-fno-rtti", "-nostdinc++", "-I", ROOT / "package",
                            ROOT / f"tests/nx729j_{name}.cpp", "-o", exe], check=True,
                           cwd=folder, env=dict(os.environ, TMP=folder, TEMP=folder))
            if name=="dp_client":
                for case in ("1080","720","hbr","retain","unmap","props","no-fence","timeout",
                             "no-timer","no-map","no-memory","stopped","power","clock","early","quiesce"):
                    with self.subTest(case=case):
                        subprocess.run([exe,case],cwd=folder,check=True,timeout=15)
            else:
                subprocess.run([exe], cwd=folder, check=True, timeout=15)

    def test_dp_route(self):
        self.exercise("dp_route")

    @unittest.skipUnless(QMP.is_file(), "requires the pinned QcomDwc3 submodule")
    def test_qmp(self):
        self.exercise("qmp", ("-I", QMP.parent))

    def test_dp_modes(self):
        self.exercise("dp_modes")

    def test_external_display_switch(self):
        self.exercise("dp_display", ("-DNX729J_PANEL=1",))
        build=(ROOT / "scripts/build-gop-legacy-display-27.py").read_text(encoding="utf-8")
        statement=build[build.index("compile_cpp(KITS / 'ShengExternalDisplay.cpp'"):build.index("ext_raw =")]
        self.assertIn("-DNX729J_PANEL=1",statement)

    def test_external_display_buffers(self):
        self.exercise("dp_buffers", ("-DNX729J_PANEL=1",))

    @unittest.skipUnless((GOP/"NativeLegacyRequest.h").is_file(),"requires pinned GopFramebuffer")
    def test_nx_iomfb_desktop(self):
        self.exercise("dp_client")
        cmd=(ROOT/"scripts/build-gop-legacy-display-27.py").read_text(encoding="utf-8")
        self.assertEqual(cmd.count("-DNX729J_DESKTOP=1"),2)

    def test_external_display_training(self):
        self.exercise("dp_training", ("-DNX729J_PANEL=1",))

    def test_fan_pwm(self):
        self.exercise("fan_pwm")

    def test_legacy_dp_core(self):
        for lang, std in (("c", "c11"), ("c++", "c++17")):
            with self.subTest(lang=lang), tempfile.TemporaryDirectory() as folder:
                cc = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
                exe = Path(folder) / ("dp.exe" if os.name == "nt" else "dp")
                subprocess.run([*cc, "-x", lang, "-std=" + std, "-Wall", "-Wextra", "-Werror",
                                ROOT / "package/tests/sheng_dp_core_host.c", "-o", exe], check=True,
                               cwd=folder, env=dict(os.environ, TMP=folder, TEMP=folder))
                subprocess.run([exe], cwd=folder, check=True, timeout=15)
