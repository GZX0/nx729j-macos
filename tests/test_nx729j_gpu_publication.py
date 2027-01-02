"""Run the real GPU publication decision with a fake IOKit provider."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
PROBE = (ROOT / "package/GpuPowerProbe.cpp").read_text(encoding="utf-8")
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


class GpuPublication(unittest.TestCase):
    def test_board_defines_and_kernel_stage(self):
        script = (ROOT / "scripts/build-gop-legacy-display-27.py").read_text(encoding="utf-8")
        self.assertIn("if MACOS and stem == 'GpuPowerProbe':\n        extra += ('-DNX729J_DESKTOP=1',)", script)
        stage = (ROOT / "scripts/nx729j-kernel.py").read_text(encoding="utf-8")
        for marker in ("NXGPU stopped at ZAP stage=", "NXGPU stopped before Metal"):
            self.assertIn(marker, stage)
            self.assertIn(marker, PROBE)
        self.assertIn("IOService *svc = published ? nullptr : native_adreno_published_service();", PROBE)
        self.assertIn("setRow(5, rounds || !svc ? row : kPubSkip);\n    return svc;", PROBE)
        self.assertIn("IOService *attachParent = verifiedParent ? verifiedParent :", PROBE)
        self.assertIn("if (gHeartbeatThread) for (;;) IOSleep(60000);\n    heartbeat();", PROBE)
        self.assertEqual(PROBE.count("publishAndWrapperTest("), 2)

    @unittest.skipUnless(CXX, "requires a C++17 compiler")
    def test_scratch_success_is_not_permission_to_publish(self):
        # Keep the actual branches and call order. Firmware and all device
        # operations are mocks. Verify return to the caller as well: a
        # rejected ZAP must not fall through to the GX polling heartbeat.
        begin = PROBE.index("    if (c[0] == 10) {", PROBE.index("void gpuStart(bool &stopProbe)"))
        end = PROBE.index("        if (ifpcFlag(kIfpcFlagWanted)", begin)
        caller = PROBE.index("    bool stopProbe = false;", PROBE.index("void gpuOn()"))
        tail = PROBE.index("    if (gHeartbeatThread)", caller)
        source = r"""
#include <assert.h>
#include <string.h>
struct IOService {} gpu;
enum { kIOReturnNotReady = 10, kIOReturnNotAttached = 11 };
int gMetalStatus, native_gpu_zap[8], trace[32], n, limit, haveService;
unsigned panel, metal, c[1];
volatile unsigned gGpuUserPublished;
IOService *parent;
void logCall(int code) { assert(n < 32); trace[n++] = code; }
void setRow(int, const char *) {}
void IOLog(const char *, ...) { logCall(0); }
unsigned mode() { return 9; }
unsigned bootArg(const char *name, unsigned value) {
    if (!strcmp(name, "nx-panel")) return panel;
    if (!strcmp(name, "gpu-metal")) return metal;
    if (!strcmp(name, "gpu-selftest")) return 1;
    return value;
}
int zapLimit() { return limit; }
void zapAndSecure() { logCall(1); }
void startHeartbeatThread() { logCall(2); }
void irqAndTimer() { logCall(3); }
void userClientTest() { logCall(4); }
void gpuRestart() { assert(false); }
void install(void (*p)(), void *) { assert(p == gpuRestart); logCall(5); }
auto native_adreno_set_restart = install;
IOService *publishAndWrapperTest(bool test) {
    assert(test);
    logCall(6);
    return haveService ? &gpu : nullptr;
}
void publishMetal(IOService *provider) {
    assert(gGpuUserPublished == 1);
    parent = provider;
    logCall(7);
}
void gpuStart(bool &stopProbe) {
""" + PROBE[begin:end] + r"""
        logCall(8);
    }
}
void gpuOn() {
    bool gx = true;
""" + PROBE[caller:tail] + r"""
    logCall(9);
}
void reset(int stage) {
    memset(native_gpu_zap, 0, sizeof native_gpu_zap);
    native_gpu_zap[0] = stage;
    gGpuUserPublished = 0;
    n = gMetalStatus = 0;
    limit = 4; haveService = 1;
    c[0] = 10; panel = 4; metal = 1; parent = nullptr;
}
void expected(const char *codes) {
    for (int i = 0; i < n; ++i) assert(codes[i] && trace[i] == codes[i] - '0');
    assert(codes[n] == 0);
}
int main() {
    reset(9); gpuOn(); expected("123456789"); assert(!gMetalStatus && gGpuUserPublished);
#if defined(NX729J_DESKTOP) && NX729J_DESKTOP
    assert(parent == &gpu);
    for (int stage = -11; stage <= 10; ++stage) {
        if (stage == 9) continue;
        reset(stage); gpuOn(); expected("10");
        assert(gMetalStatus == kIOReturnNotReady && !gGpuUserPublished && !parent);
    }
    for (int index = 1; index < 8; index += 2) {
        for (int code = -99; code <= 1; ++code) {
            if (!code) continue;
            reset(9); native_gpu_zap[index] = code;
            gpuOn(); expected("10");
            assert(gMetalStatus == kIOReturnNotReady && !gGpuUserPublished && !parent);
        }
    }
    reset(0); limit = 0; gpuOn(); expected("0");
    reset(9); haveService = 0; gpuOn(); expected("12345609");
    assert(gMetalStatus == kIOReturnNotAttached && !gGpuUserPublished && !parent);
#else
    assert(!parent);
    reset(6); gpuOn(); expected("123456789");
#endif
    reset(9); c[0] = 8; gpuOn(); expected("9"); assert(!gGpuUserPublished);
    reset(9); panel = 3; gpuOn(); expected("123456789"); assert(!parent);
    reset(9); metal = 0; gpuOn(); expected("12345689"); assert(!parent);
    return 0;
}
"""
        compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            path = Path(folder) / "publish.cpp"
            path.write_text(source, encoding="utf-8")
            exe = path.with_suffix(".exe" if os.name == "nt" else "")
            env = dict(os.environ, TMP=folder, TEMP=folder)
            for flags in (["-DNX729J_DESKTOP=1"], []):
                with self.subTest(flags=flags):
                    subprocess.run([*compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-O2",
                                    "-UNDEBUG", "-fno-exceptions", "-fno-rtti", "-nostdinc++",
                                    *flags, path, "-o", exe], env=env, cwd=folder, check=True)
                    subprocess.run([exe], env=env, cwd=folder, timeout=12, check=True)


if __name__ == "__main__":
    unittest.main()
