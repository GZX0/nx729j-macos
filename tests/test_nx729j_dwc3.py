"""Exercise the generated NX729J USB device path without an XNU checkout."""
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
DWC3 = Path(os.environ.get("NX729J_DWC3", ROOT / "drivers/QcomDwc3/QcomDwc3.cpp"))
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")
generate = runpy.run_path(str(ROOT / "scripts/nx729j-dwc3.py"))["peripheral"]


class Dwc3(unittest.TestCase):
    def test_reject_new_driver(self):
        with self.assertRaises(ValueError):
            generate("bool bringUp() {return true;}")

    @unittest.skipUnless(DWC3.is_file(), "requires the pinned QcomDwc3 submodule")
    def test_board_isolation(self):
        src = generate(DWC3.read_text(encoding="utf-8"))
        for word in ("selectUtmiClock", "superSpeedInit", "gXhciRegs", "enterHost(", "followOrientation",
                     "qcom_dwc3_claim_resources", "forceHostThread", "qcom_ucsi_data_host"):
            self.assertTrue(word in src, word)
        for word in ("extern \"C\" bool qcom_dwc3_bring_up(bool (*claimResources)(nx_qmp::Grant &))",
                     "boardGrantCurrent", "standardMuxOnly", "OSDefineMetaClassAndStructors(QcomDwc3Xdci",
                     "OSDefineMetaClassAndStructors(QcomDwc3Xhci",
                     "if (read(0x700) & 7u) return kIOReturnError;", "nx_qmp::start(bus,grant,kQmpUsb3Init)",
                     "if (!sm8550_gcc_update32(gGcc.va + 0x3906c",
                     "!sm8550_gcc_update32(gGcc.va + 0x39068",
                     "if (!waitBits(gGcc.va + 0x39068 / 4, 1u << 31, 0, 100))",
                     "bool gUsbStarted = false;",
                     "Region gGcc, gScratch, gPhy, gTcsrMap, gRetimerSe, gQmpPhy;",
                     "GeniI2c gRetimerBus;",
                     "if (!gUsbGrant.valid()) return false;",
                     "gUsbGrant = grant;",
                     "gSuperSpeed = true;",
                     "if (!gGcc.va || !gUsbStarted || mode > 3u || !gUsbGrant.valid())",
                     "if (!gGcc.va || !gUsbStarted || !gUsbGrant.valid()) return -19;"):
            self.assertTrue(word in src, word)
        self.assertNotIn("bool superSpeedInit() { return false; }", src)
        self.assertNotIn("bool retimerApplyModeLocked(uint8_t, bool) { return false; }", src)

    @unittest.skipUnless(DWC3.is_file() and DWC3.with_name("QcomQmpUsb3.h").is_file() and CXX,
                         "requires QcomDwc3 with its QMP table and a C++17 compiler")
    def test_generated_controller(self):
        src = generate(DWC3.read_text(encoding="utf-8"))

        def function(name):
            begin = src.index(name)
            return src[begin:src.index("\n}", begin) + 2]

        with tempfile.TemporaryDirectory() as folder:
            code = Path(folder) / "Controller.inc"
            code.write_text("\n".join(function(k) for k in (
                "bool gdsc(", "bool repeater(", "bool qmpInit(", "bool bringUp(", "void wantRole(",
                "void cableChanged()")), encoding="utf-8")
            cc = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
            exe = Path(folder) / ("usb.exe" if os.name == "nt" else "usb")
            subprocess.run([*cc, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                            "-fno-exceptions", "-fno-rtti", "-nostdinc++", "-I", folder, "-I", ROOT / "package",
                            "-I", DWC3.parent,
                            ROOT / "tests/nx729j_dwc3.cpp", "-o", exe], check=True,
                           cwd=folder, env=dict(os.environ, TMP=folder, TEMP=folder))
            subprocess.run([exe], check=True, cwd=folder, timeout=10)
