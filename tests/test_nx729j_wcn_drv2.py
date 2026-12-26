"""Host-only verification of the A17 DRV2 read-only register survey."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import time
import unittest


ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


@unittest.skipUnless(CXX, "a C++17 compiler is required for the DRV2 observer test")
class WcnDrv2(unittest.TestCase):
    def test_read_only_observer(self):
        compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            exe = Path(folder) / ("drv2.exe" if os.name == "nt" else "drv2")
            subprocess.run([*compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                            "-fno-rtti", "-fno-exceptions", "-nostdinc++", "-I", ROOT / "package",
                            ROOT / "tests/nx729j_wcn_drv2.cpp", "-o", exe], check=True, cwd=folder,
                           env=dict(os.environ, TMP=folder, TEMP=folder))
            subprocess.run([exe], check=True, cwd=folder, timeout=10)
            if os.name == "nt":
                for attempt in range(10):
                    try:
                        exe.unlink()
                        break
                    except PermissionError:
                        if attempt == 9:
                            raise
                        time.sleep(0.1)
