"""Exercise the NX729J fixed I2C reads on a virtual MMIO engine."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


@unittest.skipUnless(CXX, "requires a C++17 compiler")
class AccessoryBus(unittest.TestCase):
    def test_accessory_reads(self):
        compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            exe = Path(folder) / ("bus.exe" if os.name == "nt" else "bus")
            env = dict(os.environ, TMP=folder, TEMP=folder)
            subprocess.run([*compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-UNDEBUG",
                            "-fno-exceptions", "-fno-rtti", "-nostdinc++",
                            ROOT / "tests/nx729j_accessory_bus.cpp", "-o", exe],
                           cwd=folder, env=env, check=True)
            subprocess.run([exe], cwd=folder, check=True, timeout=10)
