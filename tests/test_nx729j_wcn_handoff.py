"""Run the Wi-Fi power owner and ADSP handoff against a read-only DRV2."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


@unittest.skipUnless(CXX, "requires a C++17 compiler")
class WcnHandoff(unittest.TestCase):
    def test_claim(self):
        source = (ROOT / "package/WifiProbe.cpp").read_text(encoding="utf-8")

        def section(start, stop):
            begin = source.index(start)
            return source[begin:source.index(stop, begin)]

        code = (section("IOLock *gWcnLock;", "// The MEM window")
                + section("unsigned nxWcnStackStarted;", "#endif")
                + "static void startup(int r) { bool netDone = false;\n"
                + section("        if (!netDone && nw_wifi_stats.stage", "        if (!busy)")
                + "}\n" + section("static void nxWcnDrv2Report(", "void nxWcnReadRails(")
                + section("static int nxWcnSeal(", "#endif"))
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            temp = Path(folder)
            (temp / "WcnClaim.inc").write_text(code, encoding="utf-8")
            exe = temp / ("handoff.exe" if os.name == "nt" else "handoff")
            cc = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
            subprocess.run([*cc, "-std=c++17", "-O2", "-UNDEBUG", "-Wall", "-Wextra", "-Werror",
                            "-DNX729J_WCN=1", "-fno-exceptions", "-fno-rtti", "-nostdinc++",
                            "-I", temp, "-I", ROOT / "package", ROOT / "tests/nx729j_wcn_handoff.cpp",
                            "-o", exe], check=True, cwd=temp, env=dict(os.environ, TMP=folder, TEMP=folder))
            for wait0 in (0, 1):
                for wait2 in (0, 7):
                    for mask in (1, 3):
                        with self.subTest(wait0=wait0, wait2=wait2, mask=mask):
                            subprocess.run([exe, str(wait0), str(wait2), str(mask)],
                                           check=True, timeout=10, cwd=temp)
