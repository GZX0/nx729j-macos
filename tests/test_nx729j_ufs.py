"""Host checks for the NX729J menu and persistent Data boundary. No device I/O."""
import hashlib
import mmap
from pathlib import Path
import runpy
import struct
import tempfile
import tomllib
import unittest
import zlib
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
storage = runpy.run_path(str(ROOT / "scripts/check-nx729j-storage.py"))

# nx729j-ufs-report.py accepts only the boot image from run 51297977621.
# Its first entry predates the WCN power experiment in board.toml. Exercise
# the actual input (including the flags boot_args must remove or override).
UFS_ARGS = (
    "-v serial=3 debug=0x14e kt_fixed_zones=120 -no_slto_panic use_contiguous_hint=0 "
    "native-source-storage=1 native-ufs-root=1 offline-mobile-graphics-load=1 "
    "offline-mobile-graphics-client=1 offline-legacy-register=1 offline-legacy-gop=1 "
    "offline-legacy-unit-scale=2 offline-legacy-pm=1 offline-legacy-validate=1 "
    "offline-legacy-transfer=1 offline-legacy-phase=4 offline-key-events=1 aks=1 aks-sls=3 "
    "aks-data-identity=2 aks-keybag=1 offline-hid-input=1 offline-hid-home=1 touch=0 "
    "touch-hid=0 touch-split=0 buttons=0 keyboard=1 log=1 smp=1 armcpu-spi-ipi=1 "
    "armcpu-self-ipi=1 data-persist=2 backlight=0 cpufreq=0 dpu-scanout=0 dpu-ubwc=0 "
    "dpu-vblank=0 no-lc=1 vsync=120 vsync-fixed=1 usb=1 adsp=0 audio=0 wifi=0 "
    "apfs-boot-shim=1 ethernet=1 bluetooth=0 awdl=0 als=0 fb-half=0 gpu-power=0 "
    "gpu-metal=0 fb-gpu=0 fb-bgra=1 gpu-dcvs=0 gpu-addon=1 timebase-hz=24000000 "
    "ca-triple-buffer=1 uefi-watchdog=1 vm_compression_limit=163840 ci-mps=0 fingerprint=0"
)


def board():
    return tomllib.loads((ROOT / "board.toml").read_text())


class Geometry(unittest.TestCase):
    def test_bind_existing_uuid(self):
        bind = runpy.run_path(str(ROOT / "scripts/nx729j-kernel.py"))["bind"]
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / ".config"
            field = 'CONFIG_XNU_OWNER_DATA_VOLUME_UUID="old"\n'
            identity = "AB123456-1111-2222-3333-444455556666"
            for text in ("", field * 2):
                path.write_text(text)
                with self.assertRaises(ValueError):
                    bind(path, identity)
                self.assertEqual(path.read_text(), text)
            path.write_text(field)
            for invalid in (None, "", identity.lower(), "0" * 32, "bad"):
                with self.assertRaises(ValueError):
                    bind(path, invalid)
            bind(path, identity)
            self.assertEqual(path.read_text(), field.replace("old", identity))

    def test_header_bitmap_and_guard(self):
        spec = board()
        size = 192 * 2**30 + (1 + 1536) * 4096
        self.assertEqual(storage["store_bytes"](192), size)
        total = storage["root_size"]() + 1024 * 4096 + size + 2**30
        partition = spec["userdata"]
        partition["last_lba"] = partition["first_lba"] + total // 4096 - 1
        self.assertEqual(storage["layout"](spec, 192)[2], 0)
        partition["last_lba"] -= 1
        with self.assertRaisesRegex(ValueError, "4096 bytes"):
            storage["layout"](spec, 192)


