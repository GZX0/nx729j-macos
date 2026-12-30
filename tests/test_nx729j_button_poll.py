"""Run the NX729J observer-only SPMI key sampler against host MMIO."""
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("c++") or shutil.which("zig")


@unittest.skipUnless(CXX, "a C++17 compiler is required to test button polling")
class ButtonPoll(unittest.TestCase):
    def test_linked_probe(self):
        """The linked phone object cannot take PDC1, even with stale boot args."""
        build = (ROOT / "scripts/build-gop-legacy-display-27.py").read_text(encoding="utf-8")
        fragment = build[build.index("buttons_obj = SRC"):build.index("    mouse_late = ")]
        self.assertIn("if MACOS:", fragment)
        self.assertIn("'-DNX729J_BUTTONS=1'", fragment)
        self.assertIn("SRC / 'TouchProbe.o', buttons_obj]", fragment)
        self.assertEqual(fragment.count("'ButtonProbe.o'"), 1)
        # Keep both real C headers and the real poller. Only substitute the
        # IOKit API to exercise the phone's public entry points on a host.
        src = (ROOT / "package/ButtonProbe.cpp").read_text(encoding="utf-8")
        src = re.sub(r"^#include <[^>]+>$", "", src, flags=re.M)
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            compiler = [CXX, "c++"] if Path(CXX).stem == "zig" else [CXX]
            source = Path(folder) / "probe.cpp"
            source.write_text("""
#include <stdint.h>
#include <assert.h>
using thread_t = void *;
using wait_result_t = int;
enum {kIOMapAnywhere=1,kIOMapInhibitCache=2,KERN_SUCCESS=0};
static unsigned reads, threads, reports;
struct IOMemoryMap { uintptr_t getVirtualAddress(); uint64_t getLength() const {return 0;} void release(); };
struct IODeviceMemory {
    static IODeviceMemory *withRange(uint64_t, uint64_t) { assert(false); return nullptr; }
    IOMemoryMap *map(unsigned) { return nullptr; }
    void release() {}
};
uintptr_t IOMemoryMap::getVirtualAddress() { return 0; }
void IOMemoryMap::release() {}
#define OSSafeReleaseNULL(m) do { if (m) (m)->release(); (m)=nullptr; } while (0)
static thread_t current_thread() { return nullptr; }
static void thread_set_thread_name(thread_t, const char *) {}
static void thread_terminate(thread_t) {}
static void thread_deallocate(thread_t) {}
static void IOSleep(unsigned) {}
static bool PE_parse_boot_argn(const char *, unsigned *out, unsigned) { ++reads; *out=1; return true; }
static int kernel_thread_start(void (*)(void *,int), void *,thread_t *) { ++threads; return -1; }
extern "C" int nx_keys_sample(unsigned, bool) { assert(false); return 0; }
""" + src + """
static void consumer(void *, uint32_t mask) { assert(mask==(reports ? 0u : 4u)); ++reports; }
int main() {
    sheng_buttons_probe();
    assert(!reads && !threads);
    nx_buttons_begin();
    assert(reads==1 && !threads && !native_buttons_stats[0]);
    native_buttons_stats[0]=3;
    gPon=1;
    assert(!sheng_buttons_sleep_check());
    native_buttons_set_sink(consumer, nullptr);
    assert(sheng_buttons_press(4, 1) && reports==2);
}
""", encoding="utf-8")
            exe = Path(folder) / ("probe.exe" if os.name == "nt" else "probe")
            args = [*compiler, "-std=c++17", "-DXNU_TARGET_OS_OSX=1", "-I", ROOT / "package"]
            opts = dict(cwd=folder, env=dict(os.environ, TMP=folder, TEMP=folder))
            for phone in (False, True):
                flags = ["-DNX729J_BUTTONS=1"] if phone else []
                unit = subprocess.check_output([*args, *flags, "-E", "-P", source], **opts)
                for token in (b"0xb220000", b"kPdcEnableBank", b"buttonsIrq", b"armPeripheral",
                              b"armcpu_spi_attach", b"apidReg", b"gIntr", b"gChn.va"):
                    self.assertEqual(token in unit, not phone, token)
                if phone:
                    subprocess.run([*args, *flags, "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti",
                                    source, "-o", exe], check=True, **opts)
                    subprocess.run([exe], timeout=10, check=True, cwd=folder)

    def test_observer(self):
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            compiler = [CXX, "c++"] if Path(CXX).stem == "zig" else [CXX]
            exe = Path(folder) / ("buttons.exe" if os.name == "nt" else "buttons")
            subprocess.run([*compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti",
                            ROOT / "tests/nx729j_button_poll_host.cpp", "-o", exe],
                           check=True, cwd=folder, env=dict(os.environ, TMP=folder, TEMP=folder))
            subprocess.run([exe], check=True, cwd=folder, timeout=10)
