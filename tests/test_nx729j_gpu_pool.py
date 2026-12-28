"""Exercise GPU memory exclusions with and without the phone's ADSP."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


@unittest.skipUnless(CXX, "requires a C++17 compiler")
class GpuPool(unittest.TestCase):
    def test_memory_ranges(self):
        cc = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            temp = Path(folder)
            for header in ("IOKit/IOLib.h", "IOKit/IORegistryEntry.h",
                           "IOKit/IODeviceTreeSupport.h", "libkern/c++/OSData.h"):
                (temp / header).parent.mkdir(parents=True, exist_ok=True)
                (temp / header).touch()
            exe = temp / ("pool.exe" if os.name == "nt" else "pool")
            for mode in (None, 0, 1):
                with self.subTest(adsp=mode):
                    flags = [] if mode is None else [f"-DNX729J_ADSP={mode}"]
                    subprocess.run([*cc, *flags, "-std=c++17", "-O2", "-UNDEBUG", "-Wall", "-Wextra",
                                    "-Werror", "-fno-exceptions", "-fno-rtti", "-nostdinc++",
                                    "-I", temp, "-I", ROOT / "package", ROOT / "tests/nx729j_gpu_pool.cpp",
                                    "-o", exe], check=True, cwd=temp, env=dict(os.environ, TMP=folder, TEMP=folder))
                    subprocess.run([exe], check=True, cwd=temp, timeout=10)
