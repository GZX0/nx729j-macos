"""Exercise the macOS shell probe with fixtures, without contacting a host."""
from pathlib import Path
import io
import runpy
import shutil
import subprocess
import unittest
from unittest.mock import patch


live = runpy.run_path(str(Path(__file__).resolve().parents[1] / "scripts/nx729j-live.py"))
SHELL = shutil.which("sh") or next((str(p) for p in [Path("C:/Program Files/Git/bin/sh.exe")] if p.is_file()), None)
EXPECTED = (b"touch_mouse=1 touch_screen=0 hid_interface=1 hid_event_child=1\n"
            b"window_server=1 login_window=1 finder=0\n"
            b"en0=1 active=1 ipv4=0 ipv6=0\n")

# Deliberately synthetic text. The tests never start network or SSH tools.
ADDRESS = "192.168.1.23"
TARGET = "local_test@" + ADDRESS
PRINT = "SHA256:" + "x" * 43
KEY = b"ssh-ed25519 " + b"A" * 68
ROW = ADDRESS.encode() + b" " + KEY + b"\n"
KEYGEN = ("256 " + PRINT + " nx729j (ED25519)\n").encode()
WIFI = (b"dma=2 st=17 ep=110717cb bar=4 mhi=21 nw=4 err=0 scans=2 bss=5 frames=1700\n"
        b"clk=0 rails=3f rsc=123456 gpio3=0 enabled=3f\n")
SMMU = (b"smmu cr=002c0406 id=4c017e69/60000046/00005111 "
        b"pick=104/60/255/255 fail=c5fff diff=ffffffff skip=ffffffff\n")
SMMU_R3 = SMMU.rstrip(b"\n") + b" ctl=00000002/00c01027 fsr=00000400\n"
SMMU_R4 = (SMMU_R3.rstrip(b"\n") + b" tcr2=00038061\n"
           b"qmi=00000002/00000004/0000001a/40170200 match=1 owner=0")


