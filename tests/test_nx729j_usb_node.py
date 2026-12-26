"""Run the production character-device callbacks with a mocked XNU ABI."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


class UsbNode(unittest.TestCase):
    @unittest.skipUnless(CXX, "requires a C++17 compiler")
    def test_device_callbacks(self):
        compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            exe = Path(folder) / ("node.exe" if os.name == "nt" else "node")
            subprocess.run([*compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-UNDEBUG",
                            "-fno-exceptions", "-fno-rtti", "-nostdinc++", "-I", ROOT / "package",
                            ROOT / "tests/nx729j_usb_node.cpp", "-o", exe],
                           cwd=folder, env=dict(os.environ, TMP=folder, TEMP=folder), check=True)
            for args in ([], ["disable-in-open"]):
                with self.subTest(args=args):
                    subprocess.run([exe, *args], check=True, cwd=folder, timeout=10)


if __name__ == "__main__":
    unittest.main()
