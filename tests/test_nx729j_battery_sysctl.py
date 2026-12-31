"""Compile the NX729J battery sysctls with host substitutes for XNU services."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
CC = os.environ.get("CC") or os.environ.get("CXX") or shutil.which("clang") or shutil.which("gcc") or shutil.which("zig")


@unittest.skipUnless(CC, "a C11 compiler is required for battery sysctls")
class BatterySysctl(unittest.TestCase):
    def test_manual_start_and_previous_boot(self):
        source = (ROOT / "package/BootDiagExport.c").read_text(encoding="utf-8")
        auth = source.index("static int unixnu_require_root(")
        start = source.index("static int nx_battery_start SYSCTL_HANDLER_ARGS")
        self.assertIn("extern int nx_ipcc_claim(int) __attribute__((weak_import));", source[auth:start])
        self.assertIn("extern int nx_pdc_parent(int) __attribute__((weak_import));", source[auth:start])
        self.assertIn("extern int nx_pdc_pin(int) __attribute__((weak_import));", source[auth:start])
        self.assertIn("extern int nx_pdc_spi(int) __attribute__((weak_import));", source[auth:start])
        for stage, action in (("enable", "nx_pdc_enable"), ("adsp", "nx_adsp_start"),
                              ("glink", "nx_glink_start"), ("ucsi", "nx_ucsi_start")):
            self.assertIn(f"extern int {action}(int) __attribute__((weak_import));", source[auth:start])
            # Match the fixed stage-to-driver mapping used by the kernel link audit.
            wrapper = source.index(f"static int nx_{stage}_action SYSCTL_HANDLER_ARGS", start)
            body = source[wrapper:source.index("\n}", wrapper)]
            self.assertIn(f"return nx_irq_trial(oidp, req, {action}, 4);", body)
        # Keep the real authorization checks and registrations. Weak imports
        # are optional function pointers in the harness, including on Windows.
        fragment = (source[auth:source.index("\n}", auth) + 2] + "\n"
                    + source[start:source.index("\n#endif", start)] + "\n")
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            (Path(folder) / "BatterySysctl.inc").write_text(fragment, encoding="utf-8")
            compiler = [CC, "cc"] if Path(CC).stem == "zig" else [CC]
            exe = Path(folder) / ("battery.exe" if os.name == "nt" else "battery")
            subprocess.run([*compiler, "-x", "c", "-std=c11", "-O2", "-UNDEBUG", "-Wall", "-Wextra",
                            "-Werror", "-Wno-unknown-pragmas", "-Wno-unused-parameter",
                            "-I", folder, ROOT / "tests/nx729j_battery_sysctl.c", "-o", exe],
                           check=True, cwd=folder, env=dict(os.environ, TMP=folder, TEMP=folder))
            subprocess.run([exe], check=True, cwd=folder, timeout=10)
