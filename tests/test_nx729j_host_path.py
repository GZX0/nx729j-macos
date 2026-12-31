"""Compile the standalone USB path diagnostic and run the synthetic role matrix."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


class HostPath(unittest.TestCase):
    @unittest.skipUnless(CXX, "requires a C++17 compiler")
    def test_data_path(self):
        compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
        flags = ["-std=c++17", "-Wall", "-Wextra", "-Werror", "-UNDEBUG",
                 "-fno-exceptions", "-fno-rtti", "-nostdinc++", "-I", ROOT / "package"]
        # Keep Zig's Windows output on the workspace volume.
        with tempfile.TemporaryDirectory(prefix="nx-host-path-", dir=ROOT if os.name == "nt" else None) as work:
            folder = Path(work)
            env = dict(os.environ, TMP=work, TEMP=work, TMPDIR=work)
            header = folder / "include.cpp"
            header.write_text('#include "NxHostPath.h"\n', encoding="utf-8")
            exe = folder / ("path.exe" if os.name == "nt" else "path")
            subprocess.run([*compiler, *flags, "-ffreestanding", "-c", header, "-o", "include.o"],
                           cwd=folder, env=env, check=True)
            subprocess.run([*compiler, *flags, ROOT / "tests/nx729j_host_path.cpp", "-o", exe],
                           cwd=folder, env=env, check=True)
            subprocess.run([exe], cwd=folder, env=env, check=True, timeout=15)


if __name__ == "__main__":
    unittest.main()
