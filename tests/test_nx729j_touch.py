"""Run the NX729J startup and transfer loop with mock MMIO, SPI and HID."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


@unittest.skipUnless(CXX, "C++17 compiler needed for the touch startup test")
class TouchStartup(unittest.TestCase):
    def test_startup_and_transfers(self):
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            cc = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
            flags = ["-Wall", "-Wextra", "-Werror"]
            obj = Path(folder) / "rpmh.o"
            exe = Path(folder) / ("touch.exe" if os.name == "nt" else "touch")
            env = dict(os.environ, TMP=folder, TEMP=folder)
            subprocess.run([*cc, "-x", "c", "-std=c11", *flags, "-c",
                            ROOT / "package/QcomRpmh.c", "-o", obj], check=True, cwd=folder, env=env)
            subprocess.run([*cc, "-std=c++17", *flags, "-fno-exceptions", "-fno-rtti",
                            ROOT / "tests/nx729j_touch_host.cpp", obj, "-o", exe],
                           check=True, cwd=folder, env=env)
            subprocess.run([exe], check=True, cwd=folder, timeout=10)
