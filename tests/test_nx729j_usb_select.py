"""Run the read-only SM8550 USB stream selector on a checked register file."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


class UsbSelect(unittest.TestCase):
    @unittest.skipUnless(CXX, "requires a C++17 compiler")
    def test_selection(self):
        compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            exe = Path(folder) / ("select.exe" if os.name == "nt" else "select")
            env = dict(os.environ, TMP=folder, TEMP=folder)
            flags = ["-std=c++17", "-Wall", "-Wextra", "-Werror", "-UNDEBUG",
                     "-fno-exceptions", "-fno-rtti", "-nostdinc++", "-I", ROOT / "package"]
            header = Path(folder) / "header.cpp"
            header.write_text('#include "NxUsbSelect.h"\n'
                              'nx_usb::dma::Selection select_test(bool (*read)(uint32_t, uint32_t &)) {\n'
                              '    return nx_usb::dma::selectStream(read);\n}\n', encoding="utf-8")
            subprocess.run([*compiler, *flags, "-ffreestanding", "-c", header, "-o", "header.o"],
                           cwd=folder, env=env, check=True)
            subprocess.run([*compiler, *flags, ROOT / "tests/nx729j_usb_select.cpp", "-o", exe],
                           cwd=folder, env=env, check=True)
            subprocess.run([exe], check=True, cwd=folder, timeout=15)


if __name__ == "__main__":
    unittest.main()
