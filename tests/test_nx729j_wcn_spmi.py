"""Run the NX729J WCN SPMI observer against synthetic arbiter registers."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import time
import unittest


ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


@unittest.skipUnless(CXX, "a C++17 compiler is required for the SPMI observer test")
class WcnSpmi(unittest.TestCase):
    def test_observer(self):
        compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            source = (ROOT / "package/WifiProbe.cpp").read_text(encoding="utf-8")
            constants = [line for line in source.splitlines() if line.startswith(
                ("constexpr uint64_t kSpmiCore =", 'extern "C" { volatile int32_t nx_wcn_spmi[',
                 'extern "C" { volatile int32_t nx_wcn_vset[', 'extern "C" { volatile int32_t nx_typec['))]
            start = source.index("void nxObserveSpmi(bool detailed) {")
            end = source.index("\n}", start) + 2
            (Path(folder) / "SpmiWorker.inc").write_text(
                "\n".join([*constants, source[start:end]]), encoding="utf-8")
            exe = Path(folder) / ("spmi.exe" if os.name == "nt" else "spmi")
            subprocess.run([*compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                            "-fno-rtti", "-fno-exceptions", "-nostdinc++", "-I", folder, "-I", ROOT / "package",
                            ROOT / "tests/nx729j_wcn_spmi.cpp", "-o", exe], check=True, cwd=folder,
                           env=dict(os.environ, TMP=folder, TEMP=folder))
            subprocess.run([exe], check=True, cwd=folder, timeout=10)
            if os.name == "nt":
                for attempt in range(10):
                    try:
                        exe.unlink()
                        break
                    except PermissionError:
                        if attempt == 9:
                            raise
                        time.sleep(0.1)
