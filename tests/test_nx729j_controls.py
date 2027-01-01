"""Build and run the NX729J desktop hardware models, without an XNU SDK."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import time
import unittest


ROOT = Path(__file__).resolve().parents[1]


class DesktopControls(unittest.TestCase):
    def compile_run(self, source, cpp=True, extra=(), cases=()):
        names = ("clang++", "g++", "zig") if cpp else ("clang", "gcc", "zig")
        tool = os.environ.get("CXX" if cpp else "CC") or next(
            (found for item in names if (found := shutil.which(item))), None)
        if not tool:
            self.skipTest("no host compiler")
        compiler = [tool, "cc"] if Path(tool).stem == "zig" else [tool]
        flags = ["-std=c++17", "-fno-exceptions", "-fno-rtti", "-nostdinc++"] if cpp else [
            "-std=c11", "-Wno-unknown-pragmas", "-Wno-unused-parameter"]
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as work:
            exe = Path(work) / ("host.exe" if os.name == "nt" else "host")
            subprocess.run([*compiler, *flags, *extra, "-UNDEBUG", "-O2", "-Wall", "-Wextra", "-Werror",
                            "-I", ROOT / "package", ROOT / "tests" / source, "-o", exe],
                           env=dict(os.environ, TMP=work, TEMP=work), cwd=work, check=True)
            subprocess.run([exe], cwd=work, timeout=15, check=True)
            for case in cases:
                subprocess.run([exe, str(case)], cwd=work, timeout=10, check=True)
            # Windows can hold the last image briefly after process exit.
            if os.name == "nt":
                for attempt in range(10):
                    try:
                        exe.unlink()
                        break
                    except PermissionError:
                        if attempt == 9:
                            raise
                        time.sleep(0.1)

    def test_controls(self):
        self.compile_run("nx729j_controls.c", cpp=False)

    def test_panel(self):
        self.compile_run("nx729j_panel_host.cpp")

    def test_screen_preference(self):
        self.compile_run("nx729j_screen_preference.cpp")

    def test_screen_store(self):
        self.compile_run("nx729j_screen_store.cpp")

    def test_screen_store_shared_ptr(self):
        self.compile_run("nx729j_screen_store.cpp", extra=("-DIOKIT_ENABLE_SHARED_PTR=1",))

    def test_typec(self):
        self.compile_run("nx729j_typec.cpp")

    def test_typec_powered_monitor_resample(self):
        self.compile_run("nx729j_typec_edge.cpp")

    def test_typec_dropped_read(self):
        self.compile_run("nx729j_typec_drop.cpp")

    def test_port_bridge(self):
        src = (ROOT / "package" / "WifiProbe.cpp").read_text(encoding="utf-8")
        start = src.index('extern "C" int nx_port_status(')
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            (Path(folder) / "nx_port_impl.inc").write_text(
                src[start:src.index("\n}", start)+2], encoding="utf-8")
            self.compile_run("nx729j_port_bridge.cpp", extra=("-I", folder))

    def test_eusb2(self):
        self.compile_run("nx729j_eusb2.cpp")

    def test_scpq(self):
        self.compile_run("nx729j_scpq.cpp", cases=range(44))

    def test_charge_entry(self):
        src = (ROOT / "package/WifiProbe.cpp").read_text(encoding="utf-8")
        start = src.index('extern "C" int nx_charge_status(')
        rails = src.index('extern "C" int nx_usb_rails_status(')
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            (Path(folder) / "nx_charge_impl.inc").write_text(
                src[start:src.index("\n}", start)+2]+"\n"+src[rails:src.index("\n}", rails)+2], encoding="utf-8")
            self.compile_run("nx729j_charge_entry.cpp", extra=("-I", folder))

    def test_ac_bridge(self):
        def function(file, name):
            src = (ROOT / "package" / file).read_text(encoding="utf-8")
            start = src.index('extern "C" int ' + name + "(")
            return src[start:src.index("\n}", start)+2]

        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            (Path(folder) / "nx_ac_impl.inc").write_text(
                function("ShengPowerPolicy.cpp", "nx_ac_notify").replace("nx_ac_notify(", "deliver(") +
                '\nstatic auto nx_ac_notify=&deliver;\n' +
                function("WifiProbe.cpp", "nx_ac_sync") + "\n" +
                function("WifiProbe.cpp", "nx_power_input_cached"), encoding="utf-8")
            self.compile_run("nx729j_ac_bridge.cpp", extra=("-I", folder))

    def test_adc(self):
        # Each observer timeout retires the shared guard until the next boot.
        self.compile_run("nx729j_adc.cpp", cases=range(68))

    def test_bcl(self):
        self.compile_run("nx729j_bcl.cpp", cases=range(74))

    def test_pmic_alarm(self):
        self.compile_run("nx729j_pmic_alarm.cpp", cases=range(64))

    def test_ucsi(self):
        self.compile_run("nx729j_ucsi.cpp")

    def test_altmode_subscription(self):
        self.compile_run("nx729j_alt_notify.cpp")
