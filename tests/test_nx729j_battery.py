"""Check the NX729J battery GETs and GLINK exchange entirely in memory."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("c++") or shutil.which("zig")


@unittest.skipUnless(CXX, "a C++17 compiler is required for battery tests")
class BatteryRead(unittest.TestCase):
    def test_get_messages(self):
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
            options = dict(check=True, cwd=folder, env=dict(os.environ, TMP=folder, TEMP=folder))
            flags = [*compiler, "-O2", "-UNDEBUG", "-Wall", "-Wextra", "-Werror"]
            glink = Path(folder) / "QcomGlink.o"
            subprocess.run([*flags, "-x", "c", "-std=c11", "-c", ROOT / "package/QcomGlink.c",
                            "-o", glink], **options)
            exe = Path(folder) / ("battery.exe" if os.name == "nt" else "battery")
            subprocess.run([*flags, "-std=c++17", "-fno-exceptions", "-fno-rtti", "-nostdinc++",
                            ROOT / "tests/nx729j_battery_host.cpp", glink, "-o", exe], **options)
            subprocess.run([exe], timeout=20, **options)
