"""Compile the standalone button filter and exercise timestamped sample traces."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


@unittest.skipUnless(CXX, "a C++17 compiler is required for the key filter test")
class KeyFilter(unittest.TestCase):
    def test_debounce_and_chords(self):
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
            exe = Path(folder) / ("keys.exe" if os.name == "nt" else "keys")
            subprocess.run([*compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                            "-fno-exceptions", "-fno-rtti", "-nostdinc++",
                            ROOT / "tests/nx729j_key_filter_host.cpp", "-o", exe],
                           check=True, cwd=folder, env=dict(os.environ, TMP=folder, TEMP=folder))
            subprocess.run([exe], check=True, cwd=folder, timeout=10)
