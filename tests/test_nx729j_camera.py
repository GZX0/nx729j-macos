"""Exercise the real camera entry with host stubs, without touching hardware."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++")

HARNESS = r"""
using thread_t = void *;
using wait_result_t = int;
constexpr int KERN_SUCCESS = 0;
static int setting, starts, probes, uvc, delay;
bool PE_parse_boot_argn(const char *name, unsigned *out, unsigned size) {
    if (__builtin_strcmp(name, "cam") || size != sizeof(*out) || setting < 0) return false;
    *out = setting;
    return true;
}
int kernel_thread_start(void (*fn)(void *, int), void *arg, thread_t *) {
    ++starts;
    fn(arg, 0);
    return KERN_SUCCESS;
}
thread_t current_thread() { return nullptr; }
void thread_terminate(thread_t) {}
void thread_deallocate(thread_t) {}
void IOSleep(int ms) { delay += ms; }
int qcom_camera_probe() { ++probes; return 0; }
extern "C" void sheng_uvc_start() { ++uvc; }
#include "CameraProbe.cpp"
int main() {
    for (setting = -1; setting <= 2; ++setting) {
        starts = probes = uvc = delay = 0;
        sheng_camera_probe();
        const int enabled = setting == 1;
        const int deferred = XNU_TARGET_OS_OSX && enabled;
        if (starts != deferred || probes != enabled || uvc != deferred || delay != deferred * 4500)
            return 1;
    }
    return 0;
}
"""


@unittest.skipUnless(CXX, "a C++ compiler is required for the camera host test")
class Camera(unittest.TestCase):
    def test_only_explicit_one_can_start_probe(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            for name in ("IOKit/IOLib.h", "kern/thread.h", "pexpert/pexpert.h", "QcomCameraDarwin.h"):
                header = root / name
                header.parent.mkdir(exist_ok=True)
                header.touch()
            source = root / "test.cpp"
            source.write_text(HARNESS)
            exe = root / ("camera.exe" if os.name == "nt" else "camera")
            for mac in (0, 1):
                with self.subTest(mac=mac):
                    compiler = [CXX]
                    if Path(CXX).stem == "zig":
                        compiler.append("cc")
                    subprocess.run([*compiler, "-std=c++17", "-Wno-attributes",
                                    f"-DXNU_TARGET_OS_OSX={mac}", "-I", root, "-I", ROOT / "package",
                                    source, "-o", exe], check=True, cwd=root)
                    subprocess.run([exe], check=True, cwd=root)
