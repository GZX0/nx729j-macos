"""Exercise the USB boot report adapter with the existing IOHID stand-ins."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


class UsbHid(unittest.TestCase):
    @unittest.skipUnless(CXX, "a C++17 compiler is required")
    def test_boot_input_and_lifetime(self):
        compiler = [CXX, "c++"] if Path(CXX).stem == "zig" else [CXX]
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            out = Path(folder) / ("usb-hid.exe" if os.name == "nt" else "usb-hid")
            subprocess.run([*compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-UNDEBUG",
                            "-I", ROOT / "package/tests/keyboard-hid",
                            ROOT / "tests/nx729j_usb_hid.cpp", "-o", out],
                           check=True, cwd=folder, env=dict(os.environ, TMP=folder, TEMP=folder))
            subprocess.run([out], check=True, cwd=folder, timeout=15)

    @unittest.skipUnless(CXX, "a C++17 compiler is required")
    def test_deferred_registration_with_touch_and_keys(self):
        # Build the real combined unit with the registration guard enabled.
        # The original stand-in has no retain() because its IOHIDResource
        # lives on the stack. Count the boot-long reference without owning it.
        compiler = [CXX, "c++"] if Path(CXX).stem == "zig" else [CXX]
        mock = ROOT / "package/tests/keyboard-hid"
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            base = Path(folder)
            # The XNU build includes sys/errno.h. The host test runs
            # with KERNEL defined even on SDKs with only errno.h.
            (base / "sys").mkdir()
            (base / "sys/errno.h").write_text("#pragma once\n#include <errno.h>\n", encoding="ascii")
            text = (mock / "MockHid.h").read_text(encoding="ascii")
            self.assertEqual(text.count("    bool terminated = false;"), 1)
            (base / "MockHid.h").write_text(text.replace("    bool terminated = false;",
                "    bool terminated = false; unsigned holds = 0;\n"
                "    void retain() { if (++holds != 1) std::abort(); }"), encoding="ascii")
            for name in ("IOKit/IOTimerEventSource.h", "IOKit/IOService.h", "IOKit/IODeviceTreeSupport.h",
                         "IOKit/IONotifier.h", "IOKit/IOLib.h", "libkern/c++/OSData.h",
                         "libkern/c++/OSDictionary.h", "libkern/c++/OSMetaClass.h", "mach/kmod.h",
                         "pexpert/pexpert.h"):
                header = base / name
                header.parent.mkdir(exist_ok=True, parents=True)
                header.touch()
            out = base / ("touch-usb.exe" if os.name == "nt" else "touch-usb")
            subprocess.run([*compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-UNDEBUG",
                            "-DKERNEL=1", "-include", "cstdlib", "-I", base, "-I", mock,
                            ROOT / "tests/nx729j_mouse_host.cpp", "-o", out],
                           check=True, cwd=base, env=dict(os.environ, TMP=folder, TEMP=folder))
            for mode in ("mouse", "screen", "pan", "keys", "keys-fail"):
                with self.subTest(mode=mode):
                    subprocess.run([out, mode], check=True, cwd=base, timeout=15)

            # Link the session consumer separately from the actual IOHID
            # adapter. This also verifies all five cross-unit C entry points.
            session = base / ("usb-session.exe" if os.name == "nt" else "usb-session")
            subprocess.run([*compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-UNDEBUG",
                            "-DKERNEL=1", "-DNX_USB_HID_PROVIDER=1", "-include", "cstdlib",
                            "-I", base, "-I", mock, "-I", ROOT / "package",
                            ROOT / "tests/nx729j_usb_hid.cpp",
                            ROOT / "tests/nx729j_usb_hid_session.cpp", "-o", session],
                           check=True, cwd=base, env=dict(os.environ, TMP=folder, TEMP=folder))
            subprocess.run([session], check=True, cwd=base, timeout=15)
