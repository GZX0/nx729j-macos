"""Exercise the CPU display wait directly from the device patch, without an upstream checkout."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


@unittest.skipUnless(CXX, "a C++17 compiler is required for the CPU display wait test")
class DisplayFence(unittest.TestCase):
    def test_wait_and_recovery(self):
        patch = (ROOT / "patches/nx729j-display.patch").read_text(encoding="utf-8").splitlines()
        start = patch.index("+    bool nxCpuFence;")
        end = patch.index("     void startDirect() {", start)
        self.assertTrue(all(line.startswith("+") for line in patch[start:end]))
        members = "".join(line[1:] + "\n" for line in patch[start:end])
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            (Path(folder) / "NxCpuFence.inc").write_text(members, encoding="utf-8")
            compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
            exe = Path(folder) / ("fence.exe" if os.name == "nt" else "fence")
            subprocess.run([*compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                            "-fno-exceptions", "-fno-rtti", "-nostdinc++", "-I", folder,
                            ROOT / "tests/nx729j_fence_host.cpp", "-o", exe],
                           check=True, cwd=folder, env=dict(os.environ, TMP=folder, TEMP=folder))
            subprocess.run([exe], check=True, cwd=folder, timeout=10)
