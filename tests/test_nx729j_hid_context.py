"""Exercise the multi-slot xHCI input and output context layout."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


class HidContexts(unittest.TestCase):
    @unittest.skipUnless(CXX, "a C++17 compiler is required")
    def test_child_dma_and_contexts(self):
        compiler = [CXX, "c++"] if Path(CXX).stem == "zig" else [CXX]
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            out = Path(folder) / ("hid-context.exe" if os.name == "nt" else "hid-context")
            subprocess.run([*compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-UNDEBUG",
                            "-I", ROOT / "package", ROOT / "tests/nx729j_hid_context.cpp", "-o", out],
                           check=True, cwd=folder, env=dict(os.environ, TMP=folder, TEMP=folder))
            subprocess.run([out], check=True, cwd=folder, timeout=15)
