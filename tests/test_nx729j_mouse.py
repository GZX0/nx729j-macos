"""Compile and exercise the macOS NX729J HID producer against the host IOHID stubs."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("c++") or shutil.which("zig")


@unittest.skipUnless(CXX, "a C++17 compiler is required to exercise the relative mouse")
class TouchMouse(unittest.TestCase):
    def test_reports_and_lifetime(self):
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            base = Path(folder)
            # The host fixture supplies these classes and functions in the test TU.
            for name in ("IOKit/IOTimerEventSource.h", "IOKit/IOService.h", "libkern/c++/OSMetaClass.h",
                         "mach/kmod.h", "pexpert/pexpert.h"):
                stub = base / name
                stub.parent.mkdir(exist_ok=True, parents=True)
                stub.touch()
            compiler = [CXX, "c++"] if Path(CXX).stem == "zig" else [CXX]
            exe = base / ("mouse.exe" if os.name == "nt" else "mouse")
            subprocess.run([*compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                            "-I", base, "-I", ROOT / "package/tests/keyboard-hid",
                            ROOT / "tests/nx729j_mouse_host.cpp", "-o", exe], check=True, cwd=base,
                           env=dict(os.environ, TMP=folder, TEMP=folder))
            subprocess.run([exe], check=True, cwd=base)
