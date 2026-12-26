"""Check the local-only macOS relay without opening a real port."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "scripts/nx729j-acm-relay.c"
CC = os.environ.get("CC") or shutil.which("zig") or shutil.which("cc")


@unittest.skipUnless(CC, "requires a C11 compiler")
class Relay(unittest.TestCase):
    def test_duplex(self):
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            path = Path(folder)
            body = SOURCE.read_text(encoding="ascii")
            core = body[body.index("struct stream"):body.index("static int session")]
            (path / "Relay.inc").write_text(core, encoding="ascii")
            flags = ["-std=c11", "-Wall", "-Wextra", "-Werror"]
            zig = Path(CC).stem == "zig"
            compiler = [CC, "cc"] if zig else [CC]
            exe = path / ("r.exe" if os.name == "nt" else "r")
            subprocess.run([*compiler, *flags, "-I", path, ROOT / "tests/nx729j_acm_relay.c", "-o", exe],
                           cwd=path, check=True)
            subprocess.run([exe], timeout=10, check=True)
            if zig:
                subprocess.run([*compiler, *flags, "-target", "aarch64-macos", "-c", SOURCE, "-o", "relay.o"],
                               cwd=path, check=True)
