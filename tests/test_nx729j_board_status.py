"""Exercise the actual kern.rm8 handler and registration without an XNU SDK."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
CC = os.environ.get("CC") or os.environ.get("CXX") or shutil.which("clang") or shutil.which("gcc") or shutil.which("zig")


@unittest.skipUnless(CC, "a C11 compiler is required for board status tests")
class BoardStatus(unittest.TestCase):
    def test_read_only_numeric_status(self):
        source = (ROOT / "package/BootDiagExport.c").read_text(encoding="utf-8")
        start = source.index("static int nx_board_status SYSCTL_HANDLER_ARGS")
        end = source.index("\n#endif", start)
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            (Path(folder) / "BoardStatus.inc").write_text(source[start:end] + "\n", encoding="utf-8")
            compiler = [CC, "cc"] if Path(CC).stem == "zig" else [CC]
            exe = Path(folder) / ("status.exe" if os.name == "nt" else "status")
            subprocess.run([*compiler, "-x", "c", "-std=c11", "-O2", "-UNDEBUG", "-Wall", "-Wextra",
                            "-Werror", "-Wformat=2", "-Wno-unknown-pragmas", "-Wno-unused-parameter",
                            "-I", folder, ROOT / "tests/nx729j_board_status_host.c", "-o", exe],
                           check=True, cwd=folder, env=dict(os.environ, TMP=folder, TEMP=folder))
            subprocess.run([exe], check=True, cwd=folder, timeout=10)
