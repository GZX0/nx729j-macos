"""Fault-inject the NX729J ordered two-register session transitions."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


class UsbDualSession(unittest.TestCase):
    @unittest.skipUnless(CXX, "requires a C++17 compiler")
    def test_transitions(self):
        compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            exe = Path(folder) / ("dual.exe" if os.name == "nt" else "dual")
            env = dict(os.environ, TMP=folder, TEMP=folder)
            flags = ["-std=c++17", "-Wall", "-Wextra", "-Werror", "-UNDEBUG",
                     "-fno-exceptions", "-fno-rtti", "-nostdinc++", "-I", ROOT / "package"]
            subprocess.run([*compiler, *flags, ROOT / "tests/nx729j_usb_dual_session.cpp", "-o", exe],
                           cwd=folder, env=env, check=True)
            subprocess.run([exe], check=True, cwd=folder, timeout=15)


if __name__ == "__main__":
    unittest.main()
