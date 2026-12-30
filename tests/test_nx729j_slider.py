"""Compile the NX729J brightness work-loop and request handler with a fake panel."""
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import tempfile
import tomllib
from types import SimpleNamespace
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]


class NativeSlider(unittest.TestCase):
    def test_service(self):
        tool = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("zig")
        if not tool:
            self.skipTest("C++17 compiler needed")
        src = (ROOT / "package/AppleARMBacklight.cpp").read_text(encoding="utf-8")
        backend = src[src.index("    nx_slider::Mailbox"):src.index("    static void nxFired(")]
        handler = src.split("    IOReturn setProperties(OSObject *properties) override {")[1].split(
            "#ifdef NX729J_PANEL")[1].split("#else")[0]
        self.assertIn("kIOTimerEventSourceOptionsPriorityWorkLoop", src)
        self.assertNotIn("gSe[", backend + handler)
        self.assertNotIn("setLevel(", backend + handler)
        header = (ROOT / "package/NxPanel.h").read_text(encoding="utf-8")
        diagnostic = header[header.index("    const char *const gates[]="):
                            header.index("\n}\n\nstatic int nxPanelApply")]
        # Exercise the production admission logic with both shipped menu
        # variants and the actual macOS defaults. No kernel, MMIO or device.
        def function(decl):
            start = header.index(decl)
            return header[start:header.index("\n}", start) + 2]

        policy = (ROOT / "package/BootWatchdogPolicy.c").read_text(encoding="utf-8")
        begin = policy.index("char PE_builtin_boot_args[]")
        builtin = policy[begin:policy.index(";\n", begin) + 1]
        # Menu construction needs no EFI codec. Keep the standalone
        # display test runnable without the firmware repacking dependency.
        with patch.dict("sys.modules", uefi_firmware=SimpleNamespace(efi_compressor=None)):
            fixture = runpy.run_path(str(ROOT / "tests/test_nx729j_wifi_image.py"))
        pack = fixture["pack"]
        r5 = pack["edit_menu"](fixture["r5_source_menu"](), revision=5)
        menus = []
        for online in (False, True):
            menu = pack["simple_r5_menu"](r5, online=online, keystore=True,
                                         two_finger_scroll=True, control_center=True)
            args = tomllib.loads(menu.decode("ascii"))["entry"][0]["args"]
            self.assertIn("nx-bl=1", args.split())
            self.assertEqual("nx-co=1" in args.split(), online)
            menus.append(f'R"nx({args})nx"')
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as tmp:
            path = Path(tmp)
            (path / "Slider.inc").write_text(backend + "\nint setProperties() {\n" + handler + "\n}")
            (path / "Diagnostic.inc").write_text(diagnostic)
            (path / "Profiles.inc").write_text(
                f"#define XNU_TARGET_OS_OSX 1\n{builtin}\n#undef XNU_TARGET_OS_OSX\n"
                f"static const char *const menus[] = {{{', '.join(menus)}}};\n", encoding="ascii")
            (path / "Selection.inc").write_text(
                'namespace nx_panel {\n' + function("static bool sliderSelected()") + "\n" +
                function("static bool profile()") + '\n}\n' +
                function('extern "C" bool nx_panel_slider_selected()'), encoding="utf-8")
            compiler = [tool, "cc"] if Path(tool).stem == "zig" else [tool]
            exe = path / ("test.exe" if os.name == "nt" else "test")
            subprocess.run([*compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                            "-UNDEBUG", "-fno-exceptions", "-fno-rtti", "-nostdinc++",
                            "-I", path, "-I", ROOT / "package", ROOT / "tests/nx729j_slider.cpp",
                            "-o", exe], check=True, cwd=tmp, env=dict(os.environ, TMP=tmp, TEMP=tmp))
            subprocess.run([exe], cwd=tmp, check=True, timeout=10)
            self.assertTrue(b"NX729J-DSI-online-v1\0" in exe.read_bytes(), "missing DSI online marker")
