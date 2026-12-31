"""ADSP range and firmware source checks. NX729J_ADSP_MODEM optionally names a local raw modem.img."""
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import tempfile
import tomllib
import unittest

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / "package"
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


@unittest.skipUnless(CXX, "a C++17 compiler is required for ADSP tests")
class Adsp(unittest.TestCase):
    def test_activity(self):
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
            exe = Path(folder) / ("activity.exe" if os.name == "nt" else "activity")
            opts = dict(check=True, cwd=folder, env=dict(os.environ, TMP=folder, TEMP=folder))
            subprocess.run([*compiler, "-x", "c", "-std=c11", "-O2", "-UNDEBUG", "-Wall", "-Wextra",
                            "-Werror", "-I", PACKAGE, ROOT / "tests/nx729j_adsp_activity.c",
                            PACKAGE / "QcomSmem.c", "-o", exe], **opts)
            subprocess.run([exe], timeout=15, **opts)

    def test_partition_limits(self):
        source = (PACKAGE / "AdspFirmware.c").read_text(encoding="utf-8")
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            (Path(folder) / "Partition.inc").write_text(
                source[source.index("struct partition {"):source.index("// ---- both kinds")], encoding="utf-8")
            compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
            exe = Path(folder) / ("modem.exe" if os.name == "nt" else "modem")
            args = [os.environ["NX729J_ADSP_MODEM"]] if os.environ.get("NX729J_ADSP_MODEM") else []
            subprocess.run([*compiler, "-x", "c", "-std=c11", "-O2", "-UNDEBUG", "-Wall", "-Wextra", "-Werror",
                            "-I", folder, "-I", PACKAGE, ROOT / "tests/nx729j_modem_host.c",
                            PACKAGE / "FatVolume.c", PACKAGE / "QcomMdt.c", "-o", exe],
                           check=True, cwd=folder, env=dict(os.environ, TMP=folder, TEMP=folder))
            subprocess.run([exe, *args], check=True, timeout=20)

    def compile_host(self, folder, cores):
        compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
        options = dict(cwd=folder, env=dict(os.environ, TMP=folder, TEMP=folder), check=True)
        flags = [*compiler, "-O2", "-UNDEBUG", "-Wall", "-Wextra", "-Werror", "-I", folder, "-I", PACKAGE]
        objects = []
        for name in cores:
            obj = Path(folder) / (name + ".o")
            subprocess.run([*flags, "-x", "c", "-std=c11", "-c", PACKAGE / (name + ".c"), "-o", obj], **options)
            objects.append(obj)

        def run(name, board, args=(), extra=()):
            exe = Path(folder) / (name + (".exe" if os.name == "nt" else ""))
            subprocess.run([*flags, "-std=c++17", "-fno-exceptions", "-fno-rtti", "-nostdinc++", *extra,
                            f"-DNX729J_ADSP={board}", ROOT / f"tests/{name}.cpp", *objects, "-o", exe], **options)
            subprocess.run([exe, *args], timeout=20, **options)
        return run

    def test_socinfo(self):
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            self.compile_host(folder, ())("nx729j_socinfo", 1)

    def test_pdc_mapping(self):
        # The survey mock starts at the resource base. Exercise the actual
        # physical-page alignment and offset recovery separately.
        source = (PACKAGE / "AdspProbe.cpp").read_text(encoding="utf-8")
        start = source.index("struct Window {")
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            (Path(folder) / "NxPdcMap.inc").write_text(
                source[start:source.index("void wr(", start)], encoding="utf-8")
            self.compile_host(folder, ())("nx729j_adsp_pdc_map", 1)

    def test_read_only_cmd_db(self):
        source = (PACKAGE / "AdspProbe.cpp").read_text(encoding="utf-8")
        export = (PACKAGE / "BootDiagExport.c").read_text(encoding="utf-8")
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            pieces = []
            for begin, end in (("bool readCmdDb(", "QcomRpmhResource gLcx,"),
                               ("int nxCheckRail(", "bool nxPreflight("),
                               ("// Ordinary readers use the last report.", "#endif")):
                start = source.index(begin)
                pieces.append(source[start:source.index(end, start)])
            (Path(folder) / "NxInventory.inc").write_text("\n".join(pieces), encoding="utf-8")
            start = export.index("static int nx_battery_db_status SYSCTL_HANDLER_ARGS")
            (Path(folder) / "NxInventorySysctl.inc").write_text(
                export[start:export.index("// Read with", start)], encoding="utf-8")
            run = self.compile_host(folder, ("QcomRpmh",))
            run("nx729j_adsp_inventory", 1, extra=("-Wno-unknown-pragmas", "-Wno-unused-parameter"))

    def test_survey(self):
        source = (PACKAGE / "AdspProbe.cpp").read_text(encoding="utf-8")

        def block(begin, end):
            start = source.index(begin)
            return source[start:source.index(end, start)]

        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            # Use the actual board entry, mode dispatch and survey against
            # synthetic mappings and the production SMEM/SMP2P parsers.
            (Path(folder) / "NxWatchdogRoute.inc").write_text(
                block("// ---- NX729J watchdog route", "\n#endif"), encoding="utf-8")
            parts = (block("uint64_t nxBatteryClock() {", "void nxBatteryStopped()"),
                     block("bool nxIpccStable(", "bool nxIpccExplicit("),
                     block("int allocItem(", "void readCrashReason("),
                     block("// ---- events ----", "void applyClients();"),
                     block("// Runs events until", "// ---- client glue"),
                     block("int survey()", "void service(uint32_t bits);"),
                     block("bool readCmdDb(", "QcomRpmhResource gLcx,"),
                     block("struct Image {", "// init_image with the metadata"),
                     "#if NX729J_ADSP", block("struct NxRead {", "void adspThread("),
                     block("bool nxCanLoad();", "// Stop only authenticated images"),
                     block("int openPair(", "// ---- failure recovery"),
                     block("bool loadFailed(", "bool startGlink()"),
                     block("void adspThread(", "}  // namespace"),
                     block("// Ordinary readers use the last report.", "#endif"),
                     source[source.index('static int launchAdsp('):])
            (Path(folder) / "NxSurvey.inc").write_text("\n".join(parts), encoding="utf-8")
            # Feed the actual online entry to the C++ admission checks. No image,
            # firmware file, account data or live network is needed.
            fixture = runpy.run_path(str(ROOT / "tests/test_nx729j_wifi_image.py"))
            # The kernel checks the menu first, then its compiled-in defaults.
            # Compile the production declaration, including the macOS branch.
            policy = (PACKAGE / "BootWatchdogPolicy.c").read_text(encoding="utf-8")
            begin = policy.index("char PE_builtin_boot_args[]")
            builtin = policy[begin:policy.index(";\n", begin) + 1]
            (Path(folder) / "NxSurveyConstants.inc").write_text(block("enum Stage {", "struct Window"), encoding="utf-8")
            run = self.compile_host(folder, ("QcomSmem", "QcomSmp2p", "QcomRpmh", "QcomMdt", "QcomQmp"))
            r5 = fixture["pack"]["edit_menu"](fixture["r5_source_menu"](), revision=5)
            for native, combined in ((False, False), (True, False), (True, True)):
                with self.subTest(native=native, combined=combined):
                    menu = fixture["pack"]["edit_r5_menu"](r5, battery="online", native_hidpi=native,
                                                           ssh_on_boot=native, keystore=native)
                    entries = tomllib.loads(menu.decode())["entry"]
                    self.assertEqual(entries[4]["id"], "battery")
                    online_args = entries[4]["args"]
                    if native:
                        compact = fixture["pack"]["simple_r5_menu"](
                            r5, online=True, keystore=combined, control_center=combined, two_finger_scroll=combined)
                        desktop, off = tomllib.loads(compact.decode())["entry"]
                        self.assertEqual(off["action"], "shutdown")
                        if combined:
                            self.assertLessEqual(len(desktop["args"]), 1000)
                            for opt in ("offline-key-events=1", "nx-bl=1", "nx-scroll=1",
                                        "enable-jobs=com.openssh.sshd"):
                                self.assertIn(opt, desktop["args"].split())
                        else:
                            self.assertEqual(desktop["args"], online_args)
                        online_args = desktop["args"]
                    args = online_args.split()
                    self.assertIn("adsp=2", args)
                    self.assertIn("nx-panel=4" if native else "nx-panel=3", args)
                    self.assertIn("adsp=0", entries[1]["args"].split())
                    self.assertNotIn("nx-batt-ps=1", args)
                    self.assertFalse(any(arg.startswith("gpu-pool=") for arg in args))
                    (Path(folder) / "OnlineArgs.inc").write_text(
                        f"#define XNU_TARGET_OS_OSX 1\n{builtin}\n#undef XNU_TARGET_OS_OSX\n"
                        f'static const char menuArgs[] = R"nx({online_args})nx";\n', encoding="ascii")
                    run("nx729j_adsp_survey", 1, extra=("-Wno-unused-const-variable",))
                    exe = Path(folder) / ("nx729j_adsp_survey.exe" if os.name == "nt" else "nx729j_adsp_survey")
                    self.assertIn(b"nx-online-v2:gpu-pool\0", exe.read_bytes())

    def test_power(self):
        source = (PACKAGE / "AdspProbe.cpp").read_text(encoding="utf-8")

        def block(begin, end):
            start = source.index(begin)
            return source[start:source.index(end, start)]

        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            parts = ("#if NX729J_ADSP", block("// ---- NX729J watchdog route", "// Waits for an event"),
                     "#if NX729J_ADSP", block("constexpr unsigned kNxTcs =", "// adsp=1 uses only inherited"), "#endif",
                     block("QcomRpmhResource gLcx,", "// ---- secure world calls ----"),
                     block("// ---- events ----", "void applyClients();"),
                     block("// ---- the bring-up ----", "// NX729J reads both images"),
                     "#if NX729J_ADSP", block("static bool nxCheckFinalIrqs(", "bool start()"))
            (Path(folder) / "NxPower.inc").write_text("\n".join(parts), encoding="utf-8")
            (Path(folder) / "NxSurveyConstants.inc").write_text(block("enum Stage {", "struct Window"), encoding="utf-8")
            run = self.compile_host(folder, ("QcomRpmh", "QcomQmp", "QcomSmp2p"))
            gic = runpy.run_path(str(ROOT / "tests/test_nx729j_armcpu_irq.py"))
            (Path(folder) / "Reader.inc").write_bytes(
                b"".join(c for c in gic["insertions"]() if c.startswith(b"// NX729J ")))
            for board in (0, 1):
                with self.subTest(nx729j=board):
                    options = ("-Wno-unused-const-variable",) + (("-DNX_IPCC_PAIR",) if board else ())
                    run("nx729j_adsp_power", board, extra=options)

    def test_carveouts_and_sources(self):
        source = (PACKAGE / "AdspProbe.cpp").read_text(encoding="utf-8")
        start = source.index("int openFirmware(")
        end = source.index("// ---- failure recovery ----", start)
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as folder:
            (Path(folder) / "NxAdspSources.inc").write_text(source[start:end], encoding="utf-8")
            run = self.compile_host(folder, ("FatVolume", "QcomMdt"))
            for board in (0, 1):
                with self.subTest(nx729j=board):
                    modem = os.environ.get("NX729J_ADSP_MODEM")
                    args = [Path(modem).resolve()] if board and modem else []
                    run("nx729j_adsp_host", board, args)
