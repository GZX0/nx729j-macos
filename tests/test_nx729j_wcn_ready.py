"""Exercise the read-only ADSP readiness hint against the handoff fixture."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


@unittest.skipUnless(CXX, "requires a C++17 compiler")
class WcnReady(unittest.TestCase):
    def test_no_reservation(self):
        source = (ROOT / "package/WifiProbe.cpp").read_text(encoding="utf-8")
        fixture = (ROOT / "tests/nx729j_wcn_handoff.cpp").read_text(encoding="utf-8")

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
            (temp / "WcnFixture.inc").write_text(fixture[:fixture.index("int main(")], encoding="utf-8")
            exe = temp / ("ready.exe" if os.name == "nt" else "ready")
            cc = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
            subprocess.run([*cc, "-std=c++17", "-O2", "-UNDEBUG", "-Wall", "-Wextra", "-Werror",
                            "-DNX729J_WCN=1", "-fno-exceptions", "-fno-rtti", "-nostdinc++",
                            "-I", temp, "-I", ROOT / "package", ROOT / "tests/nx729j_wcn_ready.cpp",
                            "-o", exe], check=True, cwd=temp, env=dict(os.environ, TMP=folder, TEMP=folder))
            subprocess.run([exe], check=True, timeout=10, cwd=temp)
