"""Verify the staging tool and the byte-for-byte marker reader together."""
from pathlib import Path
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
TOOL = ROOT / "scripts/nx729j-marker.py"
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


class MediaCheck(unittest.TestCase):
    def test_tool(self):
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as tmp:
            args = [sys.executable, "-B", TOOL, tmp]
            def call(*options):
                return subprocess.run([*args, *options], capture_output=True, timeout=20)
            self.assertEqual(call().stdout.strip(), b"NX729J.BIN  bytes=65536  crc32=d4b4e0cc")
            self.assertEqual(call("--check").returncode, 0)
            marker = Path(tmp) / "NX729J.BIN"
            marker.write_bytes(b"x" * 65536)
            self.assertNotEqual(call("--check").returncode, 0)
            self.assertNotEqual(call().returncode, 0)
            self.assertEqual(marker.read_bytes(), b"x" * 65536)

    @unittest.skipUnless(CXX, "C++17 compiler")
    def test_marker(self):
        compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
        flags = ["-std=c++17", "-Wall", "-Wextra", "-Werror", "-UNDEBUG", "-fno-exceptions",
                 "-fno-rtti", "-nostdinc++", "-I", ROOT / "package"]
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as tmp:
            folder = Path(tmp)
            marker = folder / "NX729J.BIN"
            exe = folder / ("check.exe" if os.name == "nt" else "check")
            subprocess.run([sys.executable, "-B", TOOL, tmp], check=True, timeout=20)
            subprocess.run([*compiler, *flags, ROOT / "tests/nx729j_media_check.cpp", "-o", exe],
                           cwd=folder, env=dict(os.environ, TMP=tmp, TEMP=tmp), check=True, timeout=100)
            subprocess.run([exe, marker], cwd=folder, check=True, timeout=30)
            subprocess.run([*compiler, *flags, ROOT / "tests/nx729j_bulk_only.cpp", "-o", exe],
                           cwd=folder, env=dict(os.environ, TMP=tmp, TEMP=tmp), check=True, timeout=100)
            subprocess.run([exe], cwd=folder, check=True, timeout=30)


if __name__ == "__main__":
    unittest.main()
