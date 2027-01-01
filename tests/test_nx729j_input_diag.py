"""Exercise the kern.nxinput registration and handler without an XNU SDK."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
CC = os.environ.get("CC") or os.environ.get("CXX") or shutil.which("clang") or shutil.which("gcc") or shutil.which("zig")


@unittest.skipUnless(CC, "a C11 compiler is required for input diagnostics")
class InputDiag(unittest.TestCase):
    def test_scroll_controls(self):
        source = (ROOT / "package/BootDiagExport.c").read_text(encoding="utf-8")
        self.assertEqual(source.count('#include "NxScrollControls.h"'), 1)
        control = (ROOT / "package/NxScrollControls.h").read_text(encoding="utf-8")
        start = control.index("static int nx_scroll_control SYSCTL_HANDLER_ARGS")
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            # Weak-imported C++ accessors are replaceable pointers on the host.
            (Path(folder) / "ScrollControls.inc").write_text(control[start:], encoding="utf-8")
            compiler = [CC, "cc"] if Path(CC).stem == "zig" else [CC]
            exe = Path(folder) / ("scroll.exe" if os.name == "nt" else "scroll")
            subprocess.run([*compiler, "-x", "c", "-std=c11", "-O2", "-UNDEBUG", "-Wall", "-Wextra",
                            "-Werror", "-Wformat=2", "-Wno-unknown-pragmas", "-Wno-unused-parameter",
                            "-I", folder, ROOT / "tests/nx729j_scroll_controls.c", "-o", exe],
                           check=True, cwd=folder, env=dict(os.environ, TMP=folder, TEMP=folder))
            subprocess.run([exe], check=True, cwd=folder, timeout=10)

    def test_read_only_numeric_status(self):
        source = (ROOT / "package/BootDiagExport.c").read_text(encoding="utf-8")
        start = source.index("static int nx_input_status SYSCTL_HANDLER_ARGS")
        end = source.index("\n#endif", start)
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            (Path(folder) / "InputDiag.inc").write_text(source[start:end] + "\n", encoding="utf-8")
            compiler = [CC, "cc"] if Path(CC).stem == "zig" else [CC]
            exe = Path(folder) / ("input.exe" if os.name == "nt" else "input")
            subprocess.run([*compiler, "-x", "c", "-std=c11", "-O2", "-UNDEBUG", "-Wall", "-Wextra",
                            "-Werror", "-Wformat=2", "-Wno-unknown-pragmas", "-Wno-unused-parameter",
                            "-I", folder, ROOT / "tests/test_nx729j_input_diag_host.c", "-o", exe],
                           check=True, cwd=folder, env=dict(os.environ, TMP=folder, TEMP=folder))
            subprocess.run([exe], check=True, cwd=folder, timeout=10)
