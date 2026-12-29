"""Check the offline, opt-in display-delay adaptation without a device."""
import ast
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
TOOL = runpy.run_path(str(ROOT / "scripts/nx729j-screen-settings.py"))
DRIVER = "NativeKeyStoreEvents.cpp"
PINNED = "f08daaacce161c5eb462c5fc29fc3aded248e1a9"
FIXTURE = '''extern "C" size_t native_aks_encode_config(...) {
    size_t total = entrySize("etp", 172800) + entrySize("gp", 0);
    putIntEntry(w, "gp", 0);
}
        case kSelLockDevice:
        case kSelLockDeviceNow: {
            const bool kbActive = keybagModeEnabled();
            if (useKb) { lockProtectedBag(); break; }
            __atomic_store_n(&gSoftDeviceLocked, 1u, __ATOMIC_RELEASE);
            rc = kIOReturnSuccess;
            break;
        }
        case kSelUnlockDevice: {
            upstreamUnlock();
        }
        case kSelGetConfiguration: {
            read_config();
        }
'''


class ScreenSettings(unittest.TestCase):
    def test_pin_and_sibling_protection(self):
        with tempfile.TemporaryDirectory() as work:
            src = Path(work) / DRIVER
            src.write_text(FIXTURE, encoding="utf-8")
            target = Path(work) / "build" / DRIVER
            target.parent.mkdir()
            target.write_bytes(b"last reviewed copy")
            with self.assertRaisesRegex(ValueError, "separate"):
                TOOL["generate"](src, src)
            with self.assertRaisesRegex(ValueError, "separate"):
                TOOL["generate"](src, src.with_name("other.cpp"))
            with self.assertRaisesRegex(ValueError, "review"):
                TOOL["generate"](src, target)
            self.assertEqual(src.read_text(encoding="utf-8"), FIXTURE)
            self.assertEqual(target.read_bytes(), b"last reviewed copy")

    def test_single_snapshot_for_size_and_output(self):
        text = TOOL["adapt"](FIXTURE)
        self.assertEqual(text.count("nx_screen_seconds();"), 1)
        self.assertEqual(text.count('entrySize("gp", seconds)'), 1)
        self.assertEqual(text.count('putIntEntry(w, "gp", seconds);'), 1)
        self.assertEqual(text.count("case 30:"), 1)
        self.assertIn("args->structureInputDescriptor", text)
        self.assertIn("args->structureOutputDescriptor", text)
        self.assertTrue(text.endswith(FIXTURE[FIXTURE.index("        case kSelGetConfiguration:"):]))

    def test_grace_is_only_applied_to_new_software_timeouts(self):
        text = TOOL["adapt"](FIXTURE)
        hook = "        case kSelUnlockDevice: {"
        guard = "!idleDelay || !snap.initialized || snap.corrupted || snap.hasPasscode"
        self.assertLess(text.index("lockProtectedBag()"), text.index(guard))
        self.assertLess(text.index("nx_screen_idle_delay(selector,"), text.index("lockProtectedBag()"))
        self.assertIn("idleDelay = selector == kSelLockDevice &&", text)
        self.assertEqual(text.split(hook)[1].split("        case 30:")[0],
                         FIXTURE.split(hook)[1].split("        case kSelGetConfiguration:")[0])
        self.assertNotIn("gSoftDeviceLocked, 0", text)
        with self.assertRaisesRegex(ValueError, "ambiguous"):
            TOOL["adapt"](FIXTURE.replace("kSelUnlockDevice", "unknown"))

    def test_ambiguous_or_missing_hook_stops(self):
        for sample in (FIXTURE * 2, FIXTURE.replace("kSelGetConfiguration", "moved"),
                       FIXTURE.replace('entrySize("gp", 0)', "0")):
            with self.assertRaisesRegex(ValueError, "ambiguous"):
                TOOL["adapt"](sample)

    def test_generated_display_timeout_and_manual_lock(self):
        # Compile the exact adapted lock dispatch. The protected store is
        # just a counter here. No password or unlock callback is needed.
        repo = Path(os.environ.get("NX729J_AKS_SOURCE", ROOT.parent / "reference-aks"))
        tool = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")
        if not tool or not repo.is_dir():
            self.skipTest("host compiler and pinned source checkout required")
        command = [tool, "cc"] if Path(tool).stem == "zig" else [tool]
        src = subprocess.check_output(["git", "-C", str(repo), "show", PINNED + ":" + DRIVER])
        generated = TOOL["prepare"](src)
        begin = generated.index("        case kSelLockDevice:")
        end = generated.index("        case kSelUnlockDevice:", begin)
        body = """
#include <stdint.h>
#include <assert.h>
using IOReturn = int;
enum { kSelLockDevice=8, kSelLockDeviceNow=32, kIOReturnSuccess=0,
       kIOReturnBadArgument=1, kAksNotFound=2, kAksUnsupported=3 };
struct Args { unsigned scalarInputCount; uint64_t *scalarInput; unsigned scalarOutputCount; };
struct KeybagSnapshot { bool initialized, corrupted, hasPasscode; } bag{true,false,false};
struct KeybagLockGuard { ~KeybagLockGuard(){} };
static unsigned gSoftDeviceLocked, calls, locks;
struct Protected { int lock() { ++locks; return 0; } } gKeybag;
static bool grace, protectDuringRead;
bool keybagModeEnabled() { return true; }
KeybagSnapshot snapshotKeybag() { return bag; }
bool softScreenLockEnabled() { return true; }
bool perUserNotFoundEnabled() { return true; }
bool isPerUserBag(uint64_t h) { return h==uint64_t(-7); }
bool nx_screen_idle_delay(uint32_t s, uint64_t h) {
    assert(s==8);
    if (h!=uint64_t(-3)) return false;
    ++calls;
    if (protectDuringRead) bag.hasPasscode=true;
    return grace;
}
int dispatch(unsigned selector, Args *args) {
    int rc=kAksUnsupported;
    switch(selector) {
""" + generated[begin:end] + """
    }
    return rc;
}
int main() {
    uint64_t h=uint64_t(-3);
    Args request{1,&h,0};
    assert(!dispatch(8,&request) && gSoftDeviceLocked && calls==1);
    gSoftDeviceLocked=0; grace=true;
    assert(!dispatch(8,&request) && !gSoftDeviceLocked && calls==2);
    assert(!dispatch(32,&request) && gSoftDeviceLocked && calls==2);
    assert(!dispatch(8,&request) && gSoftDeviceLocked && calls==3);
    gSoftDeviceLocked=0; bag.initialized=false;
    assert(!dispatch(8,&request) && gSoftDeviceLocked && calls==4);
    gSoftDeviceLocked=0; bag={true,true,false};
    assert(!dispatch(8,&request) && gSoftDeviceLocked && calls==5);
    gSoftDeviceLocked=0; bag={true,false,true};
    assert(!dispatch(8,&request) && gSoftDeviceLocked && calls==6 && locks==1);
    assert(!dispatch(32,&request) && locks==2);
    gSoftDeviceLocked=0; bag.hasPasscode=false; protectDuringRead=true;
    assert(!dispatch(8,&request) && gSoftDeviceLocked && calls==7 && locks==3);
    h=uint64_t(-7); assert(dispatch(8,&request)==kAksNotFound && calls==7);
    request.scalarInput=nullptr; assert(dispatch(8,&request)==kIOReturnBadArgument);
}
"""
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as directory:
            work = Path(directory)
            source = work / "display.cpp"
            exe = work / ("display.exe" if os.name == "nt" else "display")
            source.write_text(body, encoding="utf-8")
            subprocess.run([*command, "-std=c++17", "-fno-exceptions", "-fno-rtti", "-Wall", "-Wextra",
                            "-Werror", "-UNDEBUG", source, "-o", exe], cwd=work, check=True)
            subprocess.run([exe], cwd=work, check=True, timeout=10)

    def test_builder_off_by_default(self):
        builder = (ROOT / "scripts/build-gop-legacy-display-27.py").read_text(encoding="utf-8")
        ast.parse(builder)
        self.assertIn("get('NX729J_SCREEN_SETTINGS', '0')", builder)
        self.assertIn("require(screen_settings == '0' or MACOS", builder)
        self.assertIn("events_copy = OUT / 'NativeKeyStoreEvents.cpp'", builder)
        self.assertIn("events_object = OUT / 'NativeKeyStoreEvents.o'", builder)
        self.assertIn("nx729j_screen_settings=screen_settings == '1'", builder)
        wf = (ROOT / ".github/workflows/package.yml").read_text(encoding="utf-8")
        self.assertIn("inputs.target == 'kernel' && inputs.screen_settings", wf)
        self.assertIn("default: false", wf.split("      screen_settings:", 1)[1].split("permissions:")[0])

    def test_reviewed_upstream_if_present(self):
        repo = Path(os.environ.get("NX729J_AKS_SOURCE", ROOT.parent / "reference-aks"))
        if not repo.is_dir() and "NX729J_AKS_SOURCE" not in os.environ:
            self.skipTest("optional pinned source checkout unavailable")
        original = subprocess.check_output(["git", "-C", str(repo), "show", PINNED + ":" + DRIVER])
        with tempfile.TemporaryDirectory() as work:
            src = Path(work) / DRIVER
            dest = Path(work) / "build" / DRIVER
            dest.parent.mkdir()
            src.write_bytes(original)
            TOOL["generate"](src, dest)
            self.assertEqual(src.read_bytes(), original)
            text = dest.read_bytes()
            self.assertEqual(text, TOOL["prepare"](original.replace(b"\n", b"\r\n")).encode())
            hook = b"        case kSelGetConfiguration: {"
            self.assertEqual(text.split(hook)[1], original.split(hook)[1])
            unlock = b"        case kSelUnlockDevice: {"
            self.assertEqual(text.split(unlock)[1].split(b"        case 30:")[0],
                             original.split(unlock)[1].split(hook)[0])
            self.assertLess(text.index(b"gKeybag.lock()"), text.index(b"if (!idleDelay"))
            self.assertLess(text.index(b"nx_screen_idle_delay(selector,"),
                            text.index(b"snapshotKeybag()", text.index(b"case kSelLockDevice:")))
            self.assertEqual(text.count(b"case 30:"), 1)
            self.assertEqual(text.count(b"nx_screen_seconds();"), 1)
