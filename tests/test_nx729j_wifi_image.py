"""Wi-Fi boot image repacking tests using synthetic files only."""
from pathlib import Path
import re
import runpy
import struct
import tempfile
import tomllib
import unittest
from unittest.mock import Mock, patch


pack = runpy.run_path(str(Path(__file__).resolve().parents[1] / "scripts/nx729j-wifi-image.py"))


def r5_source_menu():
    """Reproduce the pinned base menu without a boot image or any Data files."""
    args = ("-v serial=3 debug=0x14e kt_fixed_zones=120 -no_slto_panic use_contiguous_hint=0 "
            "native-source-storage=1 native-ufs-root=1 offline-mobile-graphics-load=1 "
            "offline-legacy-register=1 offline-legacy-gop=1 offline-legacy-unit-scale=2 "
            "offline-legacy-pm=1 offline-legacy-validate=1 offline-legacy-transfer=1 "
            "offline-legacy-phase=4 aks=1 aks-sls=3 aks-data-identity=2 aks-keybag=1 "
            "nx-touch=2 buttons=2 data-persist=2 backlight=0 cpufreq=0 dpu-scanout=0 "
            "dpu-ubwc=0 dpu-vblank=0 no-lc=1 vsync=120 vsync-fixed=1 adsp=0 audio=0 "
            "apfs-boot-shim=1 fb-half=0 gpu-power=9 gpu-metal=1 fb-gpu=0 fb-bgra=1 "
            "gpu-addon=1 timebase-hz=24000000 uefi-watchdog=1 vm_compression_limit=163840 "
            "smp=1 usb=0 ethernet=1 log=1 native-ufs-coherent=0 native-ufs-wb=0 vc-text=1 "
            "board-clock=0 platform-sleep=0 cpufreq-boost=0 thermal=0 thermal-level=0 "
            "boot-payload-release=0 data-fua=1 armcpu-spi-ipi=1 armcpu-self-ipi=1 memory-outside=0 "
            "nx-wdt=1 nx-run=2 gpu-preempt=0 nx-panel=3 cam=0")
    record = args + " wifi=5 nx-wcn-power=1"
    off = args.replace("audio=0", "audio=0 wifi=0").replace("smp=1", "ci-mps=0 smp=1")
    portrait = off.replace("log=1", "log=0").replace("nx-run=2", "nx-run=1").replace("nx-panel=3", "nx-panel=2")
    native = off.replace("nx-panel=3", "log-gpu=1 log-display=1 log-sys=1 nx-panel=4")
    header = 'version = 1\n[boot]\ntimeout = -1\nfallback_timeout=120\ndefault = "shutdown"\n[kits]\nautoload=false\n'
    entry = ('[[entry]]\nid="{}"\ntitle="{}"\ntype="xnu"\npath="Payloads/kernel.macho"\n'
             'initrd="Payloads/scratch-data.img"\nargs="{}"\n')
    shutdown = '[[entry]]\nid = "shutdown"\ntitle = "Power off"\ntype = "action"\naction = "shutdown"\n'
    return (header + entry.format("xnu", "macOS - portrait", portrait)
            + entry.format("record", "macOS - NX729J Link", record)
            + entry.format("native", "macOS - native landscape", native) + shutdown).encode()