class WifiProbe(unittest.TestCase):
    def test_only_fixed_status_fields(self):
        self.assertEqual(live["wifi_report"](WIFI), WIFI.decode().rstrip())
        failed = WIFI.replace(b"dma=2 st=17", b"dma=-23 st=-20").replace(b"mhi=21", b"mhi=-11")
        self.assertEqual(live["wifi_report"](failed), failed.decode().rstrip())
        for bad in (WIFI + b"private", b"banner\n" + WIFI, WIFI.replace(b"bss=5", b"bss=-1"),
                    WIFI.replace(b"2 st=", b"2147483648 st="), WIFI.replace(b"3f\n", b"40\n"),
                    WIFI.replace(b"frames=1700", b"frames=4294967296"), b"\xff", b""):
            with self.assertRaisesRegex(ValueError, "^Unexpected kern.wcn reply. Raw output withheld.$"):
                live["wifi_report"](bad)

    def test_optional_smmu_snapshot(self):
        for line in (SMMU, SMMU_R3, b"smmu cr=00000000 id=00000000/00000000/00000000 "
                                    b"pick=0/0/0/0 fail=0 diff=0 skip=0\n"):
            for reply in (WIFI + line, WIFI + line.rstrip(b"\n")):
                self.assertEqual(live["wifi_report"](reply), reply.decode().rstrip())

    def test_r4_qmi_snapshot(self):
        for match in (b"-1", b"0", b"1"):
            for owner in (b"-1", b"0", b"1"):
                report = WIFI + SMMU_R4.replace(b"match=1 owner=0", b"match=" + match + b" owner=" + owner)
                for reply in (report, report + b"\n"):
                    self.assertEqual(live["wifi_report"](reply), report.decode())

    def test_r5_fw_status(self):
        suffix = b" cap=5/0000 fw=3/-110 src=1 sub=110717cb"
        for good in (suffix, suffix.replace(b"3/-110", b"7/0"), suffix.replace(b"src=1", b"src=0")):
            data = WIFI + SMMU_R4 + good
            self.assertEqual(live["wifi_report"](data + b"\n"), data.decode())
        for old, new in ((b"cap=5", b"cap=8"), (b"/0000", b"/FF00"), (b"fw=3", b"fw=8"),
                         (b"-110", b"-32769"), (b"-110", b"1"), (b"src=1", b"src=2"),
                         (b"110717cb", b""), (b"110717cb", b"110717cb private")):
            with self.assertRaises(ValueError):
                live["wifi_report"](WIFI + SMMU_R4 + suffix.replace(old, new))

    def test_smmu_bad_ranges_format_or_extra_output(self):
        invalid = [SMMU.replace(b"104/60/255/255", pick) for pick in
                   (b"105/60/255/255", b"104/61/255/255", b"104/60/256/255",
                    b"104/60/255/256", b"0/0/-1/0", b"0/0/0")]
        invalid.extend(SMMU.replace(old, new) for old, new in (
            (b"002c0406", b"2c0406"), (b"4c017e69", b"4C017E69"),
            (b"00005111", b"000005111"), (b"c5fff", b"c6000"),
            (b"diff=f", b"diff=ff"), (b"skip=f", b"skip=ff")))
        invalid.extend((SMMU + SMMU, SMMU + b"\n", SMMU + b"ssid=private\n",
                        SMMU.rstrip(b"\n") + b" extra=0", b"\n" + SMMU))
        invalid.extend(SMMU_R3.replace(old, new) for old, new in (
            (b"ctl=00000002/", b"ctl="), (b"ctl=0", b"ctl="), (b"00c01027", b"00C01027"),
            (b" fsr=00000400", b""), (b"fsr=0", b"fsr=00"), (b" ctl=", b"\nctl="),
            (b"\n", b" extra=0\n")))
        invalid.append(b"ctl=00000002/00c01027 fsr=00000400\n")
        invalid.extend(SMMU_R4.replace(old, new) for old, new in (
            (b" tcr2=00038061", b""), (b"00038061", b"38061"), (b"\nqmi=", b" qmi="),
            (b"qmi=00000002/", b"qmi="), (b"qmi=", b"qmi=00000000/"), (b"1a/", b"1A/"),
            (b"40170200", b"401702000"), (b"match=1", b"match=-2"), (b"match=1", b"match=01"),
            (b"owner=0", b"owner=-0"), (b"owner=0", b"owner=2"), (b" owner=0", b"")))
        invalid.extend((SMMU_R4.split(b"\n")[0], SMMU_R4.split(b"\n")[1], SMMU_R4 + b"\n\n",
                        SMMU_R4 + b"\nssid=private", SMMU_R4 + b" extra=0"))
        for line in invalid:
            with self.subTest(line=line), self.assertRaisesRegex(
                    ValueError, "^Unexpected kern.wcn reply. Raw output withheld.$"):
                live["wifi_report"](WIFI + line)

    def test_key_session(self):
        with patch("subprocess.run") as run:
            run.return_value.stdout = WIFI
            self.assertEqual(live["collect"]("redmagic", wifi=True), WIFI.decode().rstrip())
            self.assertEqual(run.call_args.kwargs["input"], b"/usr/sbin/sysctl -n kern.wcn\n")
            self.assertIn("BatchMode=yes", run.call_args.args[0])
            self.assertIn("StrictHostKeyChecking=yes", run.call_args.args[0])

    def test_fingerprint_session(self):
        with patch("subprocess.run") as run, patch("sys.stdout", io.StringIO()) as out:
            run.side_effect = [subprocess.CompletedProcess([], 0, x) for x in (ROW, KEYGEN, WIFI)]
            self.assertEqual(live["main"](["--connect", TARGET, "--fingerprint", PRINT, "--wifi"]), 0)
            cmd = run.call_args.args[0]
            self.assertEqual(cmd[-3:], ["-n", TARGET, "/usr/sbin/sysctl -n kern.wcn"])
            self.assertIn("-T", cmd)
            self.assertIn("StrictHostKeyChecking=yes", cmd)
            self.assertEqual(out.getvalue(), WIFI.decode())


