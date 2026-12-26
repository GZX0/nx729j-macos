"""Run the inherited USB state checks on a bounded mock register set."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


class UsbHandoff(unittest.TestCase):
    @unittest.skipUnless(CXX, "requires a C++17 compiler")
    def test_read_only_snapshot(self):
        compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            source = (ROOT / "package/WifiProbe.cpp").read_text(encoding="utf-8")
            start = source.index("nx_usb::dma::Selection nxUsbSelection() {")
            end = source.index("\n}", source.index("void nxObserveUsb(bool wire) {", start)) + 2
            fields = "\n".join(line for line in source.splitlines()
                               if line.startswith('extern "C" { volatile int32_t nx_usb_'))
            early = source.index("static uint32_t nxEarlyScan;")
            hook = source[early:source.index("\n}", early) + 2]
            (Path(folder) / "UsbWorker.inc").write_text(fields + "\n" + hook + "\n" + source[start:end],
                                                       encoding="utf-8")
            exe = Path(folder) / ("handoff.exe" if os.name == "nt" else "handoff")
            subprocess.run([*compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-UNDEBUG",
                            "-fno-exceptions", "-fno-rtti", "-nostdinc++", "-I", folder, "-I", ROOT / "package",
                            ROOT / "tests/nx729j_usb_handoff.cpp", "-o", exe],
                           cwd=folder, env=dict(os.environ, TMP=folder, TEMP=folder), check=True)
            for scenario in range(18):
                with self.subTest(scenario=scenario):
                    subprocess.run([exe, str(scenario)], check=True, cwd=folder, timeout=10)


if __name__ == "__main__":
    unittest.main()
