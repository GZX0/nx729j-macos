"""Exercise the actual XNU powered-hub worker using a deterministic fake kernel."""
import os
import runpy
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
QMP = Path(os.environ.get("NX729J_DWC3", ROOT / "drivers/QcomDwc3/QcomDwc3.cpp")).with_name("QcomQmpUsb3.h")
CXX = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("zig")


@unittest.skipUnless(CXX, "requires a C++17 compiler")
class HostStart(unittest.TestCase):
    def test_worker(self):
        compiler = [CXX, "cc"] if Path(CXX).stem == "zig" else [CXX]
        kit = ROOT / "package"
        source = (kit / "NxHostStart.cpp").read_text(encoding="utf-8")
        # XNU headers and the weak DP callback are supplied by the model.
        source = "\n".join(s for s in source.splitlines()
                           if not s.startswith(("#include <", 'extern "C" bool sheng_dp_is_active(')))
        self.assertEqual(source.count('__asm__ volatile("dsb sy" ::: "memory");'), 1)
        source = source.replace('__asm__ volatile("dsb sy" ::: "memory");', 'barrier();')
        # Keep the real volatile store and its guards. Model xHC side effects
        # even when the written value is unchanged (e.g. a zero doorbell).
        self.assertEqual(source.count('*p=word;'), 1)
        source = source.replace('*p=word;', '*p=word; if (host) xhcWrite(pa,word);')
        source = source.replace('bool permit(uint32_t id,unsigned ma,bool selfPowered) {',
                                'bool permit(uint32_t id,unsigned ma,bool selfPowered) {checkBudget(id,ma,selfPowered);')
        # Run the new AUX worker through the same real aperture and ownership checks.
        # Only the MMIO side effects and return values belong to the sink model.
        self.assertEqual(source.count("if (auto *p=displayRegister(pa)) {"), 1)
        source=source.replace("if (auto *p=displayRegister(pa)) {",
             "if (auto *p=displayRegister(pa)) { if (displayModel) return displayModel->fetch(pa,v);")
        self.assertEqual(source.count("*p=value;"),1)
        source=source.replace("*p=value;", "*p=value; if (displayModel && !displayModel->put(pa,value)) return false;")
        self.assertEqual(source.count("*cell=v;"),1)
        self.assertEqual(source.count("v=*cell;"),1)
        source=source.replace("*cell=v;", "*cell=v; if (!scanModel->dpuWrite(off,v)) return false;")
        source=source.replace("v=*cell;", "v=*cell; if (!scanModel->dpuRead(off,v)) return false;")
        mem=(kit / "NxDpuMemory.h").read_text(encoding="utf-8")
        mem="\n".join(s for s in mem.splitlines() if not s.startswith('extern "C"'))
        mem=mem.replace("!&native_ufs_dpu_map || !&native_ufs_dpu_state", "!native_ufs_dpu_map")
        mem=mem.replace('__asm__ volatile ("dc cvac, %0" :: "r"(ptr+i) : "memory");', "scanClean(ptr+i);")
        mem=mem.replace('__asm__ volatile ("dsb ish" ::: "memory");', "scanSync();")
        self.assertNotIn("__asm__",mem)
        hub = (ROOT / "tests/nx729j_usb_hub.cpp").read_text(encoding="utf-8")
        bus_end = hub.index("\n};", hub.index("struct Bus : WireIo {")) + 3
        controller = hub[hub.index("enum Fault {"):bus_end] + "\n"
        # HostMemory allocation is separately executed in test_nx729j_host_memory.
        # Keep the actual SMMU domain and use the same I/O model as BoardHost.
        domain = (kit / "NxHostDma.h").read_text(encoding="utf-8")
        cutoff = domain.index("#if defined(__APPLE__) && defined(__aarch64__)")
        domain = domain[:cutoff] + "namespace nx_usb::dma { using HostDma=HostDomain<HostWire>; }\n"
        with tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None) as tmp:
            folder = Path(tmp)
            if not QMP.exists():
                # A minimal checkout can still exercise the independent USB2
                # and warm paths. Offset zero is rejected before any write.
                (folder / QMP.name).write_text(
                    "static const struct {unsigned offset,value;} kQmpUsb3Init[165]={};\n")
            (folder / "entry.cpp").write_text(source, encoding="utf-8")
            (folder / "xhc.inc").write_text(controller, encoding="utf-8")
            (folder / "NxHostDma.h").write_text(domain, encoding="utf-8")
            (folder / "NxDpuMemory.h").write_text(mem, encoding="utf-8")
            acm = os.environ.get("NX729J_ACM_SOURCE")
            if acm:
                runpy.run_path(str(ROOT / "scripts/nx729j-acm.py"))["prepare"](Path(acm), folder / "acm")
            exe = folder / ("worker.exe" if os.name == "nt" else "worker")
            subprocess.run([*compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-UNDEBUG",
                            "-fno-exceptions", "-fno-rtti", "-nostdinc++", "-I", folder,
                            "-I", kit, "-I", QMP.parent, "-I", folder / "acm", f"-DWITH_PC={int(bool(acm))}",
                            ROOT / "tests/nx729j_host_start.cpp", "-o", exe],
                           cwd=folder, env=dict(os.environ, TMP=tmp, TEMP=tmp), check=True)
            # A successful SMMU handoff consumes one boot, including all
            # subsequent failure paths. Use a fresh process for each.
            if QMP.exists():
                for mode in ("ss-cold-read-ok", "ss-cold-read-ok-10-mux-reverse", "ss-cold-5", "ss-cold-10-xo-reverse", "ss-cold-mux-10", "ss-cold-mux-reverse",
                             "ss-cold-deny", "ss-cold-change", "ss-cold-xo-timeout", "ss-cold-hid-other",
                             "ss-cold-xo-clockfail", "ss-cold-veto", "ss-cold-takeover", "ss-cold-drop",
                             "ss-cold-brownout", "ss-cold-gatefault-xo", "ss-cold-all-writes"):
                    with self.subTest(mode=mode):
                        subprocess.run([exe, mode], cwd=folder, check=True, timeout=10)
            for mode in ("retry", "store", "unplug", "phy", "geometry", "dp-idle", "audit", "screen",
                         "rp-native", "rp-native-small", "rp-native-screen", "rp-native-quiet",
                         "rp-native-screen-flipped", "rp-native-cold", "rp-native-drop", "rp-native-otg",
                         "rp-native-long", "rp-native-keys-long", "rp-native-small-keys-drop", "rp-native-screen-keys-long",
                         "rp-native-quiet-keys-drop", "rp-native-drain", "rp-native-drop-csc", "rp-native-drop-missing",
                         "rp-native-pd", "rp-native-timeout", "rp-native-owner", "rp-native-smmu",
                         "rp-native-outlets", "rp-native-outlets-screen", "rp-native-outlets-quiet",
                         "rp-native-outlets-screen-flipped", "rp-native-outlets-drop", "rp-native-outlets-otg",
                         "rp-ok", "rp-small", "rp-quiet", "rp-screen", "rp-flipped", "rp-long", "rp-otg", "rp-drop-otg",
                         "rp-drop", "rp-drop-quiet", "rp-drop-screen", "rp-drop-csc", "rp-drop-missing",
                         "rp-deny", "rp-expire", "rp-clock", "rp-smmu", "rp-core", "rp-event", "rp-flip",
                         "rp-route", "rp-pd", "rp-context", "rp-regs", "rp-heat", "rp-clash", "rp-seq",
                         "rp-timeout", "rp-stale", "rp-owner", "rp-late", "rp-lost", "rp-oc", "rp-cold",
                         "pc-net", "pc-net-flip", "pc-net-lock", "pc-ok", "pc-reverse", "pc-fifo", "pc-busy", "pc-flip", "pc-unplug", "pc-unknown",
                         "pc-force", "pc-sm", "pc-tune", "pc-event", "pc-expire", "pc-change", "pc-fault",
                         "pc-lease", "pc-sid", "pc-corrupt", "pc-dma", "pc-cancel", "pc-thermal", "pc-td",
                         "pc-heat", "pc-share", "pc-interleave", "pc-rail", "pc-dead", "pc-claim",
                         "hid-outlets", "dpair-outlets", "pin-c-outlets",
                         "hid-heat", "hid-sensor",
                         "hid-pd-utmi", "hid-pd-utmi-xo", "hid-pd-utmi-running-xo", "hid-pd-utmi-change",
                         "hid-otg-utmi", "hid-otg-utmi-xo", "hid-otg-utmi-running-xo", "hid-otg-utmi-change",
                         "dpair-utmi", "dpair-utmi-xo", "pin-c-utmi", "pin-c-utmi-xo",
                         "dpair-utmi-running", "dpair-utmi-running-xo", "dpair-utmi-change",
                         "dpair-s6g", "dpair-s6g-changed", "dpair-edge", "dpair-repeat", "dpair-vsafe0", "dpair-direction",
                         "dpair", "dpair-pd", "dpair-event", "dpair-old", "dpair-flip", "dpair-after",
                         "pin-c", "pin-c-old", "pin-c-flip", "pin-c-hpd", "pin-c-after", "pin-c-event", "pin-c-pd",
                         "pin-d", "pin-d-changed", "pin-d-utmi", "pin-d-utmi-xo",
                         "ss-read-ok", "ss-read-ok-10", "ss-read-ok-10-slow", "ss-read-ok-10-reverse",
                         "ss-read-ok-ctx32", "ss-read-ok-fatter", "ss-read-ok-10-max", "ss-read-ok-wait",
                         "ss-read-pads", "ss-read-addr", "ss-read-wrongctx", "ss-read-wrongslot",
                         "ss-read-supply", "ss-read-unsafe", "ss-read-compound", "ss-read-empty", "ss-read-two",
                         "ss-read-power", "ss-read-voltage", "ss-read-hang", "ss-read-repeat",
                         "ss-read-10-asym", "ss-read-10-sid", "ss-read-10-x2", "ss-read-disc", "ss-read-uasp",
                         "ss-read-budget", "ss-read-stream", "ss-read-maxep", "ss-read-childbos", "ss-read-overcurrent",
                         "ss-read-unplug", "ss-read-nocap", "ss-read-short", "ss-read-residue", "ss-read-pipe",
                         "ss-read-previous", "ss-read-line", "ss-read-hot", "ss-read-tag", "ss-read-timeout",
                         "ss-read-stale", "ss-read-badfile",
                         "ss-hid-other", "ss-refuse", "ss-5", "ss-10", "ss-reverse", "ss-drop", "ss-mismatch",
                         "ss-descriptor", "ss-speed", "ss-cap", "ss-bos-prefix", "ss-bos-rate", "ss-bos-short", "ss-bos-change",
                         "aux-chart", "aux-chart-no-frame", "aux-chart-irq", "aux-irq", "aux-irq-lost",
                         "aux-rbr-split-hbr", "aux-chart-split-hbr-reverse-irq",
                         "aux-scan-split-hbr", "aux-scan-split-hbr-utmi-reverse-irq",
                         "aux-desk-split-hbr", "aux-desk-split-reverse-irq-hbr",
                         "aux-desk-dock-native-utmi","aux-desk-dock-native-utmi-reverse-small",
                         "aux-desk-dock-native-utmi-split","aux-desk-dock-native-utmi-xo-split-hbr-reverse-small",
                         "aux-desk-dock-native-utmi-split-hbr-pulse","aux-desk-dock-native-utmi-pulse-race",
                         "aux-desk-dock-native-utmi-vacant-unpowered","aux-desk-dock-native-utmi-used",
                         "aux-desk-dock-native-utmi-contract","aux-desk-dock-native-utmi-busy",
                         "aux-desk-dock-native-utmi-irqafter","aux-desk-dock-native-utmi-heat",
                         "aux-desk-dock-native-utmi-xclock","aux-desk-dock-native-utmi-xowner",
                         "aux-desk-dock-native-utmi-loss","aux-desk-dock-native-utmi-no-latch",
                         "aux-desk-dock-utmi-split-hbr", "aux-desk-dock-utmi-xo-split-hbr-reverse-small",
                         "aux-desk-dock-utmi-vacant-arrive-split-hbr-reverse-small",
                         "aux-desk-dock-utmi-pulse-xo-split-hbr-reverse-small",
                         "aux-scan", "aux-scan-utmi", "aux-scan-irq", "aux-scan-reverse", "aux-scan-split",
                         "aux-desk", "aux-desk-reverse-split-irq","aux-desk-advance","aux-desk-warm-utmi-xo",
                         "aux-desk-contract","aux-desk-stale","aux-desk-event","aux-desk-attach",
                         "aux-desk-expired","aux-desk-lease","aux-desk-loss","aux-desk-proof",
                         "aux-desk-heat","aux-desk-pin","aux-desk-sink","aux-desk-no-latch",
                         "aux-desk-notify","aux-desk-reject",
                         "aux-desk-park-launch","aux-desk-park-utmi-split-reverse-launch-small",
                         "aux-desk-park-reverse","aux-desk-park-utmi","aux-desk-park-irq",
                         "aux-desk-park-deny-owner","aux-desk-park-deny-video","aux-desk-park-deny-busy",
                         "aux-desk-park-deny-power","aux-desk-park-deny-mode","aux-desk-park-deny-sleep",
                         "aux-desk-park-pair","aux-desk-park-event","aux-desk-park-contract",
                         "aux-desk-park-other","aux-desk-park-gate","aux-desk-park-loss",
                         "aux-desk-dock-utmi","aux-desk-dock-utmi-xo-split-reverse-small",
                         "aux-desk-dock-utmi-swap","aux-desk-dock-utmi-swap-xo-split-reverse-small",
                         "aux-desk-dock-utmi-pulse","aux-desk-dock-utmi-pulse-xo-split-reverse-small",
                         "aux-desk-dock-utmi-pulse-race","aux-desk-dock-utmi-pulse-vector",
                         "aux-desk-dock-utmi-vacant-long","aux-desk-dock-utmi-vacant-arrive",
                         "aux-desk-dock-utmi-vacant-arrive-xo-split-reverse-small","aux-desk-dock-utmi-vacant-unpowered",
                         "aux-desk-dock-utmi-warm-mixed","aux-desk-dock-utmi-irq",
                         "aux-desk-dock-deny","aux-desk-dock-warm-deny","aux-desk-dock-utmi-xo-live-deny",
                         "aux-desk-dock-utmi-change","aux-desk-dock-utmi-lease","aux-desk-dock-utmi-stale",
                         "aux-desk-dock-utmi-event","aux-desk-dock-utmi-contract","aux-desk-dock-utmi-expired",
                         "aux-desk-dock-utmi-attach","aux-desk-dock-utmi-proof","aux-desk-dock-utmi-loss",
                         "aux-desk-dock-utmi-reject","aux-desk-dock-utmi-no-latch","aux-desk-dock-utmi-notify",
                         "aux-desk-dock-utmi-sink","aux-desk-dock-utmi-heat","aux-desk-dock-utmi-pin",
                         "aux-desk-dock-utmi-context","aux-desk-dock-utmi-xowner","aux-desk-dock-utmi-xport",
                         "aux-desk-dock-utmi-xid","aux-desk-dock-utmi-xlink","aux-desk-dock-utmi-xclock",
                         "aux-scan-split-utmi-warm-xo-reverse", "aux-scan-reverse-split-irq",
                         "aux-scan-no-clock", "aux-scan-conflict", "aux-scan-no-provider", "aux-scan-stale",
                         "aux-scan-missing", "aux-scan-handoff", "aux-scan-heat", "aux-scan-midheat",
                         "aux-scan-pin", "aux-scan-drop-frame", "aux-scan-underrun", "aux-scan-advance",
                         *(f"aux-scan-fault{i}" for i in range(1,9)),
                         "aux-chain", "aux-rbr-irq-first", "aux-rbr-irq-second",
                         "aux-rbr", "aux-rbr-busy", "aux-rbr-noeq", "aux-rbr-reverse",
                         "aux-cold", "aux-warm", "aux-reverse", "aux-drop", "aux-nack",
                         "aux-utmi", "aux-utmi-xo", "aux-utmi-warm", "aux-utmi-warm-xo-live",
                         "aux-rbr-utmi", "aux-chart-utmi-xo", "aux-utmi-changed",
                         "aux-split", "aux-rbr-split-irq", "aux-rbr-split-reverse", "aux-chart-split",
                         "aux-chart-split-utmi-warm-xo-reverse", "aux-chart-split-irq-reverse",
                         "aux-split-warm-deny", "aux-split-utmi-warm-deny-live",
                         "aux-utmi-deny-scratch", "aux-utmi-deny-divider", "aux-utmi-deny-active",
                         "aux-utmi-deny-live", "aux-utmi-deny-live-xo",
                         "aux-advance", "aux-advance-utmi", "aux-advance-caps", "aux-advance-fail",
                         "aux-rail", "aux-old", "aux-missing", "aux-contract", "aux-event",
                         "hub", "hub-dp-idle", "hub-changed", "hub-hpd", "hid-otg", "hid-flip", "hid-pd"):
                with self.subTest(mode=mode):
                    # The 32-second idle monitor replay runs ~1,900 frame
                    # callbacks alongside the full hub and DMA models.
                    limit = 45 if mode.endswith("-vacant-long") else 10
                    subprocess.run([exe, mode], cwd=folder, check=True, timeout=limit)
