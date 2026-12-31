"""Exercise login, polling, revocation and teardown with the real node callbacks."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import time
import unittest

ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


class UsbWorker(unittest.TestCase):
    @unittest.skipUnless(CXX, "requires C++17")
    def test_sessions(self):
        compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            exe = Path(folder) / ("worker.exe" if os.name == "nt" else "worker")
            subprocess.run([*compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-UNDEBUG",
                            "-fno-exceptions", "-fno-rtti", "-nostdinc++", "-I", ROOT / "package",
                            ROOT / "tests/nx729j_usb_worker.cpp", "-o", exe],
                           cwd=folder, env=dict(os.environ, TMP=folder, TEMP=folder), check=True)
            for mode in ("login", "switch", "uid", "memory", "publish", "fault", "halted"):
                with self.subTest(mode=mode):
                    subprocess.run([exe, mode], check=True, cwd=folder, timeout=10)
            # Windows may keep the last executable mapped briefly after exit.
            # Only retry cleanup. Never retry or ignore a failed worker run.
            if os.name == "nt":
                for attempt in range(10):
                    try:
                        exe.unlink()
                        break
                    except PermissionError:
                        if attempt == 9:
                            raise
                        time.sleep(0.1)


if __name__ == "__main__":
    unittest.main()