class WifiImage(unittest.TestCase):
    def test_desktop_menu_and_hidden_hardware_defaults(self):
        defaults = (b"owner-staged-apps=1 owner-dataprotect=1 uefi-watchdog=1 keyboard-lone=1 "
                    b"board-clock=7 thermal=1 thermal-level=1 cpufreq-boost=1 boot-payload-release=1 "
                    b"platform-sleep=1 thermal-ms=100 gpu-pool=0 exec-env=iconservicesagent:CI_ENABLE_MPS=0\0")
        base = pack["edit_menu"](r5_source_menu(), revision=5)
        check = pack["check_daily_defaults"]
        for keystore in (False, True):
            for scroll in (False, True):
                for slider in (False, True):
                    with self.subTest(keystore=keystore, scroll=scroll, slider=slider):
                        menu = pack["simple_r5_menu"](base, online=False, keystore=keystore,
                                                     two_finger_scroll=scroll, control_center=slider)
                        check(defaults, menu)
                        check(defaults.replace(b"board-clock=7", b"board-clock=0"), menu)
                        for key in (b"board-clock", b"thermal", b"thermal-level", b"platform-sleep",
                                    b"boot-payload-release", b"cpufreq-boost"):
                            with self.assertRaisesRegex(ValueError, key.decode()):
                                check(defaults, menu.replace(key + b"=0 ", b""))
        for scroll, slider, digest in (
                (False, False, "0231bad5a9654008341a7edc883251723ece3ad3ee23bafc8c6f5c9395057af5"),
                (False, True, "09c49487404ec097ae885b517513480ce29a4567cd4bb5c180c3279231c95a4b"),
                (True, True, "32de05aa0860383b41329697460beeec39467fa7ccef9bbfb08da4d86103684d")):
            menu = pack["simple_r5_menu"](base, online=False, keystore=True,
                                          two_finger_scroll=scroll, control_center=slider)
            check(defaults, menu)
            self.assertEqual(pack["sha"](menu), digest)

    def test_desktop_rejects_implicit_and_explicit_drivers(self):
        defaults = b"owner-staged-apps=1 owner-dataprotect=1 uefi-watchdog=1 gpu-pool=0"
        base = pack["edit_menu"](r5_source_menu(), revision=5)
        menu = pack["simple_r5_menu"](base, online=False)
        check = pack["check_daily_defaults"]
        check(defaults + b" keyboard=0 dp=0 als=0 bluetooth=0\0", menu)
        for key in (b"keyboard", b"keyboard-auth", b"backlight", b"fingerprint", b"bluetooth", b"awdl",
                    b"touch", b"touch-hid", b"disp-standby", b"dp", b"dpu", b"dpu-vblank", b"dpu-ubwc",
                    b"als", b"nx-acm", b"nx-acm-early", b"nx-acm-preflight", b"nx-lfw", b"nx-kiwi",
                    b"nx-rails", b"nx-rsc-owner", b"nx-co", b"battery", b"nx-batt-ps", b"native-ufs-probe",
                    b"charge-auth", b"charge-thermal", b"usb-sdp-ma", b"setup", b"adsp-fw", b"data-reset",
                    b"passcode-reset", b"autoreset"):
            with self.subTest(key=key):
                with self.assertRaisesRegex(ValueError, key.decode()):
                    check(defaults + b" " + key + b"=1\0", menu)
                with self.assertRaisesRegex(ValueError, key.decode()):
                    check(defaults + b"\0", menu.replace(b"usb=0", b"usb=0 " + key + b"=1"))
        for bad in (b"nx-scroll=1", b"nx-bl=1", b"keyboard", b"=1", b"als=00",
                    b"keyboard=0 keyboard=1", b"dp=0\tdp=1", b"gpu-pool=0"):
            with self.subTest(arg=bad), self.assertRaises(ValueError):
                check(defaults + b" " + bad + b"\0", menu)
        for bad in (b"", defaults, (defaults + b"\0") * 2, defaults.replace(b"gpu-pool=0", b"gpu-pool=1") + b"\0"):
            with self.assertRaises(ValueError):
                check(bad, menu)
        for token in (b"usb=0", b"cam=0", b"adsp=0", b"audio=0", b"cpufreq=0", b"thermal=0",
                      b"nx-touch=2", b"buttons=2", b"nx-panel=4", b"wifi=5", b"nx-wcn-power=1",
                      b"ethernet=1", b"nx-dma=1", b"data-persist=2", b"native-ufs-root=1"):
            with self.subTest(arg=token), self.assertRaises(ValueError):
                check(defaults + b"\0", menu.replace(b" " + token + b" ", b" " + token[:-1] + b"9 "))
        for bad in (menu.replace(b"cam=0", b"cam=0 cam=1"), base, pack["simple_r5_menu"](base, online=True)):
            with self.assertRaises(ValueError):
                check(defaults + b"\0", bad)

    def test_desktop_build_rejects_bad_fallback_before_replacing_files(self):
        base = pack["edit_menu"](r5_source_menu(), revision=5)
        build = pack["build"]
        anchor = b"owner-staged-apps=1 owner-dataprotect=1 uefi-watchdog=1 "
        with tempfile.TemporaryDirectory() as folder:
            source = Path(folder) / "r5.img"
            kernel = Path(folder) / "kernel"
            source.write_bytes(b"mock")
            kernel.write_bytes(b"nx-lfw\0" + anchor + b"keyboard=1\0")
            noop = lambda *a, **kw: None
            stubs = dict(R5_SHA=pack["sha"](b"mock"), WLAN_ADT_SHA=pack["sha"](b"tree"),
                         repack=dict(PREFIX=0, read_image=lambda *a: (b"", b"", b"")),
                         unpack=noop, tables=noop, fixed_payloads=noop,
                         read_file=lambda raw, links, key: ([], base if key == pack["MENU"] else b"tree"),
                         wifi_revision=lambda data: 5, check_r5_kernel=noop, check_ssh_kernel=noop,
                         check_native_hidpi_kernel=noop, prepare_kernel=lambda raw, old, data, *a, **kw: data,
                         replace_file=lambda *a: self.fail("unsafe arguments reached FAT replacement"))
            with patch.dict(build.__globals__, **stubs), self.assertRaisesRegex(ValueError, "keyboard"):
                build(source, kernel, simple_menu=True, ssh_on_boot=True, native_hidpi=True)

    def test_online_includes_xnu_fallback(self):
        base = pack["edit_menu"](r5_source_menu(), revision=5)
        online = pack["simple_r5_menu"](base, online=True)
        full = pack["edit_r5_menu"](base, battery="online", native_hidpi=False, ssh_on_boot=False)
        defaults = b"owner-staged-apps=1 owner-dataprotect=1 uefi-watchdog=1 board-clock=7 thermal=1 gpu-pool=0\0"
        check = pack["check_online_defaults"]
        check(defaults, online)
        check(defaults, full)
        for bad in [b"", defaults + defaults, defaults[:-1], defaults[:-1] + b" keyboard=0\0",
                    defaults[:-1] + b" gpu-pool=0\0", defaults.replace(b"gpu-pool=0", b"gpu-pool=1")]:
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                check(bad, online)
        for bad in [online.replace(b"thermal=0 ", b""), online.replace(b"adsp=2", b"adsp=0"),
                    online.replace(b"wifi=5", b"wifi=5 gpu-pool=0"), online.replace(b"usb=0", b"usb=0 usb=0"),
                    pack["simple_r5_menu"](base, online=False)]:
            with self.assertRaises(ValueError):
                check(defaults, bad)

    def test_cli_passes_native_hidpi_and_keeps_original_default(self):
        main = pack["main"]
        for native in (False, True):
            with self.subTest(native=native), patch.dict(main.__globals__) as globals_:
                calls = []
                globals_["build"] = lambda *a, **kw: calls.append((a, kw))
                argv = ["r5.img", "xnu", "out.img", "--battery", "online", "--ssh-on-boot",
                        "--keystore", "--kernel-sha256", "a" * 64]
                main(argv + (["--native-hidpi"] if native else []))
                self.assertEqual(calls, [((Path("r5.img"), Path("xnu"), Path("out.img"), False),
                                          dict(battery="online", keystore=True, ssh_on_boot=True,
                                               kernel_sha256="a" * 64, native_hidpi=native, simple_menu=False,
                                               screen_settings=False, two_finger_scroll=False, control_center=False))])

    def test_simple_menu_preserves_exact_selected_args(self):
        base = pack["edit_menu"](r5_source_menu(), revision=5)
        for online in (False, True):
            with self.subTest(online=online):
                expected = pack["edit_r5_menu"](base, battery="online" if online else None,
                                                native_hidpi=True, ssh_on_boot=True)
                expected = tomllib.loads(expected.decode())
                result = pack["simple_r5_menu"](base, online=online)
                self.assertLessEqual(len(result), pack["CLUSTER"])
                cfg = tomllib.loads(result.decode())
                normal, shutdown = cfg["entry"]
                self.assertEqual(normal, dict(expected["entry"][4 if online else 1], title="macOS", id="xnu"))
                self.assertEqual(shutdown, expected["entry"][-1])
                self.assertEqual([e["title"] for e in cfg["entry"]], ["macOS", "Power off"])
                self.assertEqual(cfg["boot"], expected["boot"])
                self.assertEqual(cfg["boot"]["timeout"], -1)
                self.assertNotIn("reset", result.decode())
                self.assertNotIn("confirm", result.decode())
                self.assertNotIn("nx-batt-ps", result.decode())
                self.assertEqual("nx-co=1" in normal["args"].split(), online)
                self.assertEqual(len(normal["args"]), 1000 if online else 975)
        with self.assertRaisesRegex(ValueError, "unexpected R5 menu"):
            pack["simple_r5_menu"](base.replace(b"cam=0", b"cam=1"), online=True)

    def test_simple_menu_command(self):
        main = pack["main"]
        with patch.dict(main.__globals__) as globals_:
            calls = []
            globals_["build"] = lambda *args, **kwargs: calls.append(kwargs)
            main(["r5.img", "kernel", "--native-hidpi", "--ssh-on-boot", "--simple-menu",
                  "--battery", "online"])
            self.assertEqual(calls, [dict(battery="online", keystore=False, ssh_on_boot=True,
                                          kernel_sha256=None, native_hidpi=True, simple_menu=True,
                                          screen_settings=False, two_finger_scroll=False, control_center=False)])
            main(["r5.img", "kernel", "--native-hidpi", "--ssh-on-boot", "--simple-menu", "--keystore"])
            self.assertEqual(calls[1], dict(battery=None, keystore=True, ssh_on_boot=True,
                                            kernel_sha256=None, native_hidpi=True, simple_menu=True,
                                            screen_settings=False, two_finger_scroll=False, control_center=False))
            main(["r5.img", "kernel", "--native-hidpi", "--ssh-on-boot", "--simple-menu", "--keystore",
                  "--screen-settings"])
            self.assertEqual(calls[2], dict(calls[1], screen_settings=True))
            main(["r5.img", "kernel", "--native-hidpi", "--ssh-on-boot", "--simple-menu", "--keystore",
                  "--screen-settings", "--two-finger-scroll", "--control-center"])
            self.assertEqual(calls[3], dict(calls[2], two_finger_scroll=True, control_center=True))
            main(["r5.img", "kernel", "--native-hidpi", "--ssh-on-boot", "--simple-menu", "--keystore",
                  "--screen-settings", "--two-finger-scroll", "--control-center", "--battery", "online"])
            self.assertEqual(calls[4], dict(calls[3], battery="online"))

    def test_simple_menu_optional_native_controls(self):
        base = pack["edit_menu"](r5_source_menu(), revision=5)
        simple = pack["simple_r5_menu"]
        # Original 8f158d3 on-device menu, reconstructed from the R5 fixture.
        daily = simple(base, online=False, keystore=True)
        self.assertEqual(pack["sha"](daily), "0231bad5a9654008341a7edc883251723ece3ad3ee23bafc8c6f5c9395057af5")
        for keystore in (False, True):
            initial = tomllib.loads(simple(base, online=False, keystore=keystore).decode())
            for scroll, slider, extra in [(True, False, ["nx-scroll=1"]), (False, True, ["nx-bl=1"]),
                                          (True, True, ["nx-scroll=1", "nx-bl=1"])]:
                opts = dict(two_finger_scroll=scroll, control_center=slider)
                with self.subTest(keystore=keystore, **opts):
                    result = simple(base, online=False, keystore=keystore, **opts)
                    cfg = tomllib.loads(result.decode())
                    self.assertLessEqual(len(result), pack["CLUSTER"])
                    self.assertEqual(len(cfg["entry"]), 2)
                    original = initial["entry"][0]["args"]
                    tokens = original.split()
                    if keystore:
                        tokens.remove("nx-run=2")
                        if scroll and slider:
                            tokens.remove("log-wifi=1")
                    args = cfg["entry"][0]["args"]
                    self.assertEqual(args, " ".join(tokens + extra))
                    self.assertLessEqual(len(args), 1000)
                    self.assertNotIn("backlight", args)
                    self.assertTrue({"nx-panel=4", "nx-touch=2", "uefi-watchdog=1", "nx-wdt=1", "log=1",
                                     "wifi=5", "enable-jobs=com.openssh.sshd", "adsp=0"} <= set(args.split()))
                    cfg["entry"][0]["args"] = original
                    self.assertEqual(cfg, initial)

    def test_online_desktop_preserves_manual_gate_and_effective_watchdog(self):
        base = pack["edit_menu"](r5_source_menu(), revision=5)
        simple = pack["simple_r5_menu"]
        defaults = (b"owner-staged-apps=1 owner-dataprotect=1 uefi-watchdog=1 gpu-pool=0 "
                    b"thermal=1 platform-sleep=1 board-clock=7 boot-payload-release=1\0")
        check = pack["check_daily_defaults"]
        original = tomllib.loads(simple(base, online=True).decode())
        # Dimensions are KeyStore, scroll and slider, in this order.
        lengths = [[[1000, 999], [987, 995]], [[996, 995], [999, 997]]]
        for aks in (False, True):
            for scroll in (False, True):
                for slider in (False, True):
                    opts = dict(keystore=aks, two_finger_scroll=scroll, control_center=slider)
                    with self.subTest(**opts):
                        data = simple(base, online=True, **opts)
                        menu = tomllib.loads(data.decode())
                        self.assertLessEqual(len(data), pack["CLUSTER"])
                        check(defaults, data, online=True)
                        args = menu["entry"][0]["args"]
                        self.assertEqual(len(args), lengths[aks][scroll][slider])
                        expected = original["entry"][0]["args"].split()
                        if aks:
                            expected.append("offline-key-events=1")
                        if scroll:
                            expected.append("nx-scroll=1")
                        if slider:
                            expected.append("nx-bl=1")
                        if aks or scroll or slider:
                            expected.remove("nx-run=2")
                        if aks or scroll:
                            expected.remove("uefi-watchdog=1")
                        if aks and (scroll or slider):
                            expected.remove("serial=3")
                        if aks and scroll and slider:
                            expected.remove("vc-text=1")
                        self.assertEqual(args, " ".join(expected))
                        self.assertTrue({"adsp=2", "battery=2", "nx-co=1", "nx-wdt=1", "audio=0", "als=0",
                                         "wifi=5", "log-audio=1", "enable-jobs=com.openssh.sshd",
                                         "nx-panel=4", "nx-touch=2", "native-ufs-wb=0"} <= set(args.split()))
                        self.assertNotIn(b"nx-batt-ps", data)
                        menu["entry"][0]["args"] = original["entry"][0]["args"]
                        self.assertEqual(menu, original)

    def test_combined_online_desktop_rejects_conflicts(self):
        base = pack["edit_menu"](r5_source_menu(), revision=5)
        simple = pack["simple_r5_menu"]
        opts = dict(online=True, keystore=True, two_finger_scroll=True, control_center=True)
        data = simple(base, **opts)
        check = pack["check_daily_defaults"]
        default = b"owner-staged-apps=1 owner-dataprotect=1 uefi-watchdog=1 gpu-pool=0"
        for extra in (b"nx-bl=1", b"nx-scroll=1", b"battery=2", b"nx-co=1", b"adsp=2", b"nx-wait=8",
                      b"nx-run=2", b"vc-text=1", b"serial=3", b"nx-batt-ps=1", b"dp=1", b"charge-auth=1",
                      b"enable-jobs=com.openssh.sshd", b"disable-jobs=test,com.openssh.sshd", b"panel-bias-sleep=1"):
            with self.subTest(extra=extra), self.assertRaises(ValueError):
                check(default + b" " + extra + b"\0", data, online=True)
        with self.assertRaises(ValueError):
            check(default.replace(b"uefi-watchdog=1", b"uefi-watchdog=0") + b"\0", data, online=True)
        for token in (b"nx-co=1", b"battery=2", b"als=0", b"adsp=2", b"log-audio=1", b"nx-wdt=1",
                      b"enable-jobs=com.openssh.sshd"):
            with self.subTest(token=token), self.assertRaises(ValueError):
                check(default + b"\0", data.replace(token, b""), online=True)
        full = pack["edit_r5_menu"](base, battery="online", keystore=True, ssh_on_boot=True, native_hidpi=True)
        for bad in (b"nx-co=0", b"nx-co=1 battery=2", b"nx-co=1 adsp-fw=bad", b"nx-co=1 nx-bl=1"):
            with self.subTest(bad=bad), patch.dict(simple.__globals__,
                    edit_r5_menu=lambda *a, **kw: full.replace(b"nx-co=1", bad)):
                with self.assertRaises(ValueError):
                    simple(base, **opts)

    def test_combined_preflight_checks_online_slider_before_replacing_files(self):
        base = pack["edit_menu"](r5_source_menu(), revision=5)
        defaults = b"owner-staged-apps=1 owner-dataprotect=1 uefi-watchdog=1 gpu-pool=0"
        hooks = [b"nx-lfw", b"nx-bl", b"NX729J-DSI-slider-v1", b"nx-scroll",
                 b"_nx_screen_update", b"_nx_screen_rest_release", b"_nx_screen_configure",
                 b"_nx_screen_seconds", b"_nx_screen_idle_delay", b"/private/var/.nx729j-screen-delay-v1",
                 b"com.apple.private.admin.writeconfig"]
        old = b"\0".join([defaults, *hooks, b""])
        new = old + b"NX729J-DSI-online-v1\0"
        source, kernel = Mock(), Mock()
        source.stat.return_value.st_size = 4
        source.read_bytes.return_value = b"mock"
        battery_check = Mock()
        # No real image or kernel. Stop before FAT writes or compression.
        noop = lambda *a, **kw: None
        stubs = dict(R5_SHA=pack["sha"](b"mock"), WLAN_ADT_SHA=pack["sha"](b"tree"),
                     repack=dict(PREFIX=0, read_image=lambda *a: (b"", b"", b"")),
                     unpack=noop, tables=lambda _: [0], fixed_payloads=noop,
                     read_file=lambda raw, links, key: ([], base if key == pack["MENU"] else b"tree"),
                     wifi_revision=lambda _: 5, check_r5_kernel=noop, check_ssh_kernel=noop,
                     check_native_hidpi_kernel=noop, check_battery_kernel=battery_check,
                     prepare_kernel=lambda raw, orig, data, *a, **kw: data,
                     replace_file=Mock(side_effect=RuntimeError("preflight complete")))
        opts = dict(ssh_on_boot=True, native_hidpi=True, simple_menu=True, battery="online",
                    keystore=True, screen_settings=True, control_center=True, two_finger_scroll=True)
        build = pack["build"]
        with patch.dict(build.__globals__, **stubs), patch("builtins.print"):
            for data, msg in ((old, "online Control Center"),
                              (new.replace(b"gpu-pool=0", b"gpu-pool=1"), "disabled GPU pool"),
                              (new.replace(b"gpu-pool=0", b"gpu-pool=0 charge-auth=1"), "charge-auth"),
                              (new, None)):
                kernel.read_bytes.return_value = data
                if msg:
                    with self.assertRaisesRegex(ValueError, msg):
                        build(source, kernel, **opts)
                    stubs["replace_file"].assert_not_called()
                else:
                    with self.assertRaisesRegex(RuntimeError, "preflight complete"):
                        build(source, kernel, **opts)
                    stubs["replace_file"].assert_called_once()
                battery_check.assert_called_with(data, "online")

    def test_control_profile_and_preflight(self):
        base = pack["edit_menu"](r5_source_menu(), revision=5)
        args = tomllib.loads(pack["simple_r5_menu"](base, online=False).decode())["entry"][0]["args"]
        for scroll, slider in ((True, False), (False, True), (True, True)):
            opts = dict(two_finger_scroll=scroll, control_center=slider)
            for change in (dict(simple_menu=False), dict(native_hidpi=False), dict(ssh_on_boot=False),
                           dict(battery="sample"), dict(battery="publish"),
                           dict(test_only=True)):
                flags = dict(simple_menu=True, native_hidpi=True, ssh_on_boot=True, **opts)
                with self.subTest(**opts, **change), self.assertRaisesRegex(ValueError, "controls require"):
                    pack["build"](Path("unused.img"), Path("unused.macho"), **{**flags, **change})
            for bad in (args.replace("nx-panel=4", "nx-panel=3"), args.replace("nx-touch=2", "nx-touch=1"),
                        args.replace("uefi-watchdog=1", "uefi-watchdog=0"), args + " nx-wait=8",
                        args + " nx-scroll=0", args + " backlight=1", args + " nx-panel=2", args + " nx-bl=1",
                        args + " battery=2", args + " nx-co=1"):
                with self.assertRaisesRegex(ValueError, "native controls profile"):
                    pack["control_args"](bad, **opts)

    def test_control_kernel_requires_exact_hooks_and_no_implicit_controls(self):
        default = b"owner-staged-apps=1 owner-dataprotect=1 uefi-watchdog=1 gpu-pool=0"
        pan = [b"nx-scroll", b"_nx_screen_update", b"_nx_screen_rest_release"]
        bl = [b"nx-bl", b"NX729J-DSI-slider-v1"]
        check = pack["check_control_kernel"]
        for scroll, slider in ((True, False), (False, True), (True, True)):
            opts = dict(two_finger_scroll=scroll, control_center=slider)
            markers = (pan if scroll else []) + (bl if slider else [])
            kernel = b"\0".join([default, *markers, b""])
            check(kernel, **opts)
            check(kernel + b"NX729J-DSI-online-v1\0", **opts, online=True)
            if slider:
                for old in (kernel, kernel + b"NX729J-DSI-online-v10\0"):
                    with self.assertRaisesRegex(ValueError, "online Control Center"):
                        check(old, **opts, online=True)
            else:
                check(kernel, **opts, online=True)
            for marker in markers:
                with self.subTest(marker=marker), self.assertRaisesRegex(ValueError, "kernel lacks"):
                    check(kernel.replace(marker + b"\0", marker + b"_old\0"), **opts)
            for key in (b"nx-panel=3", b"nx-bl=1", b"backlight=1", b"nx-scroll=1", b"battery=2",
                        b"nx-co=1", b"nx-wait=8", b"adsp=2"):
                with self.subTest(key=key), self.assertRaisesRegex(ValueError, "conflicting built-in"):
                    check(kernel.replace(default, default + b" " + key), **opts)

    def test_screen_settings_requires_simple_keystore(self):
        for flags in ([], ["--keystore"], ["--simple-menu"]):
            with self.subTest(flags=flags), self.assertRaisesRegex(ValueError,
                    "--screen-settings requires --keystore --simple-menu"):
                pack["main"](["unused.img", "kernel", "--screen-settings", "--native-hidpi",
                              "--ssh-on-boot", *flags])

    def test_screen_settings_requires_all_hooks_and_storage(self):
        default = b"owner-staged-apps=1 owner-dataprotect=1 uefi-watchdog=1 gpu-pool=0\0"
        old = default + b"_native_aks_state_enabled\0unixnu_aks_diag\0AppleKeyStore\0"
        markers = [b"_nx_screen_configure", b"_nx_screen_seconds", b"_nx_screen_idle_delay",
                   b"/private/var/.nx729j-screen-delay-v1", b"com.apple.private.admin.writeconfig"]
        current = old + b"\0".join(markers) + b"\0"
        check = pack["check_simple_keystore_kernel"]
        check(old)
        check(current)
        check(current, screen_settings=True)
        with self.assertRaisesRegex(ValueError, "screen_settings=true"):
            check(old, screen_settings=True)
        for marker in markers:
            with self.subTest(marker=marker), self.assertRaisesRegex(ValueError, "screen settings support"):
                check(current.replace(marker + b"\0", marker + b"_old\0"), screen_settings=True)
        with self.assertRaisesRegex(ValueError, "conflicting built-in"):
            check(current.replace(b"gpu-pool=0", b"adsp=2"), screen_settings=True)

    def test_simple_keystore_only_adds_registration(self):
        base = pack["edit_menu"](r5_source_menu(), revision=5)
        daily = pack["simple_r5_menu"](base, online=False)
        result = pack["simple_r5_menu"](base, online=False, keystore=True)
        self.assertEqual(result.count(b"offline-key-events=1"), 1)
        self.assertEqual(result.replace(b" offline-key-events=1", b""), daily)
        self.assertLessEqual(len(result), pack["CLUSTER"])
        desktop, off = tomllib.loads(result.decode())["entry"]
        full = pack["edit_r5_menu"](base, keystore=True, native_hidpi=True, ssh_on_boot=True)
        items = tomllib.loads(full.decode())["entry"]
        self.assertEqual(desktop, dict(items[4], id="xnu", title="macOS"))
        self.assertEqual(off, items[-1])
        self.assertEqual(len(desktop["args"]), 996)
        self.assertTrue({"aks=1", "aks-sls=3", "aks-data-identity=2", "aks-keybag=1",
                         "adsp=0", "data-persist=2"} <= set(desktop["args"].split()))
        self.assertNotIn(b"battery=", result)
        self.assertNotIn(b"nx-co=", result)
        self.assertNotIn(b"offline-keystore", result)
        with self.assertRaisesRegex(ValueError, "unexpected R5 menu"):
            pack["simple_r5_menu"](base.replace(b"aks-keybag=1", b"aks-keybag=0"), online=False, keystore=True)
        for bad in (b"offline-key-events=0", b"offline-key-events=1 passcode-reset=1",
                    b"offline-key-events=1 aks-user-notfound=1", b"offline-key-events=1 battery=2"):
            with self.subTest(bad=bad), patch.dict(pack["simple_r5_menu"].__globals__,
                    edit_r5_menu=lambda *a, **kw: full.replace(b"offline-key-events=1", bad)):
                with self.assertRaisesRegex(ValueError, "changed daily"):
                    pack["simple_r5_menu"](base, online=False, keystore=True)

    def test_simple_keystore_preflight(self):
        default = b"owner-staged-apps=1 owner-dataprotect=1 uefi-watchdog=1 gpu-pool=0"
        check = pack["check_simple_keystore_kernel"]
        check(default + b"\0")
        for flag in (b"aks=1", b"aks-keybag=0", b"aks-data-identity=2", b"aks-screen-lock=1",
                     b"passcode-reset=1", b"offline-key-events=1", b"offline-keystore=1", b"data-reset=1",
                     b"nx-co=1", b"adsp=2", b"battery=2"):
            with self.subTest(flag=flag), self.assertRaisesRegex(ValueError, "conflicting built-in"):
                check(default + b" " + flag + b"\0")
        for bad in (b"", default, (default + b"\0") * 2):
            with self.assertRaises(ValueError):
                check(bad)
        build = pack["build"]
        with tempfile.TemporaryDirectory() as folder:
            source = Path(folder) / "mock.img"
            source.write_bytes(b"mock")
            opts = dict(simple_menu=True, keystore=True, native_hidpi=True, ssh_on_boot=True)
            with self.assertRaisesRegex(ValueError, "simple menu requires"):
                build(source, source, **opts)
            with patch.dict(build.__globals__, R5_SHA=pack["sha"](b"mock")):
                for bad in (dict(native_hidpi=False), dict(ssh_on_boot=False), dict(battery="sample"),
                            dict(battery="publish")):
                    with self.subTest(bad=bad), self.assertRaisesRegex(ValueError, "simple menu requires"):
                        build(source, source, **{**opts, **bad})
                with self.assertRaisesRegex(ValueError, "full kernel checks"):
                    build(source, source, test_only=True, **opts)

    def test_native_hidpi_only_changes_display_and_networked_1x_fallback(self):
        raw = r5_source_menu()
        r5 = pack["edit_menu"](raw, revision=5)
        for battery in (None, "online", "sample", "publish"):
            for keystore in (False, True):
                for ssh in (False, True):
                    options = dict(battery=battery, keystore=keystore, ssh_on_boot=ssh)
                    with self.subTest(**options):
                        old = pack["edit_r5_menu"](r5, **options)
                        new = pack["edit_r5_menu"](r5, native_hidpi=True, **options)
                        self.assertNotIn(b"nx-panel=3", new)
                        self.assertNotIn(b"reset", new)
                        self.assertNotIn(b"1760", new)
                        if not keystore:
                            self.assertEqual(new, pack["edit_menu"](raw, revision=5, battery=battery,
                                                                   ssh_on_boot=ssh, native_hidpi=True))
                        a, b = (tomllib.loads(m.decode()) for m in (old, new))
                        before, after = a.pop("entry"), b.pop("entry")
                        self.assertEqual(a, b)
                        self.assertEqual(len(before), len(after))
                        self.assertEqual(after[0], before[0])
                        self.assertEqual(after[-1], before[-1])
                        self.assertTrue(new.startswith(old[:old.index(b'[[entry]]\nid="record"')]))
                        self.assertTrue(new.endswith(old[old.rindex(b"[[entry]]"):]))
                        for i, entry in enumerate(after[1:-1], start=1):
                            expected = before[1 if i == 2 else i]["args"].replace("nx-panel=3", "nx-panel=4")
                            if i == 2:
                                expected = expected.replace("offline-legacy-unit-scale=2", "offline-legacy-unit-scale=1")
                            self.assertEqual(entry, dict(before[i], args=expected, title=entry["title"]))
                            self.assertIn("Native 1x" if i == 2 else "Native 2x", entry["title"])
                            self.assertEqual(" SSH" in entry["title"], "enable-jobs=com.openssh.sshd" in expected)
                            self.assertIn("nx-panel=4", expected.split())
                            self.assertLessEqual(len(expected), 1000)
                        self.assertTrue({"wifi=5", "nx-dma=1", "nx-wcn-power=1", "ethernet=1"} <=
                                        set(after[2]["args"].split()))
                        if not ssh:
                            self.assertNotIn(b"enable-jobs", new)
                        if ssh and keystore and battery == "online":
                            self.assertEqual(len(new), 6901)
                            self.assertEqual([len(e["args"]) for e in after[:-1]], [962, 975, 975, 999, 1000, 996])
                            self.assertEqual([e["title"] for e in after[1:-1]],
                                             ["macOS - Native 2x SSH", "macOS - Native 1x SSH",
                                              "Native 2x Linux Wi-Fi", "Native 2x Battery SSH - manual",
                                              "Native 2x KeyStore SSH"])

    def test_native_hidpi_rejects_old_kernel_or_malformed_display(self):
        check = pack["check_native_hidpi_kernel"]
        check(b"NX729J native 2x scale=%u\0")
        for old in (b"", b"NX729J native", b"nx-panel\0offline-legacy-unit-scale\0"):
            with self.assertRaisesRegex(ValueError, "native 2x"):
                check(old)
        raw = r5_source_menu()
        with self.assertRaisesRegex(ValueError, "requires R5"):
            pack["edit_menu"](raw, revision=4, native_hidpi=True)
        r5 = pack["edit_menu"](raw, revision=5)
        for switch in (b"nx-panel=4", b"offline-legacy-unit-scale=2", b"dpu-scanout=0",
                       b"fb-gpu=0", b"offline-legacy-phase=4", b"nx-wcn-power=1", b"nx-touch=2"):
            with self.subTest(switch=switch), self.assertRaises(ValueError):
                pack["native_hidpi_menu"](r5.replace(switch, b""))
        with self.assertRaises(ValueError):
            pack["native_hidpi_menu"](r5.replace(b"nx-panel=3", b"nx-panel=3 nx-panel=4"))

    def test_r5_upgrade_keeps_both_isolated_from_normal_boot(self):
        r5 = pack["edit_menu"](r5_source_menu(), revision=5)
        self.assertEqual(pack["edit_r5_menu"](r5), r5)
        aks = runpy.run_path(str(Path(__file__).resolve().parents[1] / "scripts/nx729j-aks-menu.py"))
        self.assertEqual((pack["R5_SHA"], pack["R5_MENU_SHA"]), (aks["R5_SHA"], aks["MENU_SHA"]))
        for ssh in (False, True):
            self.assertEqual(pack["edit_r5_menu"](r5, keystore=True, ssh_on_boot=ssh),
                             aks["edit_menu"](r5, ssh_on_boot=ssh))
            for mode in (None, "online", "sample", "publish"):
                with self.subTest(ssh=ssh, mode=mode):
                    menu = pack["edit_r5_menu"](r5, battery=mode, ssh_on_boot=ssh)
                    self.assertEqual(menu, pack["edit_menu"](r5_source_menu(), revision=5, battery=mode,
                                                             ssh_on_boot=ssh))
        result = pack["edit_r5_menu"](r5, battery="online", keystore=True, ssh_on_boot=True)
        cfg = tomllib.loads(result.decode())
        self.assertEqual(len(result), 6915)
        self.assertLessEqual(len(result), 4 * pack["CLUSTER"])
        self.assertEqual([e["id"] for e in cfg["entry"]],
                         ["xnu", "record", "native", "linuxfw", "battery", "keystore", "shutdown"])
        self.assertEqual([len(e["args"]) for e in cfg["entry"][:-1]], [962, 975, 996, 999, 1000, 996])
        self.assertEqual(cfg["boot"]["default"], "shutdown")
        self.assertNotIn(b"reset", result)
        for i, e in enumerate(cfg["entry"][:-1]):
            tokens = e["args"].split()
            self.assertEqual(len(tokens), len({t.partition("=")[0] for t in tokens}))
            self.assertEqual("enable-jobs=com.openssh.sshd" in tokens, i in (1, 4, 5))
            self.assertEqual("offline-key-events=1" in tokens, i == 5)
            self.assertEqual("nx-co=1" in tokens, i == 4)
            self.assertEqual("battery=2" in tokens, i == 4)
            self.assertEqual("nx-lfw=1" in tokens, i == 3)
            self.assertTrue({"data-persist=2", "native-ufs-root=1", "usb=0"} <= set(tokens))
        self.assertEqual(cfg["entry"][5]["args"].replace(" offline-key-events=1", ""),
                         cfg["entry"][1]["args"])
        cfg["entry"].pop(5)
        self.assertEqual(cfg, tomllib.loads(pack["edit_menu"](r5_source_menu(), revision=5, battery="online",
                                                              ssh_on_boot=True).decode()))

    def test_r5_upgrade_rejects_changed_menu_or_unsafe_options(self):
        r5 = pack["edit_menu"](r5_source_menu(), revision=5)
        for bad in (r5 + b"\n", r5.replace(b"data-persist=2", b"data-reset=1"),
                    r5.replace(b"aks=1", b"offline-key-events=1"), r5.replace(b"wifi=5", b"wifi=0"),
                    pack["edit_r5_menu"](r5, keystore=True)):
            with self.assertRaisesRegex(ValueError, "unexpected R5 menu"):
                pack["edit_r5_menu"](bad, keystore=True, ssh_on_boot=True)
        with self.assertRaisesRegex(ValueError, "conflicting boot policy"):
            pack["ssh_menu"](r5.replace(b"wifi=0", b"wifi=0 offline-key-events=1", 1))
        with tempfile.TemporaryDirectory() as temp:
            source = Path(temp) / "source.img"
            source.write_bytes(b"old")
            with self.assertRaisesRegex(ValueError, "overwrite"):
                pack["build"](source, source, source)
            with self.assertRaisesRegex(ValueError, "requires the original R5"):
                pack["build"](source, source, keystore=True)
            with patch.dict(pack["build"].__globals__, R5_SHA=pack["sha"](b"old")):
                with self.assertRaisesRegex(ValueError, "full kernel checks"):
                    pack["build"](source, source, test_only=True)
            self.assertEqual(source.read_bytes(), b"old")

    def test_r5_firmware_and_keystore_guards(self):
        check = pack["check_r5_kernel"]
        source = (Path(__file__).resolve().parents[1] / "package/NxWifiFirmware.c").read_bytes()
        hashes = re.findall(rb'"([0-9a-f]{64})"', source)
        radio = [b"_nx_wifi_select", b"_nx_wifi_read", b"image/kiwi/amss20.bin", b"nx-lfw"]
        aks = [b"offline-key-events", b"_native_keyevents_allocate", b"_native_keyevents_stage",
               b"_native_aks_state_enabled", b"unixnu_aks_diag", b"AppleKeyStore"]
        kernel = b"\0".join(radio + hashes) + b"\0"
        check(kernel)
        with self.assertRaisesRegex(ValueError, "AppleKeyStore"):
            check(kernel, keystore=True)
        complete = kernel + b"\0".join(aks) + b"\0"
        check(complete, keystore=True)
        for marker in radio + aks:
            with self.subTest(marker=marker), self.assertRaises(ValueError):
                check(complete.replace(marker + b"\0", marker + b"_old\0"), keystore=True)
        with self.assertRaisesRegex(ValueError, "WCN7850"):
            check(b"\0".join(radio + aks) + b"\0", keystore=True)

    def test_combined_menu_extends_fragmented_fat_safely(self):
        r5 = pack["edit_menu"](r5_source_menu(), revision=5)
        full = pack["edit_r5_menu"](r5, battery="online", keystore=True, ssh_on_boot=True)
        size, end, offset = pack["CLUSTER"], pack["END"], pack["offset"]
        links = [end] * 16
        raw = bytearray(offset(len(links)))
        links[8], links[9], links[13] = 9, 13, end
        pos, name = pack["MENU"]
        raw[pos:pos + len(name)] = name
        struct.pack_into("<HI", raw, pos + 26, 8, len(r5))
        cells = [8, 9, 13]
        for i, cell in enumerate(cells):
            raw[offset(cell):offset(cell + 1)] = r5[i * size:(i + 1) * size].ljust(size, b"\0")
        raw[offset(10):offset(13)] = b"A" * (3 * size)
        self.assertEqual(pack["read_file"](raw, links, pack["MENU"]), (cells, r5))
        with self.assertRaisesRegex(ValueError, "no free space"):
            pack["replace_file"](raw, links, pack["MENU"], cells, full)
        self.assertEqual(pack["read_file"](raw, links, pack["MENU"]), (cells, r5))
        links[15] = 0
        result = pack["replace_file"](raw, links, pack["MENU"], cells, full)
        self.assertEqual(result, [8, 9, 13, 15])
        self.assertEqual(pack["read_file"](raw, links, pack["MENU"]), (result, full))
        self.assertEqual(raw[offset(10):offset(13)], b"A" * (3 * size))
        self.assertEqual(struct.unpack_from("<II", raw, 1000), (0, 0xffffffff))
        for table in pack["FAT"]:
            self.assertEqual(struct.unpack_from("<16I", raw, table), tuple(links))

    def test_fixed_r5_payloads_guard_addon_and_seed(self):
        snapshot = pack["fixed_payloads"]
        entries = pack["FIXED_PAYLOADS"]
        links = [pack["END"]] * 18
        raw = bytearray(pack["offset"](len(links)))
        for n, (pos, name) in enumerate(entries, 8):
            raw[pos:pos + len(name)] = name
            struct.pack_into("<HI", raw, pos + 26, n, 1)
            raw[pack["offset"](n)] = n
        with self.assertRaisesRegex(ValueError, "GPU/WCN7850"):
            snapshot(raw, links)
        with patch.dict(snapshot.__globals__, R5_ADDON_SHA=pack["sha"](bytes([8]))):
            saved = snapshot(raw, links)
            raw[pack["offset"](10)] ^= 1
            self.assertNotEqual(snapshot(raw, links), saved)
            raw[pack["offset"](8)] ^= 1
            with self.assertRaisesRegex(ValueError, "GPU/WCN7850"):
                snapshot(raw, links)

    def test_ssh_does_not_spread_to_other_profiles(self):
        raw = r5_source_menu()
        for mode in (None, "online", "sample", "publish"):
            original = pack["edit_menu"](raw, revision=5, battery=mode)
            self.assertNotIn(b"enable-jobs", original)
            b = pack["edit_menu"](raw, revision=5, battery=mode, ssh_on_boot=True)
            before, after = [tomllib.loads(v.decode())["entry"] for v in (original, b)]
            for left, right in zip(before, after):
                if left["id"] == "record" or (left["id"] == "battery" and mode == "online"):
                    self.assertLessEqual(len(right["args"]), 1000)
                    self.assertEqual(right["args"].split().count("enable-jobs=com.openssh.sshd"), 1)
                    self.assertIn("wifi=5", right["args"].split())
                    self.assertIn("fb-gpu=0", right["args"].split())
                else:
                    self.assertEqual(left, right)
            if mode == "online":
                self.assertEqual(len(after[4]["args"]), 1000)
                self.assertIn("nx-co=1", after[4]["args"].split())
                self.assertIn("log-audio=1", after[4]["args"].split())

    def test_ssh_fails_closed(self):
        raw = r5_source_menu()
        with self.assertRaises(ValueError):
            pack["edit_menu"](raw, revision=4, ssh_on_boot=True)
        base = pack["edit_menu"](raw, revision=5, battery="online")
        for token in (b"enable-jobs=other", b"disable-jobs=com.openssh.sshd", b"setup=1",
                      b"data-reset=1", b"extra=1"):
            with self.subTest(token=token), self.assertRaises(ValueError):
                pack["ssh_menu"](base.replace(b"nx-co=1", b"nx-co=1 " + token))
        for token in (b"fb-half=0", b"fb-bgra=1", b"fb-gpu=0", b"nx-touch=2", b"uefi-watchdog=1"):
            with self.subTest(token=token), self.assertRaises(ValueError):
                pack["ssh_menu"](base.replace(token, b""))
        markers = [b"enable-jobs\0", b"_sheng_boot_watchdog_policy\0",
                   b"/private/var/db/com.apple.xpc.launchd/disabled.plist\0"]
        check = pack["check_ssh_kernel"]
        kernel = b"".join(markers)
        check(kernel)
        for bad in [kernel + b"fb-bgra\0"] + [kernel.replace(m, b"") for m in markers]:
            with self.assertRaises(ValueError):
                check(bad)

    def test_online_battery_menu_preserves_real_r5_layout(self):
        raw = r5_source_menu()
        normal = pack["edit_menu"](raw, revision=5)
        self.assertEqual(pack["sha"](normal), "1c4370141f86f2646784bf5fc74a5e437a0eebe10f2fe8dd23f7c8fd87ac5745")
        self.assertEqual(len(normal), 4659)
        online = pack["edit_menu"](raw, revision=5, battery="online")
        self.assertTrue(online.startswith(normal[:normal.rindex(b"[[entry]]")]))
        self.assertLessEqual(len(online), 3 * pack["CLUSTER"])
        cfg = tomllib.loads(online.decode())
        self.assertEqual([len(e["args"]) for e in cfg["entry"][:-1]], [962, 990, 996, 999, 991])
        test = cfg["entry"].pop(4)
        self.assertEqual(cfg, tomllib.loads(normal.decode()))
        self.assertEqual(cfg["boot"]["default"], "shutdown")
        self.assertNotIn(b"nx-co", normal)
        record = cfg["entry"][1]
        expected = (record["args"].replace(" dpu-ubwc=0 dpu-vblank=0", "").replace("adsp=0", "adsp=2")
                    .removesuffix(" log-wifi=1") + " battery=2 als=0 nx-co=1 log-audio=1")
        self.assertEqual(test, dict(record, id="battery", title="Battery SSH - manual", args=expected))
        self.assertNotIn("nx-batt-ps", test["args"])
        for mode in ("sample", "publish"):
            isolated = pack["edit_menu"](raw, revision=5, battery=mode)
            self.assertNotIn(b"nx-co", isolated)
            self.assertNotIn(b"Battery SSH", isolated)

    def test_online_battery_rejects_conflicts(self):
        raw = r5_source_menu()
        for token in (b"nx-co=1", b"nx-co=0", b"nx-batt-ps=1", b"battery=2", b"nx-rsc-owner=1",
                      b"adsp-fw=bad", b"als=0", b"nx-acm-preflight=1", b"log-audio=0", b"nx-lfw=1"):
            with self.subTest(token=token), self.assertRaisesRegex(ValueError, "unsafe XNU entry|battery profile"):
                pack["edit_menu"](raw.replace(b"wifi=5", b"wifi=5 " + token), revision=5, battery="online")
        for key in (b"dpu-ubwc", b"dpu-vblank", b"dpu-scanout", b"cam", b"usb", b"adsp", b"audio"):
            with self.subTest(key=key), self.assertRaises(ValueError):
                pack["edit_menu"](raw.replace(key + b"=0", key + b"=1"), revision=5, battery="online")
        with self.assertRaises(ValueError):
            pack["edit_menu"](raw.replace(b"wifi=0", b"wifi=0 nx-co=1", 1), revision=5)
        with self.assertRaises(ValueError):
            pack["edit_menu"](raw, revision=4, battery="online")

    def test_isolated_battery_entry(self):
        common = ("data-persist=2 wifi=0 nx-touch=2 buttons=2 native-ufs-root=1 native-ufs-coherent=0 "
                  "memory-outside=0 board-clock=0 usb=0 adsp=0 audio=0 cam=0 cpufreq=0 platform-sleep=0 "
                  "dpu-scanout=0 ethernet=1 gpu-addon=1 log=1 nx-panel=3")
        record = common.replace("wifi=0", "wifi=5 nx-wcn-power=1")
        header = '[boot]\ntimeout=-1\nfallback_timeout=120\ndefault="shutdown"\n'
        entry = ('[[entry]]\nid="{0}"\ntitle="{0}"\ntype="xnu"\npath="Payloads/kernel.macho"\n'
                 'initrd="Payloads/scratch-data.img"\nargs="{1}"\n')
        raw = (header + entry.format("xnu", common) + entry.format("record", record)
               + entry.format("native", common) + '[[entry]]\nid="shutdown"\naction="shutdown"\n')

        def profile(src=raw, mode=None, revision=5):
            return tomllib.loads(pack["edit_menu"](src.encode(), revision=revision, battery=mode).decode())
        normal = profile()
        for mode in ("sample", "publish"):
            cfg = profile(mode=mode)
            test = cfg["entry"].pop(4)
            self.assertEqual(cfg, normal)
            self.assertEqual(test["id"], "battery")
            tokens = test["args"].split()
            self.assertTrue({"wifi=0", "adsp=2", "audio=0", "als=0", "sheng-video=0", "usb=0",
                             "nx-touch=2", "battery=2", "log-audio=1", "ethernet=0", "data-persist=2"} <= set(tokens))
            self.assertEqual("nx-batt-ps=1" in tokens, mode == "publish")
            keys = [a.partition("=")[0] for a in tokens]
            self.assertEqual(len(keys), len(set(keys)))
            self.assertFalse({"nx-dma", "nx-wcn-power", "nx-lfw", "log-wifi", "data-reset"} & set(keys))
        for conflict in ("nx-rsc-owner=1", "adsp-fw=bad", "nx-rails=1", "battery=1", "nx-batt-ps=1",
                         "bluetooth=1", "als=1", "keyboard=1", "gpu-pool=1", "dp=1", "log-audio=0"):
            with self.subTest(conflict=conflict), self.assertRaises(ValueError):
                profile(raw.replace("wifi=5", "wifi=5 " + conflict), "publish")
        for key in ("adsp=0", "memory-outside=0", "audio=0", "nx-touch=2", "cam=0", "cpufreq=0"):
            with self.subTest(key=key), self.assertRaises(ValueError):
                profile(raw.replace(key, ""), "sample")
        with self.assertRaises(ValueError):
            profile(mode="sample", revision=4)
        with self.assertRaises(ValueError):
            profile(mode="other")

    def test_reject_partial_battery_kernel(self):
        markers = [b"_nx_battery_copy", b"_nx_battery_text", b"_nx_battery_channel_registered",
                   b"_nx_power_source_start", b"_nx_touch_supply_ready", b"nx-batt-ps", b"NxPowerSource",
                   b"nxbat", b"NX729J requires modem:", b"NXADSP preflight st=", b"NXBAT registered=",
                   b"_nx_adsp_preflight", b"_nx_battery_prev_text", b"nxprevbat"]
        kernel = b"\0".join(markers) + b"\0"
        check = pack["check_battery_kernel"]
        extra = [b"_nx_wifi_adsp_claim", b"_nx_battery_request", b"nxbat_start", b"nx-co",
                 b"nx-online-v2:gpu-pool"]
        online = kernel + b"\0".join(extra) + b"\0"
        legacy = kernel + b"\0".join(extra[:-1]) + b"\0"
        check(legacy)
        with self.assertRaisesRegex(ValueError, "online GPU pool policy"):
            check(legacy, "online")
        check(kernel)
        with self.assertRaises(ValueError):
            check(kernel, "online")
        for mode in ("sample", "publish", "online"):
            candidate = online if mode == "online" else kernel
            check(candidate, mode)
            for marker in markers:
                with self.subTest(mode=mode, marker=marker), self.assertRaises(ValueError):
                    check(candidate.replace(marker + b"\0", b"x\0"), mode)
        for marker in extra + [b"_nx_battery_prev_text", b"nxprevbat"]:
            with self.subTest(marker=marker), self.assertRaises(ValueError):
                check(online.replace(marker + b"\0", marker + b"_old\0"), "online")

    def test_report_version(self):
        marker = b"_nx_wifi_dma_diag\0"
        fmt = b"smmu cr=%08x id=%08x/%08x/%08x pick=%u/%u/%u/%u fail=%x diff=%x skip=%x"
        r2 = fmt + b"\0"
        r3 = fmt + b" ctl=%08x/%08x fsr=%08x\0"
        r4 = r3[:-1] + b" tcr2=%08x\nqmi=%08x/%08x/%08x/%08x match=%d owner=%d\0"
        r5 = r4[:-1] + b" cap=%x/%04x fw=%u/%d src=%u sub=%08x\0"
        revision = pack["wifi_revision"]
        self.assertEqual(revision(b"old"), 1)
        self.assertEqual(revision(marker + r2), 2)
        self.assertEqual(revision(r3 + marker), 3)
        self.assertEqual(revision(marker + r4), 4)
        self.assertEqual(revision(marker + r5), 5)
        for partial in (marker, r2, r3, r4, r5, marker + fmt, marker + r2 + r3, marker + r3[:-1],
                        marker + r5[:-1], marker + r5.replace(b" fw=%u/%d", b""),
                        marker + r5.replace(b" sub=%08x", b" sub=%x"), marker + r4 + r5,
                        marker + r3 + r4, marker + r4[:-1], marker + r4[:-1] + b"\n\0",
                        marker + r4.replace(b" tcr2=%08x", b""), marker + r4.split(b"\n")[0] + b"\0",
                        marker + r4.replace(b" owner=%d", b""), marker + r4.replace(b"match=%d", b"match=%u"),
                        marker + fmt + b" ctl=%08x\0", marker + r3[:-1] + b" extra\0"):
            with self.subTest(partial=partial), self.assertRaises(ValueError):
                revision(partial)

    def test_wlan_adt(self):
        edit = pack["add_wlan"]
        fixture = bytearray(18984)
        struct.pack_into("<II", fixture, 15844, 5, 3)
        fixture[15888:15895] = b"arm-io\0"
        fixture[16732:16740] = b"nextnode"
        expected = bytearray(fixture)
        struct.pack_into("<I", expected, 15848, 4)
        expected[16732:16732] = (struct.pack("<II32sI8s", 2, 0, b"name", 5, b"wlan") +
                                  struct.pack("<32sI16s", b"compatible", 13, b"qcom,wcn7850"))
        with self.assertRaises(ValueError):
            edit(fixture)
        with patch.dict(edit.__globals__, BASE_ADT_SHA=pack["sha"](fixture),
                        WLAN_ADT_SHA=pack["sha"](expected)):
            self.assertEqual(edit(fixture), expected)
            self.assertEqual(len(fixture), 18984)
            with self.assertRaises(ValueError):
                edit(expected)
            fixture[0] ^= 1
            with self.assertRaises(ValueError):
                edit(fixture)

    def test_reject_unrecognized_base(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            source, target = root / "wrong.img", root / "out.img"
            source.write_bytes(bytes(4096))
            with self.assertRaisesRegex(ValueError, "unexpected build"):
                pack["build"](source, root / "kernel.out", target)
            self.assertFalse(target.exists())

    def test_cycle_crosslink_bounds_and_length(self):
        end = pack["END"]
        for bad, count in [([3, 2], 2), ([end, 2], 1), ([3, end, 3], 2), ([5], 1),
                           ([0], 1), ([3, end], 1), ([end], 2)]:
            with self.assertRaises(ValueError):
                pack["chain"]([end, end, *bad], 2, count * 2048)

    def test_fragmented_resize_and_fsinfo(self):
        offset, end, kernel = pack["offset"], pack["END"], pack["KERNEL"]
        links = [end, end, end, end, end, end, 8, end, end, 0, end, 0]
        raw = bytearray(offset(len(links)))
        pos, name = kernel
        raw[pos:pos + len(name)] = name
        struct.pack_into("<HI", raw, pos + 26, 6, 4096)
        raw[offset(7):offset(8)] = b"X" * 2048
        for data, cells, free in [(b"Y" * 8000, [6, 8, 9, 11], 0), (b"Z" * 20, [6], 3)]:
            old, _ = pack["read_file"](raw, links, kernel)
            self.assertEqual(pack["replace_file"](raw, links, kernel, old, data), cells)
            self.assertEqual(pack["read_file"](raw, links, kernel), (cells, data))
            self.assertEqual(raw[offset(7):offset(8)], b"X" * 2048)
            for table in pack["FAT"]:
                self.assertEqual(struct.unpack_from("<12I", raw, table), tuple(links))
            self.assertEqual(struct.unpack_from("<II", raw, 1000), (free, 8 if free else 0xffffffff))
        self.assertFalse(any(raw[offset(8):offset(10)]))

    def test_firmware_choices(self):
        header = '[boot]\ntimeout=-1\nfallback_timeout=120\ndefault="shutdown"\n'
        entry = ('[[entry]]\nid="{0}"\ntitle="{0}"\ntype="xnu"\npath="Payloads/kernel.macho"\n'
                 'initrd="Payloads/scratch-data.img"\nargs="data-persist=2 wifi={1}"\n')
        power = "5 nx-wcn-power=1 native-ufs-coherent=0 ethernet=1 gpu-addon=1 usb=0"
        raw = (header + entry.format("xnu", "0") + entry.format("record", power)
               + entry.format("native", "0") + '[[entry]]\nid="shutdown"\naction="shutdown"\n')
        expected = tomllib.loads(raw)
        expected["entry"][1].update(title="macOS - WCN7850",
                                    args=f"data-persist=2 wifi={power} sheng-video=0 nx-dma=1 log-wifi=1")
        self.assertEqual(tomllib.loads(pack["edit_menu"](raw.encode()).decode()), expected)
        for revision in (2, 3, 4):
            expected["entry"][1]["title"] = f"macOS - WCN7850 R{revision}"
            menu = pack["edit_menu"](raw.encode(), revision=revision)
            self.assertEqual(tomllib.loads(menu.decode()), expected)
        record = expected["entry"][1]
        record["title"] = "macOS - WCN7850 R5"
        expected["entry"].insert(3, dict(record, id="linuxfw", title="macOS - R5 Linux Wi-Fi",
                                         args=record["args"] + " nx-lfw=1"))
        menu = pack["edit_menu"](raw.encode(), revision=5)
        self.assertEqual(tomllib.loads(menu.decode()), expected)
        with self.assertRaises(ValueError):
            pack["edit_menu"](raw.encode(), revision=6)
        for key in ("wifi=0", "wifi=5"):
            with self.subTest(key=key), self.assertRaises(ValueError):
                pack["edit_menu"](raw.replace(key, key + " nx-lfw=1").encode(), revision=5)
        # Only the extra choice exceeds the boot-argument budget here.
        boundary = raw.replace("wifi=5", "wifi=5 " + "x" * (999 - len(record["args"])))
        pack["edit_menu"](boundary.encode(), revision=4)
        with self.assertRaises(ValueError):
            pack["edit_menu"](boundary.encode(), revision=5)
        with self.assertRaises(ValueError):
            pack["edit_menu"](b"#" + b"x" * 6144 + b"\n" + raw.encode(), revision=5)
        for bad in ("wifi=1", "wifi=5 wifi=5", "wifi=5 data-reset=1", "wifi=5 " + "x" * 999):
            with self.assertRaises(ValueError):
                pack["edit_menu"](raw.replace("wifi=5", bad).encode())
        for key in ("usb=0", "ethernet=1", "gpu-addon=1", "native-ufs-coherent=0"):
            with self.subTest(key=key), self.assertRaises(ValueError):
                pack["edit_menu"](raw.replace(key, key[:-1] + str(1 - int(key[-1]))).encode())
        for switch in ("nx-kiwi=4", "nx-acm=1", "adsp=3", "cam=1", "cpufreq=1", "bluetooth"):
            with self.subTest(switch=switch), self.assertRaises(ValueError):
                pack["edit_menu"](raw.replace("usb=0", switch).encode())
