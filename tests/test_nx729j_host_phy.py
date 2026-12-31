"""Exercise the NX729J warm DWC3 handoff on a register model."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


class HostPhy(unittest.TestCase):
    @unittest.skipUnless(CXX, "requires a C++17 compiler")
    def test_pd_handoff(self):
        cc = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
        flags = ["-std=c++17", "-Wall", "-Wextra", "-Werror", "-UNDEBUG",
                 "-fno-exceptions", "-fno-rtti", "-nostdinc++", "-I", ROOT / "package"]
        with tempfile.TemporaryDirectory(prefix="nx-host-phy-", dir=ROOT if os.name == "nt" else None) as work:
            env = dict(os.environ, TMP=work, TEMP=work, TMPDIR=work)
            exe = Path(work) / ("phy.exe" if os.name == "nt" else "phy")
            subprocess.run([*cc, *flags, ROOT / "tests/nx729j_host_phy.cpp", "-o", exe],
                           cwd=work, env=env, check=True)
            subprocess.run([exe], cwd=work, env=env, check=True, timeout=15)


if __name__ == "__main__":
    unittest.main()
