"""Exercise the real WCN worker dispatch against host MMIO in both builds."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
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
        code = (constants + part("uint32_t pinWord(", "bool waitClear(")
                + part("void sampleGcc(", "}  // namespace")
                + part('extern "C" void sheng_wifi_probe(', "// ---- The charger PMIC"))
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            (Path(folder) / "WcnProbe.inc").write_text(code, encoding="utf-8")
            compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
            exe = Path(folder) / ("wcn.exe" if os.name == "nt" else "wcn")
            for board in (1, 0):
                with self.subTest(NX729J_WCN=board):
                    subprocess.run([*compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                                    "-fno-exceptions", "-fno-rtti", "-nostdinc++", f"-DNX729J_WCN={board}",
                                    "-I", folder, "-I", ROOT / "package", ROOT / "tests/nx729j_wcn_host.cpp",
                                    "-o", exe], check=True, cwd=folder, env=dict(os.environ, TMP=folder, TEMP=folder))
                    subprocess.run([exe], check=True, cwd=folder, timeout=10)
