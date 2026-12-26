"""Exercise local-only reporting against shell fixtures, without network access."""
import os
from pathlib import Path
import shutil
import subprocess
import unittest
import zlib

SCRIPT = (Path(__file__).resolve().parents[1] / "scripts/nx729j-net.sh").read_text("ascii")
SHELL = (shutil.which("sh") if os.name != "nt" else
         shutil.which("bash", path=str(Path(os.environ["ProgramFiles"]) / "Git/bin")))
FINGERPRINT = "SHA256:" + "Q" * 43
IP = "192.168.10.45"
INTERFACES = f"""lo0: flags=<UP,RUNNING>
    inet 127.0.0.1
    status: active
en0: flags=<UP,RUNNING>
    ether private-hardware-address
    inet 169.254.1.2 netmask 0xffff0000
    inet {IP} netmask 0xffffff00
    status: active
en1: flags=<UP>
    inet 10.3.4.5
    status: inactive
utun2: flags=<UP,RUNNING>
    inet 10.1.2.3
    status: active"""
WILD = "tcp4 0 0 *.22 *.* LISTEN"
KEY_OUTPUT = f"256 {FINGERPRINT} private-host-comment (ED25519)"
STUBS = r"""
ifconfig() { test "$*" = "-a" || exit 2; printf '%s\n' "$INTERFACES"; }
netstat() {
    test "$*" = "-an -p tcp" || exit 2
    printf '%s\n' "$SOCKETS"
    return "$NET_RC"
}
key_scan() {
    test "$*" = "-4 -T 5 -t ed25519 127.0.0.1" || exit 2
    test -z "$KEY_OUTPUT" || exit 2
    KEY_OUTPUT=$AFTER
    echo private-untrusted-wire-key
}
key_info() {
    test "$*" = "-E sha256 -lf /etc/ssh/ssh_host_ed25519_key.pub" || exit 2
    printf '%s\n' "$KEY_OUTPUT"
}
"""


@unittest.skipUnless(SHELL, "requires sh and awk (Git Bash on Windows)")
class LocalNetworkReport(unittest.TestCase):
    def report(self, interfaces=INTERFACES, sockets=WILD, key=KEY_OUTPUT, status=0, args=(), after=KEY_OUTPUT):
        env = {k: os.environ[k] for k in ("PATH", "SystemRoot", "TEMP", "TMP") if k in os.environ}
        env.update(INTERFACES=interfaces, SOCKETS=sockets, KEY_OUTPUT=key, NET_RC=str(status), AFTER=after)
        body = STUBS + SCRIPT.replace("ssh-keygen ", "key_info ").replace("ssh-keyscan ", "key_scan ")
        result = subprocess.run([SHELL, "-c", body, "net", *args], env=env, input="", capture_output=True,
                                text=True, timeout=10)
        self.assertEqual(result.stderr, "")
        for private in ("private-", "10.3.4.5", "10.1.2.3", "169.254.", "127.0.", "utun"):
            self.assertNotIn(private, result.stdout)
        return result

    def test_local_instruction_only_when_lan_listener_and_key_match(self):
        for sockets in (WILD, WILD.replace("*", IP, 1), WILD.replace("tcp4", "tcp46")):
            item = self.report(sockets=sockets)
            self.assertEqual(item.returncode, 0)
            self.assertIn("TCP/22 bound yes", item.stdout)
            self.assertIn("python scripts/nx729j-live.py --connect USER@" + IP +
                          " --fingerprint " + FINGERPRINT, item.stdout)

    def test_no_listener_or_public_fingerprint(self):
        for sockets in ("", WILD.replace("*.22", "127.0.0.1.22"), WILD.replace("*.22", "10.3.4.5.22"),
                        WILD.replace("*.22", "*.2222"), WILD.replace("LISTEN", "ESTABLISHED"),
                        WILD.replace("tcp4", "tcp6")):
            text = self.report(sockets=sockets).stdout
            self.assertIn("TCP/22 bound no", text)
            self.assertNotIn("--connect", text)
        for key in ("", KEY_OUTPUT.replace("ED25519", "RSA"), KEY_OUTPUT.replace("SHA256", "SHA1")):
            text = self.report(key=key).stdout
            self.assertIn("ED25519 unavailable", text)
            self.assertNotIn("--connect", text)
        self.assertIn("TCP/22 bound unknown", self.report(status=1).stdout)

    def test_opt_in_key_init_needs_local_listener(self):
        text = self.report(key="").stdout
        self.assertIn("sh /var/ngpu/net init", text)
        self.assertIn("ED25519 unavailable", text)
        for sockets in ("", WILD.replace("*.22", IP + ".22"), WILD.replace("*.22", "*.2222")):
            item = self.report(key="", args=("init",), sockets=sockets)
            self.assertIn("ED25519 unavailable", item.stdout)
            self.assertNotIn("nx729j-usb-ssh", item.stdout)
        for sockets in (WILD, WILD.replace("*.22", "127.0.0.1.22")):
            item = self.report(key="", interfaces="", sockets=sockets, args=("init",))
            self.assertEqual(item.returncode, 1)  # no LAN
            self.assertIn("nx729j-usb-ssh.py USER --fingerprint " + FINGERPRINT, item.stdout)
            item = self.report(key="", args=("init",), sockets=sockets, after="")
            self.assertIn("ED25519 unavailable", item.stdout)
            self.assertNotIn("nx729j-usb-ssh", item.stdout)
        self.assertEqual(self.report(args=("init",)).returncode, 0)
        for args in (("init", IP), ("start",), (IP,)):
            self.assertEqual(self.report(args=args).returncode, 2)

    def test_reject_non_lan_and_exclude_inactive(self):
        for ip in ("192.168.999.200", "172.32.0.1", "169.254.3.2", "192.0.2.1"):
            item = self.report(interfaces=INTERFACES.replace(IP, ip))
            self.assertEqual(item.returncode, 1)
            self.assertIn("LAN IPv4 unavailable", item.stdout)
            self.assertNotIn("--connect", item.stdout)
        self.assertLessEqual(len(zlib.compress(SCRIPT.encode(), 9)), 1800)
