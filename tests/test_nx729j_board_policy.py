"""Compile the effective late probe sequence and the PM settings readout."""
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
CC = os.environ.get("CC") or shutil.which("clang") or shutil.which("gcc") or shutil.which("zig")


@unittest.skipUnless(CC, "C11 host compiler required")
class BoardPolicy(unittest.TestCase):
    def test_sensor_files_are_board_specific(self):
        source = (ROOT / "scripts/build-gop-legacy-display-27.py").read_text(encoding="utf-8")
        # Inspect just the build loop guards. No kernel objects or tools.
        import ast
        tree = ast.parse(source)
        stems = {"ShengAls", "ShengFastRpc", "ShengTftp", "ShengQrtr"}
        skipped = set()
        for loop in tree.body:
            if not isinstance(loop, ast.For):
                continue
            names = {n.value for n in ast.walk(loop.iter) if isinstance(n, ast.Constant)
                     and isinstance(n.value, str)} & stems
            for guard in loop.body:
                if not isinstance(guard, ast.If) or not any(isinstance(n, ast.Continue) for n in guard.body):
                    continue
                condition = ast.unparse(guard.test)
                if not names:
                    continue
                self.assertIn(condition, ("MACOS and stem == 'ShengFastRpc'",
                                          "MACOS and stem in ('ShengAls', 'ShengTftp')"))
                for name in names:
                    if name in condition:
                        skipped.add(name)
        self.assertEqual(skipped, stems - {"ShengQrtr"})
        self.assertIn("if not MACOS:\n    sources += [KITS / name for name in ('ShengAls.c'", source)

    def test_nx_does_not_own_tablet_backlight_bus(self):
        source = (ROOT / "package/AppleARMBacklight.cpp").read_text(encoding="utf-8")
        def extract(symbol):
            start = source.index(symbol + "(")
            return source[start:source.index("\n}", start)+2]
        level = extract("sheng_backlight_set_als")
        xfer = extract("sheng_i2c_hub2_xfer")
        start = extract("sheng_backlight_start")
        self.assertIn("return;", start.split("#endif")[0])
        self.build("#include <assert.h>\n#include <stdint.h>\n#define NX729J_PANEL 1\nvoid " + level +
                   "\nint " + xfer + "\nint main(void) { uint8_t v=11; sheng_backlight_set_als(123);"
                   "for (unsigned i=0; i<128; ++i) for (int w=0;w<=1;++w)"
                   " assert(sheng_i2c_hub2_xfer(i,0,&v,w)==-19 && v==11); return 0; }\n")

    def build(self, fragment):
        compiler = [CC, "cc"] if Path(CC).stem == "zig" else [CC]
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as tmp:
            source = Path(tmp) / "policy.c"
            source.write_text(fragment, encoding="utf-8")
            out = Path(tmp) / ("policy.exe" if os.name == "nt" else "policy")
            # Host functions and globals stand in for XNU weak imports.
            flags = [] if "gcc" in Path(CC).stem else ["-Wno-pointer-bool-conversion"]
            subprocess.run([*compiler, "-std=c11", "-O2", "-UNDEBUG", "-Werror", "-Wno-unknown-pragmas", *flags,
                            source, "-o", out], cwd=tmp, env=dict(os.environ, TMP=tmp, TEMP=tmp), check=True)
            subprocess.run([out], cwd=tmp, check=True, timeout=10)

    def test_board_dispatch(self):
        source = (ROOT / "package/LegacyDisplayProbe.cpp").read_text(encoding="utf-8")
        start = source.index("    native_keystore_probe();", source.index("void native_legacy_display_late_probe(void) {"))
        body = source[start:source.index("    IOService *display=", start)]
        shared = {"native_keystore", "native_touch", "native_hid_input", "sheng_gpu_power", "sheng_wifi",
                  "sheng_ethernet", "sheng_battery", "sheng_backlight", "sheng_audio"}
        tablet = {"sheng_keyboard", "sheng_sleep", "sheng_fingerprint", "sheng_camera", "sheng_buttons",
                  "sheng_devauth", "sheng_display_standby", "sheng_dp", "sheng_dpu", "sheng_dpu9_backend"}
        names = set(re.findall(r"([a-z0-9_]+)_probe\(\);", body))
        self.assertTrue(shared | tablet | {"sheng_power_policy"} <= names)
        code = "#include <assert.h>\n#define XNU_TARGET_OS_OSX 1\n"
        for name in sorted(names):
            code += f"static int count_{name}; static void {name}_probe(void) {{ ++count_{name}; }}\n"
        code += "int main(void) {\n#define NX729J_PANEL 1\n" + body
        for name in sorted(names):
            code += f"assert(count_{name} == {int(name not in tablet)});\n"
        code += "#undef NX729J_PANEL\n" + body
        for name in sorted(names):
            code += f"assert(count_{name} == {2 - int(name in tablet or name == 'sheng_power_policy')});\n"
        self.build(code + "return 0; }\n")

    def test_legacy_dp_callbacks(self):
        legacy = (ROOT / "package/LegacyDisplayProbe.cpp").read_text(encoding="utf-8")
        guarded = re.findall(r"#ifndef NX729J_PANEL\n(.*?)\n#endif", legacy, re.S)
        self.assertEqual(legacy.count('PE_parse_boot_argn("dp",'), 2)
        self.assertEqual(sum('PE_parse_boot_argn("dp",' in block for block in guarded), 2)
        source = (ROOT / "package/ShengDp.cpp").read_text(encoding="utf-8")
        start = source.index("uint32_t dpBootArgLevel() {")
        body = source[start:source.index("\n}", start) + 2]
        build = (ROOT / "scripts/build-gop-legacy-display-27.py").read_text(encoding="utf-8")
        self.assertIn("if MACOS and stem in ('BacklightProbe', 'ShengDp'):", build)
        self.build(r"""
#include <stdint.h>
#include <assert.h>
static unsigned requested, calls;
#define PE_parse_boot_argn(k, v, n) (++calls, *(v)=requested, 1)
#define NX729J_PANEL 1
""" + body + "\n#undef NX729J_PANEL\n" + body.replace("dpBootArgLevel", "tablet") + r"""
int main(void) {
    for (requested=0; requested<=4; ++requested) {
        assert(!dpBootArgLevel() && calls==requested);
        assert(tablet()==(requested > 3 ? 3 : requested));
    }
}
""")

    def test_phone_auto_releases_manual_mode(self):
        src = (ROOT / "package/ShengPowerPolicy.cpp").read_text(encoding="utf-8")
        header = (ROOT / "package/ShengPowerPolicy.h").read_text(encoding="utf-8")
        start = header.index("static inline uint32_t sheng_power_effective_mode(")
        effective = header[start:header.index("\n}", start)+2]
        start = src.index("void applySetting(")
        apply = src[start:src.index("\n}", start)+2]
        start = src.index('extern "C" void sheng_power_policy_set_mode(')
        setter = src[start:src.index("\n}", start)+2].replace('extern "C" ', '')
        for nx in (True, False):
            self.build(("#define NX729J_POWER 1\n" if nx else "") + r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#define SHENG_PM_AUTO 0u
#define SHENG_PM_LOW_POWER 1u
#define SHENG_PM_HIGH_POWER 2u
#define SHENG_PM_BIT_SILENT_RUNNING 16u
#define SHENG_PM_BIT_PRO_MODE 32u
#define sheng_power_mode_valid(x) ((x)<=2)
#define IOLog(...) ((void)0)
#define OSObject bool
#define parseSettingBool(v,b) ((b)=*(v),true)
static void (*sheng_backlight_policy_refresh)(void);
static uint32_t gUserModeValue, sheng_power_policy_stats[4], sheng_power_mode, sheng_pm_settings_mask;
#ifndef NX729J_POWER
static uint32_t gUserModeOverride;
#endif
""" + effective + "\n" + setter + "\n" + apply + r"""
int main(void) {
    bool on = true, off = false;
    applySetting(32,&on);
    assert(sheng_power_mode==2);
    sheng_power_policy_set_mode(1,1);
    applySetting(32,&off);
    applySetting(32,&on);
    assert(sheng_power_mode==1);
    sheng_power_policy_set_mode(0,1);
#ifdef NX729J_POWER
    assert(sheng_power_mode==2);
    applySetting(16,&on);
    assert(sheng_power_mode==1);
    sheng_power_policy_set_mode(2,1);
    sheng_power_policy_set_mode(1,0);
    assert(sheng_power_mode==2);
    sheng_power_policy_set_mode(0,1);
    assert(sheng_power_mode==1);
    applySetting(32,&off);
    applySetting(16,&off);
    assert(sheng_power_mode==0);
#else
    assert(sheng_power_mode==0);
    applySetting(16,&on);
    assert(sheng_power_mode==0);
#endif
}
""")

    def test_power_settings(self):
        source = (ROOT / "package/BootDiagExport.c").read_text(encoding="utf-8")
        for name in ("charger_diag", "kb_backlight", "led_mode", "charge_limit", "panel_bias_sleep",
                     "dp_ctrl", "dp_status", "fingerprint", "disp_standby", "dpu_ubwc_scanout"):
            pos = source.index(f"static int unixnu_{name} SYSCTL_HANDLER_ARGS")
            first = next(line.strip() for line in source[pos:].splitlines()[1:] if not line.startswith("#"))
            self.assertEqual(first, "if (nx_power_input_cached) return ENOTSUP;")
        pos = source.index("static int unixnu_pm_settings SYSCTL_HANDLER_ARGS")
        body = source[pos:source.index("\n}", pos) + 2].replace("#pragma unused(oidp, arg1, arg2)", "")
        self.build(r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define SHENG_PM_BIT_AC_CONNECTED (1u<<16)
#define SYSCTL_HANDLER_ARGS (void)
#define SYSCTL_OUT(req, text, size) (memcpy(report, text, size), 0)
#define BDE_DC
#define ENOTSUP 42
static char report[256];
static int value;
static int input(void) { return value; }
static int (*nx_power_input_cached)(void);
static int32_t sheng_power_policy_stats[4]={2,1};
static uint32_t native_legacy_panel_off, sheng_system_sleeping;
#define sheng_power_read_mode() 0u
#define sheng_power_read_settings() 0x1000bu
#define sheng_power_read_charge_limit() 85u
#define sheng_power_read_kb_backlight() 50u
#define sheng_power_read_led_mode() 2u
""" + body + r"""
int main(void) {
    assert(!unixnu_pm_settings() && strstr(report, "mask=0x1000b charge_limit=85 kb_bl=50 led=2 ac=1 "));
    nx_power_input_cached=input;
    value=-1;
    assert(!unixnu_pm_settings() && strstr(report, "mask=0xb charge_limit=na kb_bl=na led=na ac=na "));
    value=0;
    assert(!unixnu_pm_settings() && strstr(report, "mask=0xb charge_limit=na kb_bl=na led=na ac=0 "));
    value=1;
    assert(!unixnu_pm_settings() && strstr(report, "mask=0x1000b charge_limit=na kb_bl=na led=na ac=1 "));
}
""")
