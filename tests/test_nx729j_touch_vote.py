"""Run the TCS2 cleanup observer against the existing RPMh encoder."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import time
import unittest


ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


@unittest.skipUnless(CXX, "a C++17 compiler is required for the touch vote test")
class TouchVote(unittest.TestCase):
    def test_host_backend(self):
        compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            env = dict(os.environ, TMP=folder, TEMP=folder)
            rpmh = Path(folder) / "QcomRpmh.o"
            exe = Path(folder) / ("vote.exe" if os.name == "nt" else "vote")
            flags = ["-Wall", "-Wextra", "-Werror"]
            subprocess.run([*compiler, "-x", "c", "-std=c11", *flags, "-c",
                            ROOT / "package/QcomRpmh.c", "-o", rpmh], check=True, cwd=folder, env=env)
            subprocess.run([*compiler, "-std=c++17", *flags, "-fno-rtti", "-fno-exceptions",
                            "-nostdinc++", "-I", ROOT / "package", ROOT / "tests/nx729j_touch_vote.cpp",
                            rpmh, "-o", exe], check=True, cwd=folder, env=env)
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
