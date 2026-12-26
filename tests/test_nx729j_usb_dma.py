"""Host-only validation of the NX729J USB stage-1 table and grant checks."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


class UsbDma(unittest.TestCase):
    @unittest.skipUnless(CXX, "requires a C++17 compiler")
    def test_dedicated_dma(self):
        compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            exe = Path(folder) / ("dma.exe" if os.name == "nt" else "dma")
            env = dict(os.environ, TMP=folder, TEMP=folder)
            flags = ["-std=c++17", "-Wall", "-Wextra", "-Werror", "-UNDEBUG",
                     "-fno-exceptions", "-fno-rtti", "-nostdinc++", "-I", ROOT / "package"]
            header = Path(folder) / "header.cpp"
            header.write_text('#include "NxUsbDma.h"\n', encoding="utf-8")
            subprocess.run([*compiler, *flags, "-ffreestanding", "-c", header, "-o", "header.o"],
                           cwd=folder, env=env, check=True)
            subprocess.run([*compiler, *flags, ROOT / "tests/nx729j_usb_dma.cpp", "-o", exe],
                           cwd=folder, env=env, check=True)
            subprocess.run([exe], check=True, cwd=folder, timeout=15)
            memory = (ROOT / "tests/nx729j_usb_dma.cpp").read_text(encoding="utf-8")
            memory = memory[:memory.index("static void reject(")]
            (Path(folder) / "UsbMemory.inc").write_text(memory, encoding="utf-8")
            stream = Path(folder) / ("stream.exe" if os.name == "nt" else "stream")
            subprocess.run([*compiler, *flags, "-I", folder, ROOT / "tests/nx729j_usb_stream.cpp",
                            "-o", stream], check=True, cwd=folder, env=env)
            subprocess.run([stream], check=True, cwd=folder, timeout=15)


if __name__ == "__main__":
    unittest.main()
