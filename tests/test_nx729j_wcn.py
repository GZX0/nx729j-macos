"""Exercise the real WCN worker dispatch against host MMIO in both builds."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import time
import unittest


ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


@unittest.skipUnless(CXX, "a C++17 compiler is required to test the WCN observer")
class WcnProbe(unittest.TestCase):
    def test_observer_and_sheng_dispatch(self):
        source = (ROOT / "package/WifiProbe.cpp").read_text(encoding="utf-8")

        def part(start, end):
            i = source.index(start)
            return source[i:source.index(end, i)]

        constants = part("constexpr uint64_t kGcc =", "struct Window {")
        # Several GCC and PCIe constants are only used by the full driver.
        constants = constants.replace("constexpr ", "[[maybe_unused]] constexpr ")
        bluetooth = (ROOT / "package/BluetoothProbe.cpp").read_text(encoding="utf-8")
        code = (part('extern "C" void native_wifi_logf(', "// [0] stage")
                + "[[maybe_unused]] " + part("constexpr uint64_t kRscDrv =", "// [20] bit i: rail")
                + constants + part("uint32_t pinWord(", "bool waitClear(")
                + part("void sampleGcc(", "}  // namespace")
                + part('extern "C" void sheng_wifi_probe(', "// ---- The charger PMIC")
                + bluetooth[bluetooth.index('extern "C" void sheng_bluetooth_probe('):])
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            (Path(folder) / "WcnProbe.inc").write_text(code, encoding="utf-8")
            (Path(folder) / "WcnPower.inc").write_text(
                part("IOLock *gWcnLock;", "// The MEM window"), encoding="utf-8")
            compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
            rpmh = Path(folder) / "QcomRpmh.o"
            subprocess.run([*compiler, "-x", "c", "-std=c11", "-Wall", "-Wextra", "-Werror", "-c",
                            ROOT / "package/QcomRpmh.c", "-o", rpmh], check=True, cwd=folder,
                           env=dict(os.environ, TMP=folder, TEMP=folder))
            for board in (1, 0):
                with self.subTest(NX729J_WCN=board):
                    exe = Path(folder) / (f"wcn-{board}.exe" if os.name == "nt" else "wcn")
                    subprocess.run([*compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                                    "-fno-exceptions", "-fno-rtti", "-nostdinc++", f"-DNX729J_WCN={board}",
                                    "-I", folder, "-I", ROOT / "package", ROOT / "tests/nx729j_wcn_host.cpp", rpmh,
                                    "-o", exe], check=True, cwd=folder, env=dict(os.environ, TMP=folder, TEMP=folder))
                    subprocess.run([exe], check=True, cwd=folder, timeout=10)
                    if os.name == "nt":
                        # Windows can hold the executable briefly after process exit.
                        for attempt in range(10):
                            try:
                                exe.unlink()
                                break
                            except PermissionError:
                                if attempt == 9:
                                    raise
                                time.sleep(0.1)