class InteractiveLan(unittest.TestCase):
    def test_only_explicit_lan_address_and_full_fingerprint(self):
        with patch("subprocess.run") as run:
            for target in ("", ADDRESS, "root@example.org", "unixnu@10.0.0.0/24",
                           "-option@10.1.2.3", "test@127.0.0.1", "test@169.254.3.1",
                           "test@8.8.8.8", "test@172.32.3.1", TARGET + ":22", TARGET + "\n"):
                with self.subTest(target=target), self.assertRaises(ValueError):
                    live["connect"](target, PRINT)
            for value in ("", PRINT[:-1], PRINT + "=", PRINT + "\n", "MD5:" + "1" * 32):
                with self.assertRaises(ValueError):
                    live["connect"](TARGET, value)
            with patch("sys.stderr", io.StringIO()):
                for args in (["--connect", TARGET], ["--fingerprint", PRINT],
                             ["--connect", TARGET, "--ssh", "alias", "--fingerprint", PRINT]):
                    with self.assertRaises(SystemExit):
                        live["main"](args)
            run.assert_not_called()

    def test_mismatch_never_opens_session(self):
        for scan in (b"", ROW + ROW, b"@cert-authority " + ROW, ROW + b"extra",
                     ROW.replace(ADDRESS.encode(), b"192.168.1.33"),
                     ROW.replace(b"ssh-ed25519", b"ssh-rsa")):
            with patch("subprocess.run") as run, self.assertRaises(ValueError):
                run.return_value.stdout = scan
                live["connect"](TARGET, PRINT)
            self.assertEqual(run.call_count, 1)
        with patch("subprocess.run") as run, patch("tempfile.TemporaryDirectory") as temp:
            run.side_effect = [subprocess.CompletedProcess([], 0, ROW),
                               subprocess.CompletedProcess([], 0, KEYGEN.replace(b"x", b"y"))]
            with self.assertRaisesRegex(ValueError, "mismatch"):
                live["connect"](TARGET, PRINT)
            self.assertEqual(run.call_count, 2)
            temp.assert_not_called()

    def test_openssh_errors_stop_before_login(self):
        for prefix in ([], [subprocess.CompletedProcess([], 0, ROW)]):
            for error in (FileNotFoundError("private path"),
                          subprocess.TimeoutExpired(["tool", TARGET], 5),
                          subprocess.CalledProcessError(1, ["tool", TARGET])):
                with patch("subprocess.run", side_effect=[*prefix, error]) as run, \
                        patch("tempfile.TemporaryDirectory") as temp, \
                        self.assertRaises(SystemExit) as err:
                    live["main"](["--connect", TARGET, "--fingerprint", PRINT])
                self.assertEqual(run.call_count, len(prefix) + 1)
                temp.assert_not_called()
                self.assertIn("OpenSSH failed", str(err.exception))
                self.assertNotIn("private path", str(err.exception))
                self.assertNotIn(TARGET, str(err.exception))

    def test_session_has_one_private_temporary_host_file(self):
        for fail in (True, False):
            calls = []
            saved = []

            def simulate(args, **kwargs):
                calls.append(args[0])
                if args[0] == "ssh-keyscan":
                    self.assertEqual(args[1:], ["-4", "-T", "5", "-t", "ed25519", ADDRESS])
                    self.assertEqual(kwargs["stdin"], subprocess.DEVNULL)
                    return subprocess.CompletedProcess(args, 0, ROW)
                if args[0] == "ssh-keygen":
                    self.assertEqual(kwargs["input"], KEY + b" nx729j\n")
                    return subprocess.CompletedProcess(args, 0, KEYGEN)
                self.assertEqual(args[:3], ["ssh", "-F", "none"])
                self.assertEqual(args[-1], TARGET)
                self.assertEqual(set(kwargs), {"cwd"})
                for flag in ("UserKnownHostsFile=known_hosts", "GlobalKnownHostsFile=none",
                             "StrictHostKeyChecking=yes", "UpdateHostKeys=no",
                             "HostKeyAlgorithms=ssh-ed25519", "VerifyHostKeyDNS=no",
                             "ForwardAgent=no", "ForwardX11=no", "ClearAllForwardings=yes", "-t"):
                    self.assertIn(flag, args)
                saved.append(Path(kwargs["cwd"]) / "known_hosts")
                self.assertEqual(saved[0].read_bytes(), ROW)
                if fail:
                    raise OSError("private path")
                return subprocess.CompletedProcess(args, 7)

            with patch("subprocess.run", side_effect=simulate):
                args = ["--connect", TARGET, "--fingerprint", PRINT]
                if fail:
                    with self.assertRaises(SystemExit) as err:
                        live["main"](args)
                    self.assertNotIn("private", str(err.exception))
                else:
                    self.assertEqual(live["main"](args), 7)
            self.assertEqual(calls, ["ssh-keyscan", "ssh-keygen", "ssh"])
            self.assertFalse(saved[0].parent.exists())


