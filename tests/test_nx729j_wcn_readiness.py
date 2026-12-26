"""Exercise the SPMI cross-check inside the existing simulated WLAN power owner."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


@unittest.skipUnless(CXX, "requires a C++17 compiler")
class WcnReadiness(unittest.TestCase):
    def test_power_owner(self):
        # Reuse the cmd-db, saved AP votes and board model from the power test.
        power = (ROOT / "tests/nx729j_wcn_power.cpp").read_text(encoding="utf-8")
        board = power[:power.index("static void denied(Board &b)")]
        compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as tmp:
            folder = Path(tmp)
            (folder / "PowerBoard.inc").write_text(board, encoding="utf-8")
            env = dict(os.environ, TMP=tmp, TEMP=tmp)
            rpmh = folder / "QcomRpmh.o"
            exe = folder / ("readiness.exe" if os.name == "nt" else "readiness")
            flags = ["-UNDEBUG", "-Wall", "-Wextra", "-Werror"]
            subprocess.run([*compiler, "-x", "c", "-std=c11", *flags, "-c",
                            ROOT / "package/QcomRpmh.c", "-o", rpmh], check=True, cwd=folder, env=env)
            subprocess.run([*compiler, "-std=c++17", *flags, "-fno-rtti", "-fno-exceptions",
                            "-nostdinc++", "-I", ROOT / "package", "-I", folder,
                            ROOT / "tests/nx729j_wcn_readiness.cpp", rpmh, "-o", exe],
                           check=True, cwd=folder, env=env)
            subprocess.run([exe], check=True, cwd=folder, timeout=10)

    def test_clock_route(self):
        compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as tmp:
            folder = Path(tmp)
            exe = folder / ("clock.exe" if os.name == "nt" else "clock")
            subprocess.run([*compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-UNDEBUG",
                            "-fno-rtti", "-fno-exceptions", "-nostdinc++", "-I", ROOT / "package",
                            ROOT / "tests/nx729j_wcn_clock.cpp", "-o", exe], check=True, cwd=folder,
                           env=dict(os.environ, TMP=tmp, TEMP=tmp))
            subprocess.run([exe], check=True, cwd=folder, timeout=10)
