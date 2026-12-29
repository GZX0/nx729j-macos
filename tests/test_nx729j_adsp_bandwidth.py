"""Exercise the offline ADSP bandwidth model against synthetic cmd-db data."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


@unittest.skipUnless(CXX, "requires a C++17 compiler")
class AdspBandwidth(unittest.TestCase):
    def test_plans_and_release(self):
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
            opts = dict(check=True, cwd=folder, env=dict(os.environ, TMP=folder, TEMP=folder))
            flags = [*compiler, "-O2", "-UNDEBUG", "-Wall", "-Wextra", "-Werror"]
            obj = Path(folder) / "rpmh.o"
            exe = Path(folder) / ("bandwidth.exe" if os.name == "nt" else "bandwidth")
            subprocess.run([*flags, "-x", "c", "-std=c11", "-c", ROOT / "package/QcomRpmh.c",
                            "-o", obj], **opts)
            subprocess.run([*flags, "-std=c++17", "-fno-exceptions", "-fno-rtti", "-nostdinc++",
                            ROOT / "tests/nx729j_adsp_bandwidth.cpp", obj, "-o", exe], **opts)
            subprocess.run([exe], timeout=10, **opts)
