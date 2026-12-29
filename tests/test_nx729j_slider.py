"""Compile the NX729J brightness work-loop and request handler with a fake panel."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class NativeSlider(unittest.TestCase):
    def test_service(self):
        tool = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("zig")
        if not tool:
            self.skipTest("C++17 compiler needed")
        src = (ROOT / "package/AppleARMBacklight.cpp").read_text(encoding="utf-8")
        backend = src[src.index("    nx_slider::Mailbox"):src.index("    static void nxFired(")]
        handler = src.split("    IOReturn setProperties(OSObject *properties) override {")[1].split(
            "#ifdef NX729J_PANEL")[1].split("#else")[0]
        self.assertIn("kIOTimerEventSourceOptionsPriorityWorkLoop", src)
        self.assertNotIn("gSe[", backend + handler)
        self.assertNotIn("setLevel(", backend + handler)
        diagnostic = (ROOT / "package/NxPanel.h").read_text(encoding="utf-8")
        diagnostic = diagnostic[diagnostic.index("    const char *const gates[]="):
                                diagnostic.index("\n}\n\nstatic int nxPanelApply")]
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as tmp:
            path = Path(tmp)
            (path / "Slider.inc").write_text(backend + "\nint setProperties() {\n" + handler + "\n}")
            (path / "Diagnostic.inc").write_text(diagnostic)
            compiler = [tool, "cc"] if Path(tool).stem == "zig" else [tool]
            exe = path / ("test.exe" if os.name == "nt" else "test")
            subprocess.run([*compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                            "-UNDEBUG", "-fno-exceptions", "-fno-rtti", "-nostdinc++",
                            "-I", path, "-I", ROOT / "package", ROOT / "tests/nx729j_slider.cpp",
                            "-o", exe], check=True, cwd=tmp, env=dict(os.environ, TMP=tmp, TEMP=tmp))
            subprocess.run([exe], cwd=tmp, check=True, timeout=10)
