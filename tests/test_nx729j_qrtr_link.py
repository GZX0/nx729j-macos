"""Host regression for IPCRTR packets arriving before GLINK's state(up)."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
CC = os.environ.get("CC") or os.environ.get("CXX") or shutil.which("clang") or shutil.which("gcc") or shutil.which("zig")


@unittest.skipUnless(CC, "requires a C11 compiler")
class QrtrLink(unittest.TestCase):
    def test_link_callbacks(self):
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            compiler = [CC, "cc"] if Path(CC).stem == "zig" else [CC]
            options = dict(check=True, cwd=folder, env=dict(os.environ, TMP=folder, TEMP=folder))
            # Real optional clients are absent on the host. Supply local stubs
            # and suppress the corresponding always-true address diagnostic.
            flags = [*compiler, "-x", "c", "-std=c11", "-O2", "-UNDEBUG", "-Wall", "-Wextra", "-Werror",
                     "-Dweak_import=unused", "-Wno-address", "-I", ROOT / "package"]
            for board in (0, 1):
                with self.subTest(nx729j=board):
                    exe = Path(folder) / (f"qrtr{board}" + (".exe" if os.name == "nt" else ""))
                    subprocess.run([*flags, f"-DNX729J_ADSP={board}", ROOT / "package/ShengQrtr.c",
                                    ROOT / "package/QcomQrtr.c", ROOT / "tests/nx729j_qrtr_link.c",
                                    "-o", exe], **options)
                    subprocess.run([exe], timeout=10, **options)


if __name__ == "__main__":
    unittest.main()
