"""Compile the standalone button filter and exercise timestamped sample traces."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


@unittest.skipUnless(CXX, "a C++17 compiler is required for the key filter test")
class KeyFilter(unittest.TestCase):
    def test_only_request_display_wake_for_idle_screen(self):
        probe = (ROOT / "package/HidInputProbe.cpp").read_text(encoding="utf-8")
        start = probe.index("bool nx_wake_dark_display(void)")
        end = probe.index("\n}", start) + 2
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
            exe = Path(folder) / ("wake.exe" if os.name == "nt" else "wake")
            source = Path(folder) / "wake.cpp"
            source.write_text("""
#include <assert.h>
static unsigned panel, lid, sleeping, calls;
static unsigned *panelPtr = &panel, *lidPtr = &lid, *sleepPtr = &sleeping;
#define native_legacy_panel_off (*panelPtr)
#define native_keyboard_lid_closed (*lidPtr)
#define sheng_system_sleeping (*sleepPtr)
struct IOPMrootDomain {
    void requestUserActive(IOPMrootDomain *src, const char *reason) {
        assert(src == this && reason && *reason);
        ++calls;
    }
} domain;
static IOPMrootDomain *rootDomain = &domain;
struct IOService { static IOPMrootDomain *getPMRootDomain() { return rootDomain; } };
""" + probe[start:end] + """
int main() {
    assert(!nx_wake_dark_display());
    panel = 1;
    sleeping = 1; assert(!nx_wake_dark_display());
    sleeping = 0; lid = 1; assert(!nx_wake_dark_display());
    lid = 0; rootDomain = nullptr; assert(!nx_wake_dark_display());
    rootDomain = &domain; panel = 2; assert(!nx_wake_dark_display());
    panel = 1; panelPtr = nullptr; assert(!nx_wake_dark_display());
    panelPtr = &panel; assert(calls == 0);
    assert(nx_wake_dark_display() && calls == 1);
}
""", encoding="utf-8")
            subprocess.run([*compiler, "-std=c++17", "-O2", "-UNDEBUG", "-Wall", "-Wextra", "-Werror",
                            "-fno-exceptions", "-fno-rtti", "-nostdinc++", source, "-o", exe],
                           check=True, cwd=folder, env=dict(os.environ, TMP=folder, TEMP=folder))
            subprocess.run([exe], check=True, cwd=folder, timeout=10)

    def test_debounce_and_chords(self):
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
            exe = Path(folder) / ("keys.exe" if os.name == "nt" else "keys")
            subprocess.run([*compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                            "-fno-exceptions", "-fno-rtti", "-nostdinc++",
                            ROOT / "tests/nx729j_key_filter_host.cpp", "-o", exe],
                           check=True, cwd=folder, env=dict(os.environ, TMP=folder, TEMP=folder))
            subprocess.run([exe], check=True, cwd=folder, timeout=10)