class ForwardedUsbMux(unittest.TestCase):
    target = "local_test@127.0.0.1"
    cli = ["--connect", target, "--fingerprint", PRINT, "--via-usbmux", "2222"]
    row = b"[127.0.0.1]:2222 " + KEY + b"\n"

    def test_explicit_loopback_forward_only(self):
        with patch("subprocess.run") as run, patch("sys.stderr", io.StringIO()):
            for args in (["--via-usbmux", "2222"], ["--ssh", "alias", "--via-usbmux", "2222"],
                         ["--connect", self.target, "--via-usbmux", "2222"],
                         [*self.cli[:-2], "--via-usb", "2222"], self.cli[:-2],
                         ["--connect", self.target, "--fingerprint", PRINT[:-1], *self.cli[-2:]]):
                with self.subTest(args=args), self.assertRaises(SystemExit):
                    live["main"](args)
            for port in ("", "-1", "0", "22", "65536", "00022", "+2222", "2222:22",
                         "1.5", "2222\n", "2222 -o", "１２３４"):
                with self.subTest(port=port), self.assertRaises(SystemExit):
                    live["main"]([*self.cli[:-1], port])
            for target in (TARGET, "127.0.0.1", "user@localhost", "user@127.0.0.2",
                           "user@127.1", "user@::1", self.target + ":2222", self.target + "\n"):
                with self.subTest(target=target), self.assertRaises(SystemExit):
                    live["main"](["--connect", target, *self.cli[2:]])
            run.assert_not_called()

    def test_wrong_endpoint_or_fingerprint_never_opens_login(self):
        for row in (ROW, self.row + self.row, self.row.replace(b"[127.0.0.1]:2222", b"127.0.0.1"),
                    self.row.replace(b"2222", b"2223"), self.row.replace(b"127.0.0.1", b"127.0.0.2")):
            with patch("subprocess.run") as run, self.assertRaises(SystemExit):
                run.return_value.stdout = row
                live["main"](self.cli)
            self.assertEqual(run.call_count, 1)
        with patch("subprocess.run") as run, patch("tempfile.TemporaryDirectory") as temp:
            run.side_effect = [subprocess.CompletedProcess([], 0, self.row),
                               subprocess.CompletedProcess([], 0, KEYGEN.replace(b"x", b"y"))]
            with self.assertRaisesRegex(SystemExit, "mismatch"):
                live["main"](self.cli)
            self.assertEqual(run.call_count, 2)
            temp.assert_not_called()

    def test_temporary_host_key_and_login_use_same_forward(self):
        calls, files = [], []

        def simulate(args, **kwargs):
            calls.append(args[0])
            if args[0] == "ssh-keyscan":
                self.assertEqual(args[1:], ["-4", "-T", "5", "-t", "ed25519", "-p", "2222", "127.0.0.1"])
                return subprocess.CompletedProcess(args, 0, self.row)
            if args[0] == "ssh-keygen":
                self.assertEqual(kwargs["input"], KEY + b" nx729j\n")
                return subprocess.CompletedProcess(args, 0, KEYGEN)
            self.assertEqual(args[0:3], ["ssh", "-F", "none"])
            self.assertEqual(args[-1], self.target)
            self.assertEqual(args.count("-p"), 1)
            self.assertEqual(args[args.index("-p") + 1], "2222")
            self.assertEqual(set(kwargs), {"cwd"})
            for flag in ("UserKnownHostsFile=known_hosts", "GlobalKnownHostsFile=none",
                         "NoHostAuthenticationForLocalhost=no", "StrictHostKeyChecking=yes",
                         "UpdateHostKeys=no", "ClearAllForwardings=yes", "HostKeyAlgorithms=ssh-ed25519"):
                self.assertIn(flag, args)
            files.append(Path(kwargs["cwd"]) / "known_hosts")
            self.assertEqual(files[-1].read_bytes(), self.row)
            return subprocess.CompletedProcess(args, 0)

        with patch("subprocess.run", side_effect=simulate):
            self.assertEqual(live["main"](self.cli), 0)
        self.assertEqual(calls, ["ssh-keyscan", "ssh-keygen", "ssh"])
        self.assertFalse(files[0].parent.exists())


