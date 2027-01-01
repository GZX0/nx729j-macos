"""Host-only validation of the NX729J USB stage-1 table and grant checks."""
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
QMP = Path(os.environ.get("NX729J_DWC3", ROOT / "drivers/QcomDwc3/QcomDwc3.cpp")).with_name("QcomQmpUsb3.h")
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


class UsbDma(unittest.TestCase):
    @unittest.skipUnless(CXX, "requires a C++17 compiler")
    def test_host_arm64(self):
        zig = Path(CXX).stem == "zig"
        if not zig and "clang" not in Path(CXX).stem:
            self.skipTest("requires clang or zig for Apple ARM64 code generation")
        compiler = [CXX, "cc", "-target", "aarch64-macos"] if zig else [CXX, "-target", "arm64-apple-macos"]
        stubs = runpy.run_path(str(ROOT / "tests/test_nx729j_usb_port.py"))["START_HEADERS"]
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as tmp:
            folder = Path(tmp)
            if not QMP.exists():
                (folder / QMP.name).write_text(
                    "static const struct {unsigned offset,value;} kQmpUsb3Init[165]={};\n")
            for name, code in stubs.items():
                path = folder / name
                path.parent.mkdir(exist_ok=True)
                if name.endswith("/IOBufferMemoryDescriptor.h"):
                    code = code.replace("int prepare();", "int prepare(); int complete(); void release();")
                if name == "IOKit/IOLib.h":
                    code += "\nvoid IOSleep(unsigned); uint64_t mach_continuous_time();\n"
                if name == "pexpert/pexpert.h":
                    code += "\nbool PE_parse_boot_arg_str(const char *, char *, int);\n"
                if name == "sys/errno.h":
                    code = "#pragma once\n" + code + "\nenum { EAGAIN=35, EALREADY=37, ENOTSUP=45, EOVERFLOW=84 };\n"
                path.write_text(code, encoding="utf-8")
            source = folder / "host.cpp"
            source.write_text('''#include "NxHostDma.h"
#include "NxHub.h"
using namespace nx_usb::dma;
bool check(HostDma &s, void *owner, bool (*held)(void *), bool (*halted)(void *)) {
    if (!s.prepare(1,owner,held,halted) || !s.lockStream()) return false;
    const bool ok=s.stream().verifyMapped(s,s.reservation(),s.window(),s.config());
    s.unlockStream();
    return ok;
}
''', encoding="utf-8")
            obj = folder / "host.o"
            subprocess.run([*compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-Oz", "-fapple-kext",
                            "-fno-exceptions", "-fno-rtti", "-nostdinc++", "-ffreestanding",
                            "-DKERNEL=1", "-I", folder, "-I", ROOT / "package", "-c", source, "-o", obj],
                           cwd=folder, env=dict(os.environ, TMP=tmp, TEMP=tmp), check=True)
            self.assertEqual(obj.read_bytes()[:8], bytes.fromhex("cf fa ed fe 0c 00 00 01"))
            # Compile the production XNU entry point with its real hardware
            # types, not just a separate test instantiation of BoardHost.
            (folder / "libkern").mkdir()
            (folder / "libkern/libkern.h").write_text(
                "#pragma once\n#include <stddef.h>\nint snprintf(char *, size_t, const char *, ...);\n")
            subprocess.run([*compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-Oz", "-fapple-kext",
                            "-fno-exceptions", "-fno-rtti", "-nostdinc++", "-ffreestanding", "-DKERNEL=1",
                            "-I", folder, "-I", ROOT / "package", "-I", QMP.parent, "-c", ROOT / "package/NxHostStart.cpp",
                            "-o", obj], cwd=folder, env=dict(os.environ, TMP=tmp, TEMP=tmp), check=True)
            raw = obj.read_bytes()
            for marker in (b"_nx_host_submit\x00", b"_nx_host_text\x00", b"_nx_host_input\x00",
                           b"_nx_hid_watch_begin\x00", b"_nx_hid_watch_live\x00", b"_nx_hid_watch_end\x00",
                           b"_nx_usb_thermals\x00",
                           b"_nx_host_rearm\x00",
                           b"_nx_replug_submit\x00", b"_nx_replug_check_submit\x00",
                           b"_nx_replug_text\x00", b"_nx_hid_replug_arm\x00",
                           b"_nx_ss_read_submit\x00", b"_nx_ss_cold_read_submit\x00",
                           b"_nx_ss_cold_submit\x00", b"_nx_ss_cold_check_submit\x00", b"_nx_ss_cold_hid_submit\x00",
                           b"_nx_ss_input\x00", b"_nx_ss_submit\x00", b"_nx_ss_check_submit\x00",
                           b"_nx_hid_watch_report\x00", b"_nx_dpair_input\x00", b"_nx_dpair_submit\x00", b"_nx_dpair_check_submit\x00",
                           b"_nx_screen_hid_submit\x00", b"_nx_screen_check_submit\x00",
                           b"_nx_screen_hid_input\x00", b"_nx_screen_audit_submit\x00", b"_nx_screen_audit_input\x00",
                           b"_nx_host_audit_submit\x00", b"_nx_host_audit_text\x00", b"_nx_host_audit_input\x00",
                           b"_nx_port_evidence\x00", b"_sm8550_apps_smmu_lock\x00", b"nx_host\x00",
                           b"host=%s gen=%u step=%s"):
                self.assertIn(marker, raw, repr(marker))
            self.assertNotIn(b"__mod_init_func", raw)

    @unittest.skipUnless(CXX, "requires a C++17 compiler")
    def test_dedicated_dma(self):
        compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            env = dict(os.environ, TMP=folder, TEMP=folder)
            flags = ["-std=c++17", "-Wall", "-Wextra", "-Werror", "-UNDEBUG",
                     "-fno-exceptions", "-fno-rtti", "-nostdinc++", "-I", ROOT / "package"]
            header = Path(folder) / "header.cpp"
            header.write_text('#include "NxHub.h"\n', encoding="utf-8")
            subprocess.run([*compiler, *flags, "-ffreestanding", "-c", header, "-o", "header.o"],
                           cwd=folder, env=env, check=True)
            for name in ("dma", "stream", "hub", "replug"):
                with self.subTest(name=name):
                    exe = Path(folder) / (name + (".exe" if os.name == "nt" else ""))
                    subprocess.run([*compiler, *flags, ROOT / f"tests/nx729j_usb_{name}.cpp", "-o", exe],
                                   cwd=folder, env=env, check=True)
                    subprocess.run([exe], check=True, cwd=folder, timeout=15)


if __name__ == "__main__":
    unittest.main()
