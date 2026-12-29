"""Verify TSENS sampling against the NX729J register and profile boundaries."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("c++") or shutil.which("zig")


@unittest.skipUnless(CXX, "requires a C++17 compiler")
class Tsens(unittest.TestCase):
    def test_tsens(self):
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            compiler = [CXX, "c++"] if Path(CXX).stem == "zig" else [CXX]
            exe = Path(folder) / ("tsens.exe" if os.name == "nt" else "tsens")
            subprocess.run([*compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-fno-exceptions",
                            "-fno-rtti", ROOT / "tests/nx729j_tsens_host.cpp", "-o", exe],
                           check=True, cwd=folder, env=dict(os.environ, TMP=folder, TEMP=folder))
            subprocess.run([exe], check=True, cwd=folder, timeout=10)
