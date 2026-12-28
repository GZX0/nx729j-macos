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
            usb = (ROOT / "package/NxUsbStart.cpp").read_text(encoding="utf-8")
            bus = (ROOT / "package/NxUsbBus.h").read_text(encoding="utf-8")

            def function(text, signature):
                # Top-level functions here close in column zero, except for
                # the one-line C++ wrapper exported to NxUsbStart.cpp.
                start = text.index(signature)
                line = text[start:text.index("\n", start)]
                if line.rstrip().endswith("}"):
                    return line
                return text[start:text.index("\n}", start) + 2]

            fields = "\n".join(line for line in source.splitlines()
                               if line.startswith('extern "C" { volatile int32_t nx_usb_'))
            early = source.index('#if defined(NX729J_ACM)\nextern "C" void nx729j_begin_acm')
            hook = 'extern "C" void nx729j_scan_usb_smmu(uintptr_t base) {'
            parts = [fields, source[early:source.index(hook, early)], function(source, hook),
                     "namespace {", function(source, "nx_usb::dma::Selection nxUsbSelection() {"),
                     function(source, "void nxObserveUsbImpl(bool wire) {"), "}",
                     function(source, "void nxObserveUsb(bool wire) {"),
                     "namespace nx_usb {",
                     function(bus, "template<class Parse>\nbool usbPreflightProfile(Parse read) {"), "}",
                     function(usb, 'extern "C" void nx729j_usb_readonly_preflight(void) {')]
            (Path(folder) / "UsbWorker.inc").write_text("\n".join(parts), encoding="utf-8")
            exe = Path(folder) / ("handoff.exe" if os.name == "nt" else "handoff")
            subprocess.run([*compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-UNDEBUG", "-DNX729J_ACM=1",
                            "-fno-exceptions", "-fno-rtti", "-nostdinc++", "-I", folder, "-I", ROOT / "package",
                            ROOT / "tests/nx729j_usb_handoff.cpp", "-o", exe],
                           cwd=folder, env=dict(os.environ, TMP=folder, TEMP=folder), check=True)
            for scenario in range(22):
                with self.subTest(scenario=scenario):
                    subprocess.run([exe, str(scenario)], check=True, cwd=folder, timeout=10)


if __name__ == "__main__":
    unittest.main()
