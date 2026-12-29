"""Local MMIO and protocol simulations. No kernel build or device connection."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")
QMP = Path(os.environ.get("NX729J_DWC3", ROOT / "drivers/QcomDwc3/QcomDwc3.cpp")).with_name("QcomQmpUsb3.h")


@unittest.skipUnless(CXX, "requires a C++17 compiler")
class BoardIO(unittest.TestCase):
    def exercise(self, name, extra=()):
        with tempfile.TemporaryDirectory() as folder:
            cc = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
            exe = Path(folder) / ("board.exe" if os.name == "nt" else "board")
            subprocess.run([*cc, *extra, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                            "-fno-exceptions", "-fno-rtti", "-nostdinc++", "-I", ROOT / "package",
                            ROOT / f"tests/nx729j_{name}.cpp", "-o", exe], check=True,
                           cwd=folder, env=dict(os.environ, TMP=folder, TEMP=folder))
            subprocess.run([exe], cwd=folder, check=True, timeout=15)

    def test_dp_route(self):
        self.exercise("dp_route")

    @unittest.skipUnless(QMP.is_file(), "requires the pinned QcomDwc3 submodule")
    def test_qmp(self):
        self.exercise("qmp", ("-I", QMP.parent))

    def test_dp_modes(self):
        self.exercise("dp_modes")

    def test_fan_pwm(self):
        self.exercise("fan_pwm")

    def test_legacy_dp_core(self):
        for lang, std in (("c", "c11"), ("c++", "c++17")):
            with self.subTest(lang=lang), tempfile.TemporaryDirectory() as folder:
                cc = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
                exe = Path(folder) / ("dp.exe" if os.name == "nt" else "dp")
                subprocess.run([*cc, "-x", lang, "-std=" + std, "-Wall", "-Wextra", "-Werror",
                                ROOT / "package/tests/sheng_dp_core_host.c", "-o", exe], check=True,
                               cwd=folder, env=dict(os.environ, TMP=folder, TEMP=folder))
                subprocess.run([exe], cwd=folder, check=True, timeout=15)
