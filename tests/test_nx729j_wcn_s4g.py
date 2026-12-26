"""Check NX729J S4G observation against an in-memory PM8550VS model."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


class WcnS4g(unittest.TestCase):
    @unittest.skipUnless(CXX, "requires a C++17 compiler")
    def test_s4g(self):
        compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
        flags = ["-std=c++17", "-Wall", "-Wextra", "-Werror", "-UNDEBUG",
                 "-fno-exceptions", "-fno-rtti", "-nostdinc++", "-I", ROOT / "package"]
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            env = dict(os.environ, TMP=folder, TEMP=folder)
            exe = Path(folder) / ("s4g.exe" if os.name == "nt" else "s4g")
            subprocess.run([*compiler, *flags, "-ffreestanding", "-x", "c++", "-c", "-", "-o", "header.o"],
                           input=b'#include "NxWcnS4g.h"\n', cwd=folder, env=env, check=True)
            subprocess.run([*compiler, *flags, ROOT / "tests/nx729j_wcn_s4g.cpp", "-o", exe],
                           cwd=folder, env=env, check=True)
            subprocess.run([exe], check=True, cwd=folder, timeout=15)


if __name__ == "__main__":
    unittest.main()
