"""Compile the freestanding GT9916R codec and exercise synthetic SPI packets."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


@unittest.skipUnless(CXX, "a C++ compiler is required for the Goodix host test")
class Goodix(unittest.TestCase):
    def test_berlin_d_packets(self):
        with tempfile.TemporaryDirectory() as folder:
            exe = Path(folder) / ("goodix.exe" if os.name == "nt" else "goodix")
            compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
            subprocess.run([*compiler, "-std=c++17", "-fno-exceptions", "-fno-rtti",
                            "-nostdinc++", "-Wall", "-Wextra", "-Werror",
                            ROOT / "package/tests/nx_goodix.cpp", "-o", exe],
                           cwd=folder, check=True)
            result = subprocess.run([exe], cwd=folder)
            self.assertEqual(result.returncode, 0, f"nx_goodix.cpp line {result.returncode}")
