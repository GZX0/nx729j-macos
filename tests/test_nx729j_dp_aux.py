"""DPTX0 AUX wire model. No phone or external test data is required."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")

@unittest.skipUnless(CXX,"requires C++17")
class Aux(unittest.TestCase):
    def replay(self, name):
        compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
        with tempfile.TemporaryDirectory(dir=ROOT if os.name=="nt" else None) as folder:
            out=Path(folder)/("model.exe" if os.name=="nt" else "model")
            subprocess.run([*compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-UNDEBUG", "-O2",
                            "-fno-exceptions", "-fno-rtti", "-nostdinc++", "-I", ROOT/"package",
                            ROOT/"tests"/("nx729j_"+name+".cpp"), "-o", out], check=True,
                           env=dict(os.environ,TMP=folder,TEMP=folder,TMPDIR=folder))
            subprocess.run([out], check=True, timeout=30)

    def test_controller(self):
        self.replay("dp_probe")

    def test_park_usb_pipe(self):
        self.replay("pipe_park")

    def test_training(self):
        self.replay("dp_rbr")

    def test_transmitter(self):
        self.replay("dp_rbr_board")

    def test_pattern(self):
        self.replay("dp_pattern")

    def test_scanout(self):
        self.replay("dp_scan")

    def test_desktop(self):
        self.replay("dp_desktop")

    def test_transport(self):
        self.replay("dp_aux")