class LiveProbe(unittest.TestCase):
    def test_existing_verified_login_only(self):
        for bad in ("-oProxyCommand=foo", "root@-x", "a b", "user@host;echo", "a\nb"):
            with self.assertRaises(ValueError):
                live["command"](bad)
        with patch("subprocess.run") as run:
            run.return_value.stdout = EXPECTED
            self.assertEqual(live["collect"]("unixnu@redmagic"), EXPECTED.decode().strip())
            args = run.call_args.args[0]
            self.assertEqual(args[-2:], ["unixnu@redmagic", "/bin/sh -s"])
            for flag in ("BatchMode=yes", "StrictHostKeyChecking=yes", "ForwardAgent=no", "ClearAllForwardings=yes"):
                self.assertIn(flag, args)
            for bad in (EXPECTED + b"extra\n", EXPECTED.replace(b"active=1", b"active=no"), b""):
                run.return_value.stdout = bad
                with self.assertRaises(ValueError):
                    live["collect"]("redmagic")

    @unittest.skipUnless(SHELL, "POSIX shell needed for command fixture")
    def test_shell_only_returns_counts(self):
        fixture = r"""
uname() { echo Darwin; }
ioreg() {
    [ "$5" = "${touch_class:-NxTouchMouse}" ] || return 0
    printf '%s\n' "<class $5, id 0x10000>" '<class IOHIDInterface, id 0x10001>' \
        '<class AppleUserHIDEventService, id 0x10002>' 'serial=PRIVATE'
}
ps() { printf '%s\n' '/path/to/WindowServer' '/path/to/loginwindow' '/private/Other'; }
ifconfig() {
    printf '%s\n' 'ether ff:ff:ff:ff:ff:ff' 'inet 169.254.11.2' 'inet6 fe80::123%en0' 'status: active'
}
"""
        for extra, expected in (("", EXPECTED),
                                ("touch_class=NxTouchScreen", EXPECTED.replace(
                                    b"touch_mouse=1 touch_screen=0", b"touch_mouse=0 touch_screen=1")),
                                ("ifconfig() { return 1; }", EXPECTED.replace(b"en0=1 active=1", b"en0=0 active=0")),
                                ("ifconfig() { echo 'inet 192.0.2.1'; echo 'status: active'; }",
                                 EXPECTED.replace(b"ipv4=0", b"ipv4=1"))):
            body = fixture + extra + "\n" + live["PROBE"].replace(" PATH=/usr/bin:/bin:/usr/sbin:/sbin", "")
            output = subprocess.check_output([SHELL, "-s"], input=body.encode("ascii"))
            self.assertEqual(output, expected)
