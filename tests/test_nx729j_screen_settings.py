"""Check the offline, opt-in display-delay adaptation without a device."""
import ast
import os
from pathlib import Path
import runpy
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
        case kSelGetConfiguration: {
            read_config();
        }
        case kSelLockDeviceNow: untouched();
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

    def test_ambiguous_or_missing_hook_stops(self):
        for sample in (FIXTURE * 2, FIXTURE.replace("kSelGetConfiguration", "moved"),
                       FIXTURE.replace('entrySize("gp", 0)', "0")):
            with self.assertRaisesRegex(ValueError, "ambiguous"):
                TOOL["adapt"](sample)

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
            self.assertEqual(text.count(b"case 30:"), 1)
            self.assertEqual(text.count(b"nx_screen_seconds();"), 1)
