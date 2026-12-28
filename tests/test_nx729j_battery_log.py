"""Exercise the real UFS slot composer, group filter, previous copy and numeric export."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
CC = os.environ.get("CC") or shutil.which("clang") or shutil.which("gcc") or shutil.which("zig")


@unittest.skipUnless(CC, "a C11 compiler is required for the previous battery log test")
class BatteryLog(unittest.TestCase):
    def test_previous_slots(self):
        source = (ROOT / "package/BootLog.c").read_text(encoding="utf-8")

        def part(first, last):
            i = source.index(first)
            return source[i:source.index(last, i)]

        # Stop compose before the AArch64 registers and unrelated diagnostics.
        pieces = [
            part("enum {LogBlock =", "// Writer state"),
            part("static size_t put(", "// The kernel's sampling profile"),
            part("static uint32_t log_gpu_on,", "// diag=1 (the writer"),
            part("static size_t compose(", "  {\n    uint64_t frequency") + "  return at;\n}\n",
            part("enum {LogGpu,", "// diag=1: the kernel messages"),
            part("// The previous run's log (kern.unixnu_prev_log", "static uint64_t prev_first_lba;"),
        ]
        inline = "\n".join(pieces).replace('__attribute__((section("__DATA_CONST,__const")))', "")
        inline = inline.replace("__attribute__((weak_import))", "")
        self.assertIn('PE_parse_boot_argn("log", &mode, sizeof mode) || mode != 1) return;\n  log_groups_read();', source)
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            (Path(folder) / "BatteryLog.inc").write_text(inline, encoding="utf-8")
            compiler = [CC, "cc"] if Path(CC).stem == "zig" else [CC]
            exe = Path(folder) / ("log.exe" if os.name == "nt" else "log")
            subprocess.run([*compiler, "-std=gnu11", "-O2", "-UNDEBUG", "-Wall", "-Wextra", "-Werror",
                            "-Wno-address", "-Wformat=2", "-I", folder, ROOT / "tests/nx729j_battery_log_host.c",
                            "-o", exe], check=True, cwd=folder, env=dict(os.environ, TMP=folder, TEMP=folder))
            subprocess.run([exe], check=True, cwd=folder, timeout=15)


if __name__ == "__main__":
    unittest.main()