class Menus(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tools = runpy.run_path(str(ROOT / "scripts/nx729j-ufs-report.py"))
        cls.raw = ('''[[entry]]
id = "xnu"
title = "macOS 27.3 - UFS"
path = "Payloads/kernel.macho"
initrd = "Payloads/scratch-data.img"
args = "''' + UFS_ARGS + '"').encode().ljust(2552)

    def entries(self, builder):
        result = self.tools[builder](self.raw, None, False, False)
        self.assertEqual(len(result), len(self.raw))
        config = tomllib.loads(result.decode())
        self.assertEqual(config["boot"], dict(timeout=-1, default="shutdown", fallback_timeout=120))
        self.assertEqual(config["entry"][-1]["action"], "shutdown")
        self.assertNotIn(b"data-reset", result)
        return [set(e["args"].split()) for e in config["entry"][:-1]]

    def test_reports(self):
        entries = self.entries("menu")
        for args, level in zip(entries, (11, 12, 7), strict=True):
            self.assertTrue({"log=0", "data-persist=0", f"native-ufs-probe={level}"} <= args)

    def test_console(self):
        normal, early, late = self.entries("console_menu")
        self.assertFalse(any(a.startswith("native-ufs-probe") for a in normal))
        self.assertTrue({"smp=0", "usb=0", "data-persist=2", "apfs-boot-shim=1"} <= normal)
        for args in (normal, early, late):
            self.assertTrue({"vc-text=1", "native-ufs-wb=0", "native-ufs-coherent=0",
                             "board-clock=0", "log=0"} <= args)
        for args, delay in ((early, 3), (late, 12)):
            self.assertTrue({"data-persist=0", "native-ufs-probe=13",
                             f"native-ufs-stats-delay={delay}"} <= args)

    def test_usb_hs_preflight_menu_is_read_only(self):
        result = self.tools["console_menu"](self.raw, None, False, False,
                                             nx_usb_preflight=True)
        entries = tomllib.loads(result.decode())["entry"]
        self.assertEqual(entries[0]["title"], "macOS - USB HS preflight")
        args = set(entries[0]["args"].split())
        self.assertTrue({"nx-acm-preflight=1", "nx-kiwi=0", "wifi=0", "usb=0",
                         "native-ufs-root=1", "data-persist=2"} <= args)
        self.assertFalse(any(a.startswith(("nx-acm=", "nx-acm-early=", "nx-rails=", "nx-wcn-power="))
                             for a in args))
        self.assertEqual(entries[-1]["action"], "shutdown")

    def test_short_fat_extent(self):
        with self.assertRaisesRegex(ValueError, "menu needs"):
            self.tools["console_menu"](self.raw.rstrip(), None, False, False)

    def test_install_confirms_only_second_entry(self):
        result = self.tools["console_menu"](self.raw, None, False, False, install=True)
        normal, install, power = tomllib.loads(result.decode())["entry"]
        # Exact 981-byte normal arguments shared by the verified console and
        # install images. The reset switch must remain outside this string.
        self.assertEqual(hashlib.sha256(normal["args"].encode()).hexdigest(),
                         "ebe8b57a0c101696996211e5e574fccf209b24350cf46f4fd2eac40f419ebabc")
        self.assertTrue({"wifi=0", "adsp=0", "usb=0", "data-persist=2", "log=0"} <= set(normal["args"].split()))
        self.assertEqual(normal["args"], install["args"])
        self.assertNotIn("confirm_args", normal)
        self.assertEqual(result.count(b"data-reset"), 1)
        self.assertTrue(install["confirm"])
        self.assertEqual(install["confirm_args"], ["data-reset=1"])
        self.assertEqual(power["action"], "shutdown")

    def test_write_modes(self):
        result = self.tools["console_menu"](self.raw, None, False, False, trace=True)
        direct, cached, power = tomllib.loads(result.decode())["entry"]
        self.assertNotIn(b"data-reset", result)
        self.assertNotIn(b"native-ufs-probe", result)
        self.assertIn("exec-log=1", direct["args"].split())
        self.assertIn("data-fua=1", direct["args"].split())
        self.assertEqual(direct["args"].replace("data-fua=1", "data-fua=0"), cached["args"])
        self.assertEqual(power["action"], "shutdown")

    def test_minimal_addon_menu(self):
        result = self.tools["console_menu"](self.raw, None, False, False, shim=True)
        self.assertNotIn(b"data-reset", result)
        for entry in tomllib.loads(result.decode())["entry"][:2]:
            args = entry["args"].split()
            self.assertTrue({"gpu-addon=0", "apfs-boot-shim=1", "exec-log=1", "data-persist=2"} <= set(args))
            self.assertLessEqual(len(entry["args"].encode()), 1000)

    def test_snapshot_has_separate_smp_boot(self):
        result = self.tools["console_menu"](self.raw, None, False, False, shim=True, snapshot=True)
        probe, normal, power = tomllib.loads(result.decode())["entry"]
        self.assertNotIn(b"data-reset", result)
        self.assertTrue({"native-ufs-probe=13", "native-ufs-stats-delay=6",
                         "data-persist=2", "smp=0"} <= set(probe["args"].split()))
        self.assertNotIn("native-ufs-probe", normal["args"])
        self.assertIn("smp=1", normal["args"].split())
        self.assertEqual(power["action"], "shutdown")

    def test_timer_comparison_preserves_launchd_boot(self):
        make = self.tools["console_menu"]
        old = tomllib.loads(make(self.raw, None, False, False, shim=True, snapshot=True).decode())
        result = make(self.raw, None, False, False, shim=True, timing=True)
        firmware, inherited, power = tomllib.loads(result.decode())["entry"]
        self.assertEqual(old["entry"][1]["args"], inherited["args"])
        self.assertIn("uefi-watchdog=0", firmware["args"].split())
        self.assertEqual(firmware["args"].replace("uefi-watchdog=0", "uefi-watchdog=1"), inherited["args"])
        for arg in (b"autoreset", b"data-reset", b"native-ufs-probe"):
            self.assertNotIn(arg, result)
        self.assertEqual(power["action"], "shutdown")

    def test_memory_window(self):
        make = self.tools["console_menu"]
        reference = tomllib.loads(make(self.raw, None, False, False, shim=True, snapshot=True).decode())
        result = make(self.raw, None, False, False, shim=True, window=True)
        main, quiet, power = tomllib.loads(result.decode())["entry"]
        self.assertEqual(main["args"], reference["entry"][1]["args"] + " memory-outside=0")
        self.assertEqual(quiet["args"], main["args"].replace("vc-text=1", "vc-text=0")
                         .replace("exec-log=1", "exec-log=0"))
        self.assertNotIn(b"data-reset", result)
        self.assertNotIn(b"native-ufs-probe", result)
        self.assertEqual(power["action"], "shutdown")

    def test_watchdog_preserves_smp_control(self):
        make = self.tools["console_menu"]
        original = make(self.raw, None, False, False, shim=True, window=True)
        baseline = tomllib.loads(original.decode())["entry"][0]["args"]
        result = make(self.raw, None, False, False, shim=True, window=True, watchdog=True)
        cfg = tomllib.loads(result.decode())
        trace, control, power = cfg["entry"]
        self.assertEqual(cfg["boot"]["default"], "shutdown")
        self.assertEqual(cfg["boot"]["timeout"], -1)
        self.assertEqual(trace["args"], baseline + " nx-wdt=1")
        self.assertEqual(control["args"], baseline)
        self.assertLessEqual(len(trace["args"].encode()), 1000)
        self.assertTrue({"uefi-watchdog=1", "vc-text=1", "data-persist=2", "log=0"} <= set(baseline.split()))
        self.assertEqual(power["action"], "shutdown")
        for forbidden in (b"data-reset", b"autoreset", b"native-ufs-probe"):
            self.assertNotIn(forbidden, result)

    def test_irq_menu_keeps_watchdog_and_only_one_experiment_per_entry(self):
        make = self.tools["console_menu"]
        baseline = make(self.raw, None, False, False, shim=True, window=True, watchdog=True)
        args = set(tomllib.loads(baseline.decode())["entry"][0]["args"].split())
        result = make(self.raw, None, False, False, shim=True, window=True, watchdog=True, irq=True)
        first, second, power = tomllib.loads(result.decode())["entry"]
        for e, change in ((first, "armcpu-spi-cpu=0"), (second, "native-ufs-wait=0")):
            self.assertEqual(set(e["args"].split()), (args - {"touch-split=0", "touch-hid=0"}) | {change})
        self.assertEqual(power["action"], "shutdown")
        self.assertNotIn(b"data-reset", result)

    def test_progress_control_only_switches_user_time_reads(self):
        make = self.tools["console_menu"]
        result = make(self.raw, None, False, False, shim=True, window=True, watchdog=True, progress=True)
        first, second, power = tomllib.loads(result.decode())["entry"]
        self.assertEqual(second["args"], first["args"] + " timebase-user=0")
        self.assertLessEqual(len(second["args"]), 1000)
        self.assertTrue({"nx-run=1", "nx-wdt=1", "timebase-hz=24000000", "data-fua=1",
                         "data-persist=2", "log=0", "smp=1"} <= set(first["args"].split()))
        self.assertEqual(power["action"], "shutdown")
        for arg in (b"data-reset", b"autoreset", b"native-ufs-probe", b"armcpu-spi-cpu", b"native-ufs-wait"):
            self.assertNotIn(arg, result)
        with self.assertRaises(ValueError):
            make(self.raw, None, False, False, shim=True, window=True, watchdog=True, irq=True, progress=True)

    def test_pe_log_only_changes_log_switch_in_second_entry(self):
        make = self.tools["console_menu"]
        options = dict(shim=True, window=True, watchdog=True, progress=True)
        original = make(self.raw, None, False, False, **options)
        result = make(self.raw, None, False, False, pe_log=True, **options)
        cfg = tomllib.loads(result.decode())
        base, recorded, power = cfg["entry"]
        self.assertEqual(base, tomllib.loads(original.decode())["entry"][0])
        self.assertEqual(cfg["boot"]["timeout"], -1)
        self.assertEqual(cfg["boot"]["default"], power["id"])
        self.assertEqual(power["action"], "shutdown")
        self.assertEqual(recorded["args"].split(), [
            "log=1" if a == "log=0" else a for a in base["args"].split()])
        self.assertIn("log=1", recorded["args"].split())
        for forbidden in (b"log-reserve", b"autoreset", b"data-reset", b"diag=1"):
            self.assertNotIn(forbidden, result)

    def test_single_core_changes_only_the_recorded_smp_switch_and_title(self):
        make = self.tools["console_menu"]
        opts = dict(shim=True, window=True, watchdog=True, progress=True, pe_log=True)
        with self.assertRaises(ValueError):
            make(self.raw, None, False, False, single=True, **opts)
        control = tomllib.loads(make(self.raw, None, False, False, burst=True, **opts).decode())
        record = control["entry"][1]
        self.assertIn("smp=1", record["args"].split())
        record["args"] = record["args"].replace("smp=1", "smp=0")
        record["title"] = "macOS - 250ms single CPU"
        result = make(self.raw, None, False, False, burst=True, single=True, **opts)
        self.assertEqual(control, tomllib.loads(result.decode()))

    def test_pre_mount_wait_is_bounded_and_only_in_manual_record_entry(self):
        make = self.tools["console_menu"]
        opts = dict(shim=True, window=True, watchdog=True, progress=True, pe_log=True)
        with self.assertRaises(ValueError):
            make(self.raw, None, False, False, wait=True, **opts)
        with self.assertRaises(ValueError):
            make(self.raw, None, False, False, wait=True, burst=True, single=True, **opts)
        control = tomllib.loads(make(self.raw, None, False, False, burst=True, **opts).decode())
        record = control["entry"][1]
        record["args"] += " nx-wait=8"
        record["title"] = "macOS - wait 8s then boot"
        result = make(self.raw, None, False, False, burst=True, wait=True, **opts)
        self.assertEqual(control, tomllib.loads(result.decode()))
        self.assertEqual(result.count(b"nx-wait="), 1)
        self.assertLessEqual(len(record["args"].encode()), 1000)

    def test_display_fallback_does_not_change_wait_or_control(self):
        make = self.tools["console_menu"]
        opts = dict(shim=True, window=True, watchdog=True, progress=True, pe_log=True)
        for extra in ({}, {"burst": True, "wait": True}, {"burst": True, "single": True}):
            with self.assertRaises(ValueError):
                make(self.raw, None, False, False, panel=True, **opts, **extra)
        control = tomllib.loads(make(self.raw, None, False, False, burst=True, **opts).decode())
        record = control["entry"][1]
        record["args"] += " nx-panel=1"
        record["title"] = "macOS - AppleDisplay log"
        result = make(self.raw, None, False, False, burst=True, panel=True, **opts)
        self.assertEqual(control, tomllib.loads(result.decode()))
        self.assertEqual(result.count(b"nx-panel="), 1)
        self.assertLessEqual(len(record["args"].encode()), 1000)

    def test_no_display_only_changes_legacy_registration(self):
        make = self.tools["console_menu"]
        opts = dict(shim=True, window=True, watchdog=True, progress=True, pe_log=True, burst=True)
        for other in ("panel", "wait", "single"):
            with self.assertRaises(ValueError):
                make(self.raw, None, False, False, no_display=True, **opts, **{other: True})
        control = tomllib.loads(make(self.raw, None, False, False, **opts).decode())
        record = control["entry"][1]
        record["args"] = record["args"].replace("offline-legacy-register=1", "offline-legacy-register=0")
        record["title"] = "macOS - text only log"
        result = make(self.raw, None, False, False, no_display=True, **opts)
        self.assertEqual(control, tomllib.loads(result.decode()))
        self.assertIn("vc-text=1", record["args"].split())
        self.assertEqual(result.count(b"offline-legacy-register=0"), 1)

    def test_no_camera_keeps_panel_and_disables_worker_in_both_entries(self):
        make = self.tools["console_menu"]
        opts = dict(shim=True, window=True, watchdog=True, progress=True, pe_log=True, burst=True)
        with self.assertRaises(ValueError):
            make(self.raw, None, False, False, no_camera=True, **opts)
        opts["panel"] = True
        for other in ("no_display", "wait", "single"):
            with self.assertRaises(ValueError):
                make(self.raw, None, False, False, no_camera=True, **opts, **{other: True})
        expected = tomllib.loads(make(self.raw, None, False, False, **opts).decode())
        normal, record, _ = expected["entry"]
        normal.update(title="macOS - no camera", args=normal["args"] + " nx-panel=1 cam=0")
        record.update(title="macOS - no camera log", args=record["args"] + " cam=0")
        result = make(self.raw, None, False, False, no_camera=True, **opts)
        self.assertEqual(expected, tomllib.loads(result.decode()))
        for entry, log in ((normal, "log=0"), (record, "log=1")):
            self.assertLessEqual(len(entry["args"].encode()), 1000)
            self.assertTrue({log, "cam=0", "nx-panel=1", "data-persist=2"} <= set(entry["args"].split()))
        self.assertNotIn(b"data-reset", result)

    def test_timesync_only_enables_ethernet_for_the_clock(self):
        make = self.tools["console_menu"]
        opts = dict(shim=True, window=True, watchdog=True, progress=True, pe_log=True, burst=True, panel=True)
        with self.assertRaises(ValueError):
            make(self.raw, None, False, False, timesync=True, **opts)
        opts["no_camera"] = True
        expected = tomllib.loads(make(self.raw, None, False, False, **opts).decode())
        for entry in expected["entry"][:2]:
            entry["title"] = entry["title"].replace("no camera", "TimeSync")
            entry["args"] = entry["args"].replace("ethernet=0", "ethernet=1")
            self.assertTrue({"ethernet=1", "cam=0", "usb=0", "wifi=0", "awdl=0"} <= set(entry["args"].split()))
        result = make(self.raw, None, False, False, timesync=True, **opts)
        self.assertEqual(expected, tomllib.loads(result.decode()))

    def test_metal_retains_gop_and_existing_data(self):
        make = self.tools["console_menu"]
        opts = dict(shim=True, window=True, watchdog=True, progress=True, pe_log=True,
                    burst=True, panel=True, no_camera=True)
        with self.assertRaises(ValueError):
            make(self.raw, None, False, False, metal=True, **opts)
        opts["timesync"] = True
        expected = tomllib.loads(make(self.raw, None, False, False, **opts).decode())
        for entry in expected["entry"][:2]:
            entry["title"] = entry["title"].replace("TimeSync", "Adreno 740")
            for key, value in (("gpu-addon", 1), ("gpu-power", 9), ("gpu-metal", 1)):
                entry["args"] = entry["args"].replace(key + "=0", f"{key}={value}")
            self.assertTrue({"cam=0", "nx-panel=1", "ethernet=1", "gpu-power=9", "gpu-metal=1",
                             "gpu-addon=1", "fb-gpu=0", "dpu-scanout=0", "gpu-dcvs=0",
                             "data-persist=2", "apfs-boot-shim=1"} <= set(entry["args"].split()))
        result = make(self.raw, None, False, False, metal=True, **opts)
        self.assertEqual(expected, tomllib.loads(result.decode()))
        self.assertNotIn(b"data-reset", result)
        with self.assertRaises(ValueError):
            make(self.raw.replace(b"fb-gpu=0", b"fb-gpu=1"), None, False, False, metal=True, **opts)

    def test_one_ring_keeps_metal_disables_preemption_and_quiets_exec(self):
        make = self.tools["console_menu"]
        opts = dict(shim=True, window=True, watchdog=True, progress=True, pe_log=True,
                    burst=True, panel=True, no_camera=True, timesync=True)
        with self.assertRaises(ValueError):
            make(self.raw, None, False, False, one_ring=True, **opts)
        opts["metal"] = True
        expected = tomllib.loads(make(self.raw, None, False, False, **opts).decode())
        for entry in expected["entry"][:2]:
            entry["title"] = entry["title"].replace("Adreno 740", "GPU one ring")
            tokens = entry["args"].split()
            tokens.remove("exec-log=1")
            tokens.remove("gpu-dcvs=0")
            tokens.insert(-2, "gpu-preempt=0")
            entry["args"] = " ".join(tokens)
        result = make(self.raw, None, False, False, one_ring=True, **opts)
        self.assertEqual(expected, tomllib.loads(result.decode()))
        self.assertNotIn(b"data-reset", result)

    def test_cpu_tables_retains_per_process_mode_and_disables_awdl(self):
        make = self.tools["console_menu"]
        opts = dict(shim=True, window=True, watchdog=True, progress=True, pe_log=True,
                    burst=True, panel=True, no_camera=True, timesync=True, metal=True)
        with self.assertRaises(ValueError):
            make(self.raw, None, False, False, cpu_tables=True, **opts)
        opts["one_ring"] = True
        expected = tomllib.loads(make(self.raw, None, False, False, **opts).decode())
        for entry in expected["entry"][:2]:
            entry["title"] = entry["title"].replace("GPU one ring", "CPU tables")
            entry["args"] = entry["args"].replace("awdl=0 ", "").replace("nx-panel=1", "gpu-ttbr=1 nx-panel=1")
        result = make(self.raw, None, False, False, cpu_tables=True, **opts)
        self.assertEqual(expected, tomllib.loads(result.decode()))
        self.assertEqual(result.count(b"gpu-ttbr=1"), 2)
        self.assertNotIn(b"awdl=1", result)

    def test_nx_gpu_records_separate_groups_only_on_request(self):
        make = self.tools["console_menu"]
        opts = dict(shim=True, window=True, watchdog=True, progress=True, pe_log=True,
                    burst=True, panel=True, no_camera=True, timesync=True, metal=True)
        with self.assertRaises(ValueError):
            make(self.raw, None, False, False, nx_gpu=True, **opts)
        opts["one_ring"] = True
        with self.assertRaises(ValueError):
            make(self.raw, None, False, False, nx_gpu=True, cpu_tables=True, **opts)
        expected = tomllib.loads(make(self.raw, None, False, False, **opts).decode())
        for entry in expected["entry"][:2]:
            entry["title"] = entry["title"].replace("GPU one ring", "NX729J GPU")
            tokens = entry["args"].split()
            for option in ("awdl=0", "bluetooth=0", "fingerprint=0"):
                tokens.remove(option)
            if entry["id"] == "record":
                tokens[-2:-2] = ["log-gpu=1", "log-display=1", "log-sys=1"]
            entry["args"] = " ".join(tokens)
        result = make(self.raw, None, False, False, nx_gpu=True, **opts)
        self.assertEqual(expected, tomllib.loads(result.decode()))
        self.assertNotIn(b"data-reset", result)
        self.assertEqual(result.count(b"cam=0"), 2)

    def test_touch_changes_only_the_logging_entry(self):
        make = self.tools["console_menu"]
        opts = dict(shim=True, window=True, watchdog=True, progress=True, pe_log=True,
                    burst=True, panel=True, no_camera=True, timesync=True, metal=True, one_ring=True)
        with self.assertRaises(ValueError):
            make(self.raw, None, False, False, nx_touch=True, **opts)
        opts["nx_gpu"] = True
        expected = tomllib.loads(make(self.raw, None, False, False, **opts).decode())
        entry = expected["entry"][1]
        entry["title"] = "macOS - GT9916R log"
        entry["args"] = entry["args"].replace("touch=0", "nx-touch=1")
        result = tomllib.loads(make(self.raw, None, False, False, nx_touch=True, **opts).decode())
        self.assertEqual(expected, result)
        self.assertLessEqual(len(entry["args"].encode()), 1000)
        self.assertTrue({"log=1", "log-sys=1", "nx-touch=1", "cam=0", "usb=0", "gpu-power=9",
                         "gpu-preempt=0", "data-persist=2"} <= set(entry["args"].split()))
        self.assertFalse(any(t.startswith(("touch=", "data-reset=", "autoreset=")) for t in entry["args"].split()))

    def test_screen_changes_only_touch_modes_and_titles(self):
        make = self.tools["console_menu"]
        opts = dict(shim=True, window=True, watchdog=True, progress=True, pe_log=True,
                    burst=True, panel=True, no_camera=True, timesync=True, metal=True, one_ring=True, nx_gpu=True)
        with self.assertRaises(ValueError):
            make(self.raw, None, False, False, nx_screen=True, **opts)
        opts["nx_touch"] = True
        with self.assertRaises(ValueError):
            make(self.raw, None, False, False, nx_screen=True, nx_wcn=True, **opts)
        expected = tomllib.loads(make(self.raw, None, False, False, **opts).decode())
        normal, record, _ = expected["entry"]
        normal["title"] = "macOS - touchpad"
        normal["args"] = normal["args"].replace("touch=0", "nx-touch=1")
        record["title"] = "macOS - direct touch log"
        record["args"] = record["args"].replace("nx-touch=1", "nx-touch=2")
        menu = make(self.raw, None, False, False, nx_screen=True, **opts)
        self.assertEqual(len(menu), len(self.raw))
        self.assertEqual(tomllib.loads(menu.decode()), expected)
        for index, entry in enumerate((normal, record)):
            tokens = entry["args"].split()
            self.assertEqual([t for t in tokens if t.startswith(("touch=", "nx-touch="))], [f"nx-touch={index+1}"])
            self.assertIn(f"log={index}", tokens)
            self.assertLessEqual(len(entry["args"].encode()), 1000)

    def test_side_keys_only_in_the_logged_direct_touch_entry(self):
        make = self.tools["console_menu"]
        opts = dict(shim=True, window=True, watchdog=True, progress=True, pe_log=True, burst=True,
                    panel=True, no_camera=True, timesync=True, metal=True, one_ring=True, nx_gpu=True, nx_touch=True)
        with self.assertRaises(ValueError):
            make(self.raw, None, False, False, nx_keys=True, **opts)
        opts["nx_screen"] = True
        with self.assertRaises(ValueError):
            make(self.raw, None, False, False, nx_keys=True, nx_wcn=True, **opts)
        for invalid in (b"buttons=1", b"buttons=2", b"no-buttons=0"):
            with self.subTest(invalid=invalid), self.assertRaisesRegex(ValueError, "side key baseline"):
                make(self.raw.replace(b"buttons=0", invalid), None, False, False, nx_keys=True, **opts)
        expected = tomllib.loads(make(self.raw, None, False, False, **opts).decode())
        normal, record, _ = expected["entry"]
        normal["title"] = "macOS - direct touch"
        normal["args"] = normal["args"].replace("nx-touch=1", "nx-touch=2")
        record["title"] = "macOS - touch and keys log"
        record["args"] = record["args"].replace("buttons=0", "buttons=2")
        menu = make(self.raw, None, False, False, nx_keys=True, **opts)
        self.assertEqual(len(menu), len(self.raw))
        self.assertEqual(tomllib.loads(menu.decode()), expected)
        for index, entry in enumerate((normal, record)):
            tokens = entry["args"].split()
            self.assertTrue({"nx-touch=2", f"buttons={2*index}", f"log={index}"} <= set(tokens))
            self.assertLessEqual(len(entry["args"].encode()), 1000)

    def test_fence_changes_only_panel_mode_besides_logging(self):
        make = self.tools["console_menu"]
        opts = dict(shim=True, window=True, watchdog=True, progress=True, pe_log=True, burst=True,
                    panel=True, no_camera=True, timesync=True, metal=True, one_ring=True, nx_gpu=True,
                    nx_touch=True, nx_screen=True)
        with self.assertRaisesRegex(ValueError, "side key profile"):
            make(self.raw, None, False, False, nx_fence=True, **opts)
        opts["nx_keys"] = True
        with self.assertRaises(ValueError):
            make(self.raw, None, False, False, nx_fence=True, nx_wcn=True, **opts)
        expected = tomllib.loads(make(self.raw, None, False, False, **opts).decode())
        normal, record, _ = expected["entry"]
        normal["title"] = "macOS - touch and keys"
        normal["args"] = normal["args"].replace("buttons=0", "buttons=2")
        record["title"] = "macOS - GPU wait log"
        record["args"] = record["args"].replace("nx-panel=1", "nx-panel=2")
        menu = make(self.raw, None, False, False, nx_fence=True, **opts)
        self.assertEqual(len(menu), len(self.raw))
        self.assertEqual(tomllib.loads(menu.decode()), expected)
        groups = {"log-gpu=1", "log-display=1", "log-sys=1"}
        for index, entry in enumerate((normal, record)):
            tokens = set(entry["args"].split())
            self.assertTrue({"nx-touch=2", "buttons=2", f"nx-panel={index+1}", f"log={index}",
                             f"nx-run={index+1}", "gpu-metal=1", "fb-gpu=0", "dpu-scanout=0"} <= tokens)
            self.assertEqual(tokens & groups, groups if index else set())
            self.assertLessEqual(len(entry["args"].encode()), 1000)
        self.assertEqual([t for t in normal["args"].split() if not t.startswith(("log", "nx-run=", "nx-panel="))],
                         [t for t in record["args"].split() if not t.startswith(("log", "nx-run=", "nx-panel="))])

    def test_landscape_menu_uses_only_its_two_allocated_clusters(self):
        extend = self.tools["extend_landscape_menu"]
        entry, start = 1065120, 186681344
        tables = [base + 90637*4 for base in (16384, 538624)]
        # Anonymous mapping keeps this pinned-layout fixture sparse.
        with mmap.mmap(-1, 256 << 20) as fat:
            struct.pack_into("<HBHB", fat, 11, 512, 4, 32, 2)
            struct.pack_into("<II", fat, 32, 524288, 1020)
            fat[entry:entry+12] = b"UNIXNU~1TOM\x20"
            struct.pack_into("<H4xHI", fat, entry+20, 1, 90637-65536, 2552)
            for at in tables:
                struct.pack_into("<II", fat, at, 90638, 0x0fffffff)
            raw = (b"version = 1\n[boot]\n" + self.raw.rstrip()).ljust(2552)
            fat[start:start+2552] = raw
            fat[start-1] = fat[start+4096] = 0xa5
            header = fat[:entry+64]
            extent = fat[start-1:start+4097]
            for off in (11, 36, entry, entry+11, entry+20, entry+26, entry+28, *tables,
                        tables[0]+4, tables[1]+4, start, start+2552, start+3839, start+4095):
                with self.subTest(offset=off):
                    fat[off] ^= 1
                    with self.assertRaises(ValueError):
                        extend(fat)
                    fat[off] ^= 1
                    self.assertEqual(fat[:entry+64], header)
                    self.assertEqual(fat[start-1:start+4097], extent)
            extend(fat)
            self.assertEqual(fat[:entry+64], header[:entry+28] + struct.pack("<I", 3840) + header[entry+32:])
            self.assertEqual(fat[start-1:start+4097], b"\xa5" + raw.ljust(3840) + bytes(256) + b"\xa5")
            with self.assertRaises(ValueError):
                extend(fat)

    def test_landscape_retains_gpu_wait_and_data_in_all_three_modes(self):
        make = self.tools["console_menu"]
        opts = dict(shim=True, window=True, watchdog=True, progress=True, pe_log=True, burst=True,
                    panel=True, no_camera=True, timesync=True, metal=True, one_ring=True, nx_gpu=True,
                    nx_touch=True, nx_screen=True, nx_keys=True)
        with self.assertRaisesRegex(ValueError, "GPU wait profile"):
            make(self.raw, None, False, False, nx_landscape=True, **opts)
        opts["nx_fence"] = True
        with self.assertRaises(ValueError):
            make(self.raw, None, False, False, nx_landscape=True, install=True, **opts)
        with self.assertRaisesRegex(ValueError, "menu needs"):
            make(self.raw, None, False, False, nx_landscape=True, **opts)
        raw = self.raw.ljust(3840)
        with self.assertRaisesRegex(ValueError, "peripheral settings"):
            make(raw.replace(b"adsp=0", b"adsp=2"), None, False, False, nx_landscape=True, **opts)
        expected = tomllib.loads(make(self.raw, None, False, False, **opts).decode())
        portrait, landscape, power = expected["entry"]
        portrait["title"] = "macOS - portrait"
        portrait["args"] = portrait["args"].replace("nx-panel=1", "nx-panel=2")
        landscape["title"] = "macOS - large landscape"
        landscape["args"] = landscape["args"].replace("nx-panel=2", "nx-panel=3")
        native = dict(landscape, id="native", title="macOS - native landscape",
                      args=landscape["args"].replace("nx-panel=3", "nx-panel=4"))
        expected["entry"].insert(2, native)
        menu = make(raw, None, False, False, nx_landscape=True, **opts)
        self.assertEqual(len(menu), len(raw))
        self.assertEqual(tomllib.loads(menu.decode()), expected)
        self.assertEqual(expected["boot"], dict(timeout=-1, default="shutdown", fallback_timeout=120))
        self.assertEqual(power["action"], "shutdown")
        for term in (b"data-reset", b"confirm", b"install", b"autoreset"):
            self.assertNotIn(term, menu)
        for mode, entry in enumerate((portrait, landscape, native), 2):
            logged = int(mode != 2)
            self.assertEqual(entry["initrd"], "Payloads/scratch-data.img")
            tokens = set(entry["args"].split())
            self.assertTrue({"data-persist=2", "nx-touch=2", "buttons=2", "cam=0", f"nx-panel={mode}",
                             "wifi=0", "adsp=0", f"log={logged}", f"nx-run={logged+1}"} <= tokens)
            self.assertLessEqual(len(entry["args"].encode()), 1000)

    def test_hardware_survey_changes_only_large_landscape(self):
        make = self.tools["console_menu"]
        opts = dict(shim=True, window=True, watchdog=True, progress=True, pe_log=True, burst=True,
                    panel=True, no_camera=True, timesync=True, metal=True, one_ring=True, nx_gpu=True,
                    nx_touch=True, nx_screen=True, nx_keys=True, nx_fence=True)
        raw = self.raw.ljust(3840)
        with self.assertRaisesRegex(ValueError, "landscape profile"):
            make(raw, None, False, False, nx_hardware=True, **opts)
        opts["nx_landscape"] = True
        expected = tomllib.loads(make(raw, None, False, False, **opts).decode())
        large = expected["entry"][1]
        before = large["args"]
        large["title"] = "macOS - large + HW check"
        large["args"] = (before.replace("wifi=0", "wifi=1").replace("adsp=0", "adsp=1")
                         .replace("log-gpu=1", "log-wifi=1").replace("log-display=1", "log-audio=1"))
        menu = make(raw, None, False, False, nx_hardware=True, **opts)
        self.assertEqual(len(menu), 3840)
        self.assertEqual(tomllib.loads(menu.decode()), expected)
        self.assertEqual(len(large["args"].encode()), 995)
        self.assertTrue({"wifi=1", "adsp=1", "audio=0", "cam=0", "log-wifi=1", "log-audio=1",
                         "log-sys=1", "nx-touch=2", "buttons=2", "nx-panel=3", "data-persist=2",
                         "usb=0", "platform-sleep=0"} <= set(large["args"].split()))
        for arg in ("data-reset=1", "autoreset=1", "wifi=2", "wifi-aj=1", "battery=1", "adsp=2",
                    "bluetooth=1", "awdl=1", "log-wifi=1", "log-audio=1", "adsp-fw=1"):
            if arg not in ("log-wifi=1", "log-audio=1"):
                self.assertNotIn(arg, menu.decode().split())
            with self.subTest(arg=arg), self.assertRaises(ValueError):
                self.tools["hardware_args"](before + " " + arg)
        for arg in ("adsp=0", "wifi=0", "cam=0", "nx-panel=3", "log=1", "log-display=1"):
            with self.subTest(missing=arg), self.assertRaises(ValueError):
                self.tools["hardware_args"](" ".join(a for a in before.split() if a != arg))
        with self.assertRaisesRegex(ValueError, "fullscreen needs"):
            self.tools["update_prefix"](b"", b"", "", nx_fullscreen=True)
        with self.assertRaisesRegex(ValueError, "hardware survey"):
            make(raw, None, False, False, nx_preflight=True, **opts)
        large["title"] = "macOS - driver checks"
        large["args"] = large["args"].replace("adsp=1", "adsp=3")
        menu = make(raw, None, False, False, nx_hardware=True, nx_preflight=True, **opts)
        self.assertEqual(len(menu), 3840)
        self.assertEqual(tomllib.loads(menu.decode()), expected)
        self.assertEqual(menu.count(b"adsp=3"), 1)
        self.assertNotIn(b"data-reset", menu)
        with self.assertRaisesRegex(ValueError, "require preflight"):
            make(raw, None, False, False, nx_hardware=True, nx_rails=True, **opts)
        large["title"] = "macOS - Wi-Fi rail check"
        large["args"] = large["args"].replace("log-audio=1", "nx-rails=1")
        menu = make(raw, None, False, False, nx_hardware=True, nx_preflight=True, nx_rails=True, **opts)
        self.assertEqual(len(menu), 3840)
        self.assertEqual(tomllib.loads(menu.decode()), expected)
        self.assertEqual(menu.count(b"nx-rails=1"), 1)
        self.assertEqual(len(large["args"].encode()), 994)
        with self.assertRaisesRegex(ValueError, "wireless resources"):
            make(raw, None, False, False, nx_hardware=True, nx_preflight=True, nx_kiwi=True, **opts)
        large["title"] = "macOS - NX729J Kiwi"
        large["args"] = large["args"].replace("log-wifi=1", "nx-kiwi=1").replace("adsp=3", "adsp=0")
        menu = make(raw, None, False, False, nx_hardware=True, nx_preflight=True,
                    nx_rails=True, nx_kiwi=True, **opts)
        self.assertEqual(tomllib.loads(menu.decode()), expected)
        self.assertEqual(menu.count(b"nx-kiwi=1"), 1)
        self.assertEqual(len(large["args"].encode()), 993)
        with self.assertRaisesRegex(ValueError, "SPMI requires Kiwi"):
            make(raw, None, False, False, nx_hardware=True, nx_preflight=True, nx_rails=True,
                 nx_spmi=True, **opts)
        spmi_menu = make(raw, None, False, False, nx_hardware=True, nx_preflight=True,
                         nx_rails=True, nx_kiwi=True, nx_spmi=True, **opts)
        self.assertEqual(spmi_menu, menu.replace(b"macOS - NX729J Kiwi", b"macOS - NX729J SPMI")
                                       .replace(b"nx-kiwi=1", b"nx-kiwi=2"))
        self.assertEqual(spmi_menu.count(b"nx-kiwi=2"), 1)
        with self.assertRaisesRegex(ValueError, "Link requires SPMI"):
            make(raw, None, False, False, nx_hardware=True, nx_preflight=True,
                 nx_rails=True, nx_kiwi=True, nx_link=True, **opts)
        link = make(raw, None, False, False, nx_hardware=True, nx_preflight=True,
                    nx_rails=True, nx_kiwi=True, nx_spmi=True, nx_link=True, **opts)
        self.assertEqual(link, spmi_menu.replace(b"macOS - NX729J SPMI", b"macOS - NX729J Link")
                                      .replace(b"nx-kiwi=2", b"nx-kiwi=3"))
        self.assertEqual(link.count(b"nx-kiwi=3"), 1)
        with self.assertRaisesRegex(ValueError, "Wire requires Link"):
            make(raw, None, False, False, nx_hardware=True, nx_preflight=True,
                 nx_rails=True, nx_kiwi=True, nx_spmi=True, nx_wire=True, **opts)
        wire = make(raw, None, False, False, nx_hardware=True, nx_preflight=True,
                    nx_rails=True, nx_kiwi=True, nx_spmi=True, nx_link=True, nx_wire=True, **opts)
        self.assertEqual(wire, link.replace(b"macOS - NX729J Link", b"macOS - NX729J Wire")
                                   .replace(b"nx-kiwi=3", b"nx-kiwi=4"))
        self.assertEqual(wire.count(b"nx-kiwi=4"), 1)
        acm = make(raw, None, False, False, nx_hardware=True, nx_preflight=True,
                   nx_rails=True, nx_kiwi=True, nx_spmi=True, nx_link=True, nx_wire=True, nx_acm=True, **opts)
        items = tomllib.loads(acm.decode())["entry"]
        before = tomllib.loads(wire.decode())["entry"]
        self.assertEqual(items[0], before[0])
        self.assertEqual(items[2:], before[2:])
        self.assertEqual(items[1]["title"], "macOS - USB serial")
        self.assertEqual(items[1]["args"], before[1]["args"].replace("nx-rails=1","nx-acm=1")
                                                           .replace("log-sys=1","sheng-video=0"))
        self.assertLessEqual(len(items[1]["args"]), 1000)
        self.assertEqual(acm.count(b"nx-acm=1"), 1)
        self.assertNotIn(b"data-reset", acm)
        with self.assertRaisesRegex(ValueError, "USB ACM requires Wire"):
            make(raw, None, False, False, nx_acm=True, **opts)

    def test_rm8_append_only_within_final_cluster(self):
        # Synthetic geometry and addon bytes. Override only the two input hashes.
        put = self.tools["append_rm8"]
        slot, size, base = 1067136, 14278736, 1069056
        fat = bytearray(15 << 20)
        struct.pack_into("<HBHB", fat, 11, 512, 4, 32, 2)
        struct.pack_into("<II", fat, 32, 524288, 1020)
        struct.pack_into("<H4xHI", fat, slot+20, 0, 6, size)
        struct.pack_into("<8sIIQ", fat, base, b"NGPUADD2", 373, 0, size)
        for table in (16384, 538624):
            struct.pack_into("<6973I", fat, table+24, *range(7, 6979), 0x0fffffff)
        before = bytes(fat)
        with self.assertRaises(ValueError):
            put(fat)
        with patch.dict(put.__globals__, ADDON_SHA=hashlib.sha256(fat[base:base+size]).hexdigest(),
                        ADDON_DIR_SHA=hashlib.sha256(fat[slot-64:slot+32]).hexdigest()):
            net = bytearray(before)
            put(net, network=True)
            n, mode, raw, packed, name = struct.unpack_from("<IIQQ8s", net, base+size)
            self.assertEqual((n, mode, name), (4, 0o444, b"net" + bytes(5)))
            pos = base+size+32
            data = (ROOT / "scripts/nx729j-net.sh").read_text(encoding="ascii").encode()
            self.assertEqual(len(data), raw)
            self.assertEqual(zlib.decompress(net[pos:pos+packed]), data)
            self.assertEqual(net[16384:1060864], before[16384:1060864])
            self.assertFalse(any(net[pos+packed:base+6973*2048]))
            for offset in (11, 16384+24, 538624+6978*4, slot-5, slot+26, base+9,
                           base+size-1, base+size, base+2048*6973-1):
                with self.subTest(offset=offset):
                    fat[offset] ^= 1
                    with self.assertRaises(ValueError):
                        put(fat)
                    fat[offset] ^= 1
                    self.assertEqual(fat, before)
            for table in (16384, 538624):
                struct.pack_into("<I", fat, table+8000*4, 6978)
            with self.assertRaisesRegex(ValueError, "cross-linked"):
                put(fat)
            fat[:] = before
            with patch.object(Path, "read_bytes", return_value=b"untrusted"):
                with self.assertRaisesRegex(ValueError, "helper"):
                    put(fat)
            self.assertEqual(fat, before)
            put(fat)
            with self.assertRaises(ValueError):
                put(fat)
        new, = struct.unpack_from("<I", fat, slot+28)
        self.assertEqual(struct.unpack_from("<8sIIQ", fat, base), (b"NGPUADD2", 374, 0, new))
        nb, mode, raw, packed, name = struct.unpack_from("<IIQQ8s", fat, base+size)
        self.assertEqual((nb, mode, name), (4, 0o444, b"rm8" + bytes(5)))
        self.assertEqual(new, size + 32 + ((packed+7) & ~7))
        self.assertLessEqual(new, 6973*2048)
        pos = base+size+32
        actual = zlib.decompress(fat[pos:pos+packed])
        self.assertEqual(actual, (ROOT / "scripts/nx729j-rm8.sh").read_text(encoding="ascii").encode())
        self.assertEqual(len(actual), raw)
        self.assertFalse(any(fat[pos+packed:base+new]))
        for start, end in ((slot+28, slot+32), (base+8, base+24), (base+size, base+new)):
            fat[start:end] = before[start:end]
        self.assertEqual(fat, before)

    def test_nx_touch_profiles_check_kernel_before_repacking(self):
        main = self.tools["main"]
        base = (b"NXRUN ms=\0nx-run\0SHLOG001\0log-reserve\0NXLOG ms=\0NXFRAME valid=\0NXDISP kext=\0"
                b"NXPANEL AppleDisplay\0nx-panel\0after_x2=\0_sheng_camera_probe\0_qcom_camera_probe\0cam\0"
                b"_sheng_ethernet_probe\0ShengEthernet:\0IOTimeSyncClockManager\0_sheng_gpu_power_probe\0"
                b"gpu-power\0gpu-metal\0gpu-addon\0NGPUADD2\0NativeAdrenoMetal.bundle\0gpu-preempt\0"
                b"log-gpu\0log-display\0log-sys\0_native_adreno_zap_image\0_native_gpu_zap\0"
                b"nx-touch\0NXTOUCH GT9916R ready\0_nx_touch_begin\0_nx_touch_mouse_update\0"
                b"[nx touch] step=\0NX729J Touch Mouse\0")
        markers = (b"_nx_screen_update", b"_nx_screen_attach", b"NX729J GT9916R Screen",
                   b"displayUUID", b"kUSBContainerID", b"IOMFBUUID", b"DigitizerCollectionDispatch")
        kernel = base + b"".join(k + b"\0" for k in markers)
        keys = (b"_nx_keys_sample", b"_nx_buttons_begin", b"NX729J Side Keys", b"NXKEYS ready")
        keys_kernel = kernel + b"".join(k + b"\0" for k in keys)
        fence_kernel = keys_kernel + b"NXFENCE start mode=%u\0"
        landscape_kernel = fence_kernel + b"NXLAND mode=%u\0_nx_legacy_landscape\0"
        hardware_markers = (b"NXADSP survey", b"NXWCN uart14", b"NX729J data writes=", b"_nx_bt_uart_pins",
                            b"_sysctl__kern_rm8", b"_nx_wcn_pins", b"log-audio", b"_sheng_wifi_probe", b"_native_wifi_stats",
                            b"log-wifi", b"[wifi] st=%d v8=")
        hardware_kernel = landscape_kernel + b"".join(k + b"\0" for k in hardware_markers)
        checks = (b"NXADSP preflight st=", b"_nx_adsp_preflight", b"_nx_rsc_sample",
                  b"fw st=%d err=%d dtb_kib=%d dsp_kib=%d lcx=%d lmx=%d")
        preflight_kernel = hardware_kernel + b"".join(k + b"\0" for k in checks)
        rails = (b"nx-rails", b"_nx_wcn_rails", b"NXWCN rails st=",
                 b"rails st=%d err=%d wcn=%x guard=%x pcie=%x tcs0=%d")
        rails_kernel = preflight_kernel + b"".join(k + b"\0" for k in rails)
        kiwi = (b"nx-kiwi", b"_nx_wifi_amss_status", b"_nx_wcn_gcc", b"_nx_wifi_amss_stage",
                b"_nx_wifi_storage_read", b"_nx_wlan_target_accept", b"image/kiwi/amss20.bin",
                b"NXWCN AMSS err=", b"gcc pcie=%d/%d usb=%d/%d reset=%d off=%d amss=%d")
        kiwi_kernel = rails_kernel + b"".join(k + b"\0" for k in kiwi)
        spmi = (b"_nx_wcn_spmi", b"NXWCN SPMI page=", b"spmi st=%d ok=%x fail=%x en=%x reg=%x")
        spmi_kernel = kiwi_kernel + b"".join(k + b"\0" for k in spmi)
        link = (b"_nx_usb_handoff", b"pages err=%x own=%x type=", b"usb st=%d off=%x reset=%x pipe=%x ref=%x")
        link_kernel = spmi_kernel + b"".join(k + b"\0" for k in link)

        wire = (b"_nx_usb_wire", b"_sm8550_apps_smmu_lock", b"_sm8550_apps_smmu_unlock",
                b"s4g first=%x second=%x checks=", b"wire st=%d aux=%x gsts=%x hw=",
                b"fifo tx=%x/%x/%x rx=%x", b"sid st=%d cr=%x id=%x/%x/%x pick=")
        wire_kernel = link_kernel + b"".join(k + b"\0" for k in wire)

        def run(option, image, *extra):
            argv = ["report", "source", "output", "--watchdog", "kernel", "--kernel-sha256", "digest", option, "zap"]
            argv.extend(extra)
            with patch("sys.argv", argv), patch.object(Path, "read_bytes", side_effect=[image, b"mbn"]), \
                    patch.dict(self.tools["repack"], read_image=lambda *_: (b"", b"", b"")), \
                    patch.dict(main.__globals__, update_prefix=stop_before_repack):
                main()

        def stop_before_repack(payload, image, digest, *, keep_addon, zap, nx_landscape, nx_fullscreen,
                               nx_plain_artwork, nx_preflight, nx_kiwi):
            self.assertTrue(keep_addon)
            self.assertEqual(zap, b"mbn")
            self.assertEqual(nx_kiwi, image in (kiwi_kernel, spmi_kernel, link_kernel, wire_kernel))
            self.assertEqual(nx_preflight, image in (preflight_kernel, rails_kernel, kiwi_kernel, spmi_kernel, link_kernel, wire_kernel))
            self.assertEqual(nx_landscape, image in (landscape_kernel, hardware_kernel) or nx_preflight)
            self.assertEqual(nx_fullscreen, image == hardware_kernel or nx_plain_artwork)
            if nx_plain_artwork:
                raise RuntimeError("plain artwork selected")
            raise RuntimeError("kernel checks passed")

        with self.assertRaisesRegex(RuntimeError, "kernel checks passed"):
            run("--pe-nx-touch", base)
        with self.assertRaisesRegex(RuntimeError, "kernel checks passed"):
            run("--pe-nx-screen", kernel)
        with self.assertRaisesRegex(RuntimeError, "kernel checks passed"):
            run("--pe-nx-keys", keys_kernel)
        with self.assertRaisesRegex(RuntimeError, "kernel checks passed"):
            run("--pe-nx-fence", fence_kernel)
        with self.assertRaisesRegex(RuntimeError, "kernel checks passed"):
            run("--pe-nx-landscape", landscape_kernel)
        with self.assertRaisesRegex(RuntimeError, "kernel checks passed"):
            run("--pe-nx-hardware", hardware_kernel)
        with self.assertRaisesRegex(RuntimeError, "plain artwork selected"):
            run("--pe-nx-preflight", preflight_kernel)
        for marker in checks:
            with self.subTest(missing=marker), self.assertRaisesRegex(ValueError, "read-only preflight"):
                run("--pe-nx-preflight", preflight_kernel.replace(marker, b"missing"))
        with self.assertRaisesRegex(ValueError, "read-only preflight"):
            run("--pe-nx-preflight", hardware_kernel)
        with self.assertRaisesRegex(RuntimeError, "plain artwork selected"):
            run("--pe-nx-rails", rails_kernel)
        with self.assertRaisesRegex(RuntimeError, "plain artwork selected"):
            run("--pe-nx-kiwi", kiwi_kernel)
        with self.assertRaisesRegex(RuntimeError, "plain artwork selected"):
            run("--pe-nx-spmi", spmi_kernel)
        with self.assertRaisesRegex(RuntimeError, "plain artwork selected"):
            run("--pe-nx-link", link_kernel)
        with self.assertRaisesRegex(RuntimeError, "plain artwork selected"):
            run("--pe-nx-wire", wire_kernel)
        with self.assertRaisesRegex(ValueError, "Wire"):
            run("--pe-nx-wire", link_kernel)
        for marker in wire + link + spmi + kiwi + rails + checks + hardware_markers:
            with self.subTest(missing=marker), self.assertRaises(ValueError):
                run("--pe-nx-wire", wire_kernel.replace(marker, b"missing"))
        with self.assertRaisesRegex(ValueError, "Link"):
            run("--pe-nx-link", spmi_kernel)
        with self.assertRaisesRegex(ValueError, "Link"):
            run("--pe-nx-link", link_kernel.replace(b"_nx_usb_handoff\0", b"_nx_usb_handoff_other\0"))
        for marker in link + spmi + kiwi + rails + checks + hardware_markers:
            with self.subTest(missing=marker), self.assertRaises(ValueError):
                run("--pe-nx-link", link_kernel.replace(marker, b"missing"))
        with self.assertRaisesRegex(ValueError, "SPMI"):
            run("--pe-nx-spmi", kiwi_kernel)
        with self.assertRaisesRegex(ValueError, "SPMI"):
            run("--pe-nx-spmi", spmi_kernel.replace(b"_nx_wcn_spmi\0", b"_nx_wcn_spmi_other\0"))
        for marker in spmi + kiwi + rails + checks + hardware_markers:
            with self.subTest(missing=marker), self.assertRaises(ValueError):
                run("--pe-nx-spmi", spmi_kernel.replace(marker, b"missing"))
        for marker in kiwi + rails:
            with self.subTest(missing=marker), self.assertRaises(ValueError):
                run("--pe-nx-kiwi", kiwi_kernel.replace(marker, b"missing"))
        with self.assertRaisesRegex(ValueError, "wireless resource checks"):
            run("--pe-nx-rails", preflight_kernel)
        for marker in rails + checks + hardware_markers:
            with self.subTest(missing=marker), self.assertRaises(ValueError):
                run("--pe-nx-rails", rails_kernel.replace(marker, b"missing"))
        for option, image in (("--pe-nx-landscape", landscape_kernel), ("--pe-nx-hardware", hardware_kernel)):
            with self.assertRaisesRegex(RuntimeError, "plain artwork selected"):
                run(option, image, "--nx-plain-artwork")
        with self.assertRaisesRegex(ValueError, "plain artwork requires"):
            self.tools["update_prefix"](b"", b"", "", nx_plain_artwork=True)
        for marker in hardware_markers:
            with self.subTest(missing=marker), self.assertRaises(ValueError):
                run("--pe-nx-hardware", hardware_kernel.replace(marker, b"missing"))
        for arg in (b"wifi=2", b"wifi-aj=1", b"bluetooth=1", b"adsp=2", b"battery=1"):
            with self.subTest(arg=arg), self.assertRaises(ValueError):
                run("--pe-nx-hardware", hardware_kernel + arg)
        with self.assertRaisesRegex(ValueError, "GPU wait"):
            run("--pe-nx-landscape", landscape_kernel.replace(b"NXFENCE start", b"unavailable"))
        for marker in (b"NXLAND mode=", b"_nx_legacy_landscape\0"):
            with self.subTest(landscape=marker), self.assertRaisesRegex(ValueError, "landscape"):
                run("--pe-nx-landscape", landscape_kernel.replace(marker, marker[:-1] + b"-other\0"))
        with self.assertRaisesRegex(ValueError, "GPU wait"):
            run("--pe-nx-fence", keys_kernel)
        with self.assertRaisesRegex(ValueError, "side key"):
            run("--pe-nx-fence", fence_kernel.replace(b"NXKEYS ready", b"unavailable"))
        with self.assertRaisesRegex(ValueError, "direct touch"):
            run("--pe-nx-fence", fence_kernel.replace(b"_nx_screen_update\0", b"unavailable"))
        with self.assertRaisesRegex(ValueError, "side key"):
            run("--pe-nx-keys", kernel)
        for key in markers + (b"_nx_touch_mouse_update", b"_native_gpu_zap"):
            suffix = b"" if key == b"NX729J GT9916R Screen" else key
            bad = kernel.replace(key + b"\0", suffix + b"-other\0")
            with self.subTest(key=key), self.assertRaises(ValueError):
                run("--pe-nx-screen", bad)
            with self.subTest(inherited=key), self.assertRaises(ValueError):
                run("--pe-nx-keys", bad + keys_kernel[len(kernel):])
        for key in keys:
            replacement = key + b"_other" if key.startswith(b"_") else b"other"
            with self.subTest(side_key=key), self.assertRaisesRegex(ValueError, "side key"):
                run("--pe-nx-keys", keys_kernel.replace(key, replacement))

    def test_wcn_state_does_not_arm_radio_or_mix_with_touch(self):
        make = self.tools["console_menu"]
        opts = dict(shim=True, window=True, watchdog=True, progress=True, pe_log=True,
                    burst=True, panel=True, no_camera=True, timesync=True, metal=True, one_ring=True)
        with self.assertRaises(ValueError):
            make(self.raw, None, False, False, nx_wcn=True, **opts)
        opts["nx_gpu"] = True
        with self.assertRaises(ValueError):
            make(self.raw, None, False, False, nx_touch=True, nx_wcn=True, **opts)
        base = tomllib.loads(make(self.raw, None, False, False, **opts).decode())
        expected = base["entry"][1]
        expected["title"] = "macOS - WCN state log"
        expected["args"] = expected["args"].replace("wifi=0", "wifi=1").replace("log-gpu=1", "log-wifi=1")
        menu = tomllib.loads(make(self.raw, None, False, False, nx_wcn=True, **opts).decode())
        self.assertEqual(menu, base)
        for index, entry in enumerate(menu["entry"][:2]):
            tokens = entry["args"].split()
            self.assertEqual([t for t in tokens if t.startswith("wifi")], [f"wifi={index}"])
            self.assertFalse(any(t.startswith(("bluetooth=", "awdl=", "nx-touch=", "data-reset=")) for t in tokens))
            self.assertTrue({"touch=0", "cam=0", "usb=0", "data-persist=2", "ethernet=1"} <= set(tokens))
            self.assertEqual("log-wifi=1" in tokens, bool(index))
            self.assertLessEqual(len(entry["args"].encode()), 1000)

    def test_vendor_firmware_is_a_unique_full_constant_data_object(self):
        replace = self.tools["with_nx729j_zap"]
        size = self.tools["ZAP_BYTES"]
        old = b"ELF".ljust(size, b"X")
        new = old[:8192].ljust(size, b"Y")
        record = old + struct.pack("<Q", size)
        header = bytearray(4096)
        struct.pack_into("<II", header, 16, 1, 72)
        struct.pack_into("<II16s16xQQ", header, 32, 0x19, 72, b"__DATA_CONST", 4096, len(record))
        original = bytes(header) + record
        with self.assertRaises(ValueError):
            replace(original, new)
        with patch.dict(replace.__globals__, SHENG_ZAP=hashlib.sha256(old).hexdigest(),
                        NX729J_ZAP=hashlib.sha256(new).hexdigest()):
            installed = bytes(header) + new + record[size:]
            self.assertEqual(replace(original, new), installed)
            slot = self.tools["nx729j_zap_slot"]
            self.assertEqual(slot(installed, new, installed=True), 4096)
            for invalid in (original, original + new, installed + old, installed[:-1],
                            installed.replace(b"__DATA_CONST", b"__TEXT_EXEC_")):
                with self.assertRaises(ValueError):
                    slot(invalid, new, installed=True)
            for bad in (new[:-1], new[:-1] + b"Z", old):
                with self.assertRaises(ValueError):
                    replace(original, bad)
            for malformed in (original + record, original[:-1], original.replace(b"__DATA_CONST", b"__TEXT_EXEC_"),
                              original.replace(old, new), original[:36] + bytes(4) + original[40:]):
                with self.assertRaises(ValueError):
                    replace(malformed, new)

    def test_pe_burst_preserves_normal_entry_and_reservation(self):
        make = self.tools["console_menu"]
        opts = dict(shim=True, window=True, watchdog=True, progress=True)
        with self.assertRaises(ValueError):
            make(self.raw, None, False, False, burst=True, **opts)
        old = tomllib.loads(make(self.raw, None, False, False, pe_log=True, **opts).decode())
        result = make(self.raw, None, False, False, pe_log=True, burst=True, **opts)
        cfg = tomllib.loads(result.decode())
        first, record, power = cfg["entry"]
        self.assertEqual(cfg["boot"], old["boot"])
        self.assertEqual(first, old["entry"][0])
        self.assertEqual(power, old["entry"][2])
        self.assertEqual(record["args"], old["entry"][1]["args"].replace("nx-run=1", "nx-run=2"))
        self.assertTrue({"nx-run=2", "log=1", "data-persist=2"} <= set(record["args"].split()))
        self.assertLessEqual(len(record["args"].encode()), 1000)
        for key in (b"log-reserve", b"autoreset", b"data-reset", b"native-ufs-probe"):
            self.assertNotIn(key, result)

    def test_packed_seed_identity(self):
        identify = self.tools["seed_identity"]
        header = struct.pack("<8sIIQQQQ", b"DBRDISK1", 1, 4096, 192 << 30, 1, 0, 8192)
        block = bytearray(4096)
        block[32:36] = b"APSB"
        block[240:256] = bytes(range(16))
        self.assertEqual(identify(header + block * 2), "00010203-0405-0607-0809-0A0B0C0D0E0F")
        other = block.copy()
        other[240] = 255
        for invalid in (header + block, header + bytes(8192), header + block + other):
            with self.assertRaises(ValueError):
                identify(invalid)


if __name__ == "__main__":
    unittest.main()
