"""Validate the NX729J digitizer descriptor and touch reports on the host."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("c++") or shutil.which("zig")


@unittest.skipUnless(CXX, "a C++17 compiler is required for the screen report test")
class TouchScreen(unittest.TestCase):
    def test_descriptor_and_routing(self):
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            compiler = [CXX, "c++"] if Path(CXX).stem == "zig" else [CXX]
            exe = Path(folder) / ("screen.exe" if os.name == "nt" else "screen")
            subprocess.run([*compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti",
                            ROOT / "tests/nx729j_screen_report_host.cpp", "-o", exe],
                           check=True, cwd=folder, env=dict(os.environ, TMP=folder, TEMP=folder))
            subprocess.run([exe], check=True, cwd=folder, timeout=10)
