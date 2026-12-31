"""Host simulation for powered monitors. No hardware or external data required."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


class DisplayUsbEvidence(unittest.TestCase):
    @unittest.skipUnless(CXX, "requires a C++17 compiler")
    def test_powered_monitor(self):
        compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
        flags = ["-std=c++17", "-Wall", "-Wextra", "-Werror", "-UNDEBUG",
                 "-fno-exceptions", "-fno-rtti", "-nostdinc++", "-I", ROOT / "package"]
        with tempfile.TemporaryDirectory(prefix="nx-dp-usb-", dir=ROOT if os.name == "nt" else None) as tmp:
            env = dict(os.environ, TMP=tmp, TEMP=tmp, TMPDIR=tmp)
            exe = Path(tmp) / ("monitor.exe" if os.name == "nt" else "monitor")
            subprocess.run([*compiler, *flags, "-ffreestanding", "-x", "c++", "-c", "-", "-o", "include.o"],
                           input=b'#include "NxDpUsbEvidence.h"\n', cwd=tmp, env=env, check=True)
            subprocess.run([*compiler, *flags, ROOT / "tests/nx729j_dp_usb_evidence.cpp", "-o", exe],
                           cwd=tmp, env=env, check=True)
            subprocess.run([exe], cwd=tmp, env=env, check=True, timeout=15)

    @unittest.skipUnless(CXX, "requires a C++17 compiler")
    def test_darwin_report_only(self):
        zig = Path(CXX).stem == "zig"
        if not zig and "clang" not in Path(CXX).stem:
            self.skipTest("requires arm64 Darwin code generation")
        compiler = [CXX, "cc", "-target", "aarch64-macos"] if zig else [CXX, "-target", "arm64-apple-macos"]
        source = b"""
#include "NxDpUsbEvidence.h"
extern "C" void observe_display(const nx_host_path::Evidence *a, const nx_port_live::Status *cc,
                                const nx_host_path::Evidence *b, uint64_t now, nx_dp_usb::Report *out) {
    *out=nx_dp_usb::inspect(*a,*cc,*b,now);
}
extern "C" int describe_display(const nx_dp_usb::Report *report, char *text, unsigned room,
                                 int (*print)(char *,size_t,const char *,...)) {
    return report->format(text,room,print);
}
"""
        with tempfile.TemporaryDirectory(prefix="nx-dp-arm-", dir=ROOT if os.name == "nt" else None) as tmp:
            env = dict(os.environ, TMP=tmp, TEMP=tmp, TMPDIR=tmp)
            obj = Path(tmp) / "observe.o"
            subprocess.run([*compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-Oz",
                            "-fapple-kext", "-fno-exceptions", "-fno-rtti", "-ffreestanding", "-DKERNEL=1",
                            "-nostdinc++", "-I", ROOT / "package", "-x", "c++", "-c", "-", "-o", obj],
                           input=source, cwd=tmp, env=env, check=True, timeout=90)
            binary = obj.read_bytes()
            self.assertEqual(binary[:8], bytes.fromhex("cf fa ed fe 0c 00 00 01"))
            self.assertIn(b"_observe_display\0", binary)
            self.assertIn(b" dp_sig=%s dp_pin=%s dp_dpair=%s dp_ss=%s\0", binary)
            for marker in (b"__mod_init_func", b"_nx_host_submit", b"_nx_hid_submit", b"_nx_ucsi_submit",
                           b"_br_write", b"_br_read", b"_ml_io_map", b"_IOMapPages"):
                self.assertNotIn(marker, binary, repr(marker))


if __name__ == "__main__":
    unittest.main()
