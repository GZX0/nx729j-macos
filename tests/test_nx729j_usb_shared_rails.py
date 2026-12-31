"""Exercise the read-only eUSB2 parent and child supply observer."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


class UsbSharedRails(unittest.TestCase):
    @unittest.skipUnless(CXX, "requires a C++17 compiler")
    def test_observer(self):
        compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
        flags = ["-std=c++17", "-Wall", "-Wextra", "-Werror", "-UNDEBUG", "-O2",
                 "-fno-exceptions", "-fno-rtti", "-nostdinc++", "-I", ROOT / "package"]
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            opts = dict(check=True, cwd=folder, env=dict(os.environ, TMP=folder, TEMP=folder))
            exe = Path(folder) / ("rails.exe" if os.name == "nt" else "rails")
            subprocess.run([*compiler, *flags, "-ffreestanding", "-x", "c++", "-c", "-", "-o", "rails.o"],
                           input=b'#include "NxUsbSharedRails.h"\n', **opts)
            subprocess.run([*compiler, *flags, ROOT / "tests/nx729j_usb_shared_rails.cpp", "-o", exe], **opts)
            subprocess.run([exe], timeout=15, **opts)


if __name__ == "__main__":
    unittest.main()
