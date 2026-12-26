"""Exercise the opt-in SM8550 HS session against checked fake registers."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


class UsbSession(unittest.TestCase):
    @unittest.skipUnless(CXX, "requires a C++17 compiler")
    def test_session(self):
        compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            exe = Path(folder) / ("session.exe" if os.name == "nt" else "session")
            env = dict(os.environ, TMP=folder, TEMP=folder)
            flags = ["-std=c++17", "-Wall", "-Wextra", "-Werror", "-UNDEBUG",
                     "-fno-exceptions", "-fno-rtti", "-nostdinc++", "-I", ROOT / "package"]
            header = Path(folder) / "header.cpp"
            header.write_text(
                '#include "NxUsbSession.h"\n'
                'struct Adapter {\n'
                '    bool peripheralHeld(uint64_t);\n'
                '    bool hsPeripheralReady(uint64_t);\n'
                '    nx_usb::Vbus physicalVbus(uint64_t);\n'
                '    bool readPhysical(uint64_t, uint32_t &);\n'
                '    bool writeScratch(uint64_t, uint32_t);\n'
                '};\n'
                'template class nx_usb::HsSession<Adapter>;\n', encoding="utf-8")
            subprocess.run([*compiler, *flags, "-ffreestanding", "-c", header, "-o", "header.o"],
                           cwd=folder, env=env, check=True)
            subprocess.run([*compiler, *flags, ROOT / "tests/nx729j_usb_session.cpp", "-o", exe],
                           cwd=folder, env=env, check=True)
            subprocess.run([exe], check=True, cwd=folder, timeout=15)


if __name__ == "__main__":
    unittest.main()
