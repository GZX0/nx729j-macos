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
PERL = (shutil.which("perl") if os.name != "nt" else
        shutil.which("perl", path=str(Path(os.environ["ProgramFiles"]) / "Git/usr/bin")))
RELAY = "exec /usr/bin/perl -T -MSocket -MFcntl -e '"
BRIDGE = SCRIPT.partition(RELAY)[2].partition("'\nfi")[0]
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
relay() { echo 'relay entered'; }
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
    return "$KEY_RC"
}
"""


@unittest.skipUnless(SHELL, "requires sh and awk (Git Bash on Windows)")
class LocalNetworkReport(unittest.TestCase):
    def report(self, interfaces=INTERFACES, sockets=WILD, key=KEY_OUTPUT, status=0, args=(), after=KEY_OUTPUT,
               key_status=0):
        env = {k: os.environ[k] for k in ("PATH", "SystemRoot", "TEMP", "TMP") if k in os.environ}
        env.update(INTERFACES=interfaces, SOCKETS=sockets, KEY_OUTPUT=key, NET_RC=str(status), AFTER=after,
                   KEY_RC=str(key_status))
        self.assertEqual(SCRIPT.count(RELAY), 1)
        body = STUBS + SCRIPT.replace("ssh-keygen ", "key_info ").replace("ssh-keyscan ", "key_scan ")
        body = body.replace(RELAY + BRIDGE + "'", "relay; exit")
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
        self.assertLessEqual(len(zlib.compress(SCRIPT.encode(), 9)), 1936)

    def test_usb_requires_local_listener_and_existing_key(self):
        for sockets in (WILD, WILD.replace("*.22", "127.0.0.1.22"), WILD.replace("tcp4", "tcp46")):
            item = self.report(interfaces="", sockets=sockets, args=("usb",))
            self.assertEqual(item.returncode, 0)
            self.assertIn("ED25519 " + FINGERPRINT, item.stdout)
            self.assertIn("nx729j-acm-ssh.py USER --port COMx --fingerprint " + FINGERPRINT, item.stdout)
            self.assertIn("relay entered", item.stdout)
            self.assertNotIn("USBMux", item.stdout)
            self.assertNotIn("LAN", item.stdout)
        for request in (dict(key=""), dict(key=KEY_OUTPUT.replace("ED25519", "RSA")), dict(status=1), dict(key_status=1),
                        dict(sockets=""), dict(sockets=WILD.replace("tcp4", "tcp6")),
                        dict(sockets=WILD.replace("*.22", IP + ".22")),
                        dict(sockets=WILD.replace("LISTEN", "ESTABLISHED"))):
            item = self.report(args=("usb",), **request)
            self.assertEqual(item.returncode, 1)
            self.assertNotIn("relay entered", item.stdout)
            self.assertNotIn("nx729j-acm-ssh", item.stdout)
        for args in (("usb", IP), ("usb", "init"), ("usb", "22")):
            self.assertEqual(self.report(args=args).returncode, 2)
        for args in ((), ("init",)):
            self.assertNotIn("relay entered", self.report(args=args).stdout)


@unittest.skipUnless(PERL, "requires Perl with Socket and Fcntl")
class ForegroundRelay(unittest.TestCase):
    """Run the actual relay loop on anonymous socket pairs. No SSH or physical device."""

    def invoke(self, source, check=True):
        return subprocess.run([PERL, "-T", "-MSocket", "-MFcntl", "-e", source],
                              capture_output=True, text=True, timeout=6, check=check)

    def test_original_perl_syntax_and_time_limits(self):
        subprocess.run([PERL, "-T", "-MSocket", "-MFcntl", "-c", "-e", BRIDGE],
                       check=True, capture_output=True, timeout=6)
        self.assertIn("alarm($t==12?120:20)", BRIDGE)  # also bound blocking device opens
        self.assertIn("select($r,$w,undef,length($w)?5:$t)>0 or die", BRIDGE)
        self.assertNotIn("fork", BRIDGE)
        self.assertNotIn("listen(", BRIDGE)

    def stub(self, *, tty=1, uid=501, euid=501, console=501, owner=501, mode="0600", char=1):
        # Replace all hardware and network access before invoking Perl.
        source = BRIDGE
        for old, new in [
                ('-t STDOUT', str(tty)), ('$<==501', f'{uid}==501'), ('$>==501', f'{euid}==501'),
                ('(stat "/dev/console")[4]', str(console)),
                ('sysopen D,"/dev/nx729j-acm",O_RDWR|O_NOFOLLOW', 'socketpair D,H,AF_UNIX,SOCK_STREAM,0'),
                ('-c D', str(char)), ('(stat D)[4]', str(owner)), ('(stat D)[2]', mode),
                ('socket S,AF_INET,SOCK_STREAM,0 and connect S,sockaddr_in(22,INADDR_LOOPBACK)',
                 'socketpair S,L,AF_UNIX,SOCK_STREAM,0')]:
            self.assertEqual(source.count(old), 1)
            source = source.replace(old, new)
        self.assertNotIn("/dev/", source)
        self.assertNotIn("connect ", source)
        return source

    def test_permissions_checked_before_local_connect(self):
        for bad in (dict(tty=0), dict(uid=502), dict(euid=0), dict(console=0), dict(char=0),
                    dict(owner=0), dict(mode="0644"), dict(mode="04600")):
            source = self.stub(**bad).replace("socketpair S,L", "print qq(started); socketpair S,L")
            result = self.invoke(source, check=False)
            self.assertNotEqual(result.returncode, 0)
            self.assertFalse(result.stdout)

    def test_both_directions_short_writes_and_fresh_sessions(self):
        begin = r"""
        $left=pack("C*",0..255) x 5;
        $right=reverse($left);
        $left.=$t;
        $right.=$t;
        syswrite(H,$left)==length($left) or die;
        syswrite(L,$right)==length($right) or die;
        $remaining=length($left)+length($right);
        """
        progress = r"""
                    die unless $n;
                    $remaining-=$n;
                    if(!$remaining) {
                        if ($t==12) { shutdown H,1 or die }
                        else { shutdown L,1 or die }
                    }
        """
        end = r"""
        for $peer (\*H,\*L) {
            $bytes="";
            while(sysread($peer,$chunk,1024)) { $bytes.=$chunk }
            die unless $bytes eq ($peer==\*H?$right:$left);
        }
        close H; close L;
        print "$t\n";
        """
        source = self.stub().replace("SESSION: while", begin + "SESSION: while")
        source = source.replace("$n=syswrite($b,$q[$_]);", "$n=syswrite($b,$q[$_],31);" + progress)
        source = source.replace("close S; close D;", "close S; close D;" + end)
        self.assertEqual(self.invoke(source).stdout, "12\n900\n")

    def test_dtr_eof_does_not_wait_for_server_or_forward_stale_data(self):
        source = self.stub().replace("SESSION: while", "shutdown H,1 or die; SESSION: while")
        source = source.replace("close S; close D;", 'close S; close D; close L; close H; print "$t\\n";')
        self.assertEqual(self.invoke(source).stdout, "12\n900\n")
