"""Exercise the macOS shell probe with fixtures, without contacting a host."""
from pathlib import Path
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
