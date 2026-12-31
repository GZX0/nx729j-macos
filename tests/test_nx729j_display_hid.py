"""No privileges or hardware. Model two consecutive PD and input pairs."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SH = shutil.which("sh") or next((str(p) for p in [Path("C:/Program Files/Git/bin/sh.exe")] if p.is_file()), None)
NAME = 'nx729j-display-hid.sh'
SCRIPT = (ROOT / 'scripts' / NAME).read_text('ascii')
MOCK = r"""
fake_uname() { echo Darwin; }
fake_id() { echo "$user"; }
fake_stat() { echo "$mode"; }
fake_sleep() { exit 89; }
fake_sysctl() {
    n=8
    token=4
    case "$arg" in keep-usb2|test-usb2) token=3 ;; esac
    if [ -f one ]; then n=9; fi
    if [ -f two ]; then n=10; fi
    case "$*" in
        "-n kern.nxpan_refresh_info")
            if [ -f refreshed ]; then
                serial=6
                if [ "$fault" = duplicate ]; then serial=5; fi
                if [ "$fault" = broken ]; then echo "pan_refresh=failed gen=0 base=5 notices=5"; return; fi
                echo "pan_refresh=notified gen=0 base=5 notices=$serial"
            elif [ -f two ]; then
                if [ "$fault" = mismatch ]; then n=9; fi
                echo "pan_refresh=ready gen=$n base=0 notices=5"
            elif [ "$fault" = spent ]; then echo "pan_refresh=quiet gen=0 base=5 notices=5"
            else echo "pan_refresh=idle gen=0 base=0 notices=5"; fi ;;
        "-w kern.nxpan_refresh=10") echo refresh >> calls; : > refreshed ;;
        "-n kern.nxalt") echo "alt=dp-hpd-low port=0 events=6" ;;
        "-n kern.nxscreen_hid_check kern.nxscreen_hid_start kern.nxpan kern.nxalt kern.nxpan kern.nxhost"|\
        "-n kern.nxdpair_check kern.nxdpair_start kern.nxpan kern.nxalt kern.nxpan kern.nxhost")
            x=5
            if [ "$fault" = changed ] && [ "$n" = 10 ]; then x=6; fi
            pan="pan=listening wait=0 notices=$x confirmed=$x err=0"
            alt="alt=dp port=0 events=7 age_ms=410 orientation=normal svid=ff01 mux=2 pin=3 hpd=1 irq_event=0 dp_mux_lanes=4 aux_target=normal gate=hpd gen=$n qmp_plan=dp4 usb_data=host qmp_gen=$n applied=0"
            if [ "$fault" = expired ] || [ "$token" = 3 ]; then alt='alt=expired port=0 events=7'; fi
            if [ "$fault" = fresh ]; then alt="alt=dp port=0 events=7"; fi
            host="host=idle gen=0 step=none input=0 rail=0 page=000 dma=0 pinned=0 phy=0 err=0 reg=00000000 value=00000000 writes=0 repeater=0 xhc=0 result=0 completions=0 halted=0 mbps=0 config=0"
            printf '%s\n' 0 0 "$pan" "$alt" "$pan" "$host" ;;
        "-w kern.nxscreen_hid_check=9") echo preflight >> calls; : > checked ;;
        "-w kern.nxdpair_check=9") echo pair-check >> calls; : > checked ;;
        "-n kern.nxhost_audit")
            [ -f checked ] || exit 91
            state=checked
            if [ "$token" = 3 ] && [ "$fault" != crossed ]; then state=dpair; fi
            if [ "$fault" = passive ]; then state=observed; fi
            echo "audit=$state gen=9 input=4 step=handoff rail=2 page=000 phy=3 err=0 reg=0013905c value=00000000 writes=0 dma=0 display=cc1" ;;
        "-w kern.nxhid_keep=10") [ -f two ] || exit 96; echo arm >> calls ;;
        "-w kern.nxhid_keep=0") echo cancel >> calls ;;
        "-n kern.nxhid_watch")
            if [ -f started ]; then
                r=2
                if [ "$fault" = serial ]; then r=3; fi
                echo "watch=live root=10 input=5 mode=$token port=12 pair=7 rounds=$r stop=0 reason=0 inputs=2 kbd_reports=0 mouse_reports=4"
                if [ "$fault" = extra ]; then echo stale; fi
            else
                if [ "$fault" = wrong ]; then token=1; fi
                echo "watch=armed root=10 input=5 mode=$token port=10 pair=5 rounds=0 stop=0 reason=0 inputs=0 kbd_reports=0 mouse_reports=0"
            fi ;;
        "-w kern.nxscreen_hid_start=10") echo trial >> calls; : > started ;;
        "-w kern.nxdpair_start=10") echo pair-trial >> calls; : > started ;;
        "-n kern.nxhost")
            [ -f started ] || exit 92
            count=2
            if [ "$fault" = no_hid ]; then count=0; fi
            echo "host=hub gen=10 step=hub input=5 rail=2 page=000 dma=2 pinned=1 phy=5 err=0 reg=00000000 value=00000000 writes=22 repeater=2 xhc=6 result=15 completions=22 halted=1 mbps=480 config=1 hid=1 inputs=$count input_err=0 unresolved=0 kbd_reports=1 mouse_reports=1" ;;
        *) echo unexpected >> calls; exit 99 ;;
    esac
}
"""
SAMPLE = r"""
[ "$#" = 1 ] && [ "$1" = sample-input ] && [ -z "$fault" ] || exit 93
read problem < mode
echo measure >> calls
rdo=12340000
uv=4797000
if [ -f one ]; then
    : > two
    gen=10; p=5
    if [ "$problem" = voltage ]; then uv=4652000; fi
    if [ "$problem" = contract ]; then rdo=12340001; fi
    if [ "$problem" = stale ]; then p=4; fi
else
    : > one
    gen=9; p=4
fi
echo "sample gen=$gen input=$p status=406b0000 uv=$uv ua=766000 port_ms=290 input_ms=10 host_request=0"
echo "pd_cache=ready gen=$gen rdo=$rdo bc=2"
"""

@unittest.skipUnless(SH, "requires POSIX sh")
class DisplayHid(unittest.TestCase):
    def simulate(self, fault, want, trace, *, arg="test-pin-c", user="0", mode="0:600"):
        source = SCRIPT
        for name in ("uname","id","stat","sleep","sysctl"):
            prefix = "/usr/sbin/" if name=="sysctl" else "/bin/" if name=="sleep" else "/usr/bin/"
            source = source.replace(prefix+name, "fake_"+name)
        self.assertNotIn("/usr/sbin/sysctl", source)
        with tempfile.TemporaryDirectory(dir=ROOT if os.name=="nt" else None) as tmp:
            kit=Path(tmp)
            (kit/NAME).write_bytes((MOCK+source).encode("ascii"))
            watch=(ROOT/"scripts/nx729j-hid-watch.inc").read_text("ascii")
            (kit/"nx729j-hid-watch.inc").write_bytes(watch.replace("/usr/sbin/sysctl","fake_sysctl")
                .replace("/bin/sleep","fake_sleep").encode("ascii"))
            (kit/"nx729j-host.sh").write_bytes(SAMPLE.encode("ascii"))
            (kit/"mode").write_bytes((fault+"\n").encode())
            (kit/"calls").write_bytes(b"")
            p=subprocess.run([SH, NAME, arg], text=True, capture_output=True, cwd=kit,
                             env=dict(os.environ, fault=fault, mode=mode, user=user, arg=arg),timeout=50)
            self.assertEqual((p.returncode,(kit/"calls").read_text().split()), (want,trace.split()),
                             f"{fault} {p.stderr} {p.stdout}")
            if not want:
                self.assertIn("alt=dp-hpd-low" if arg=="refresh-pan" else "inputs=2",p.stdout)

    def test_refresh(self):
        self.simulate("ok",0,"measure measure refresh",arg="refresh-pan")
        self.simulate("spent",1,"",arg="refresh-pan")
        for fault in ("mismatch","voltage","contract","stale"):
            self.simulate(fault,1,"measure measure",arg="refresh-pan")
        for fault in ("duplicate","broken"):
            self.simulate(fault,1,"measure measure refresh",arg="refresh-pan")

    def test_renewal(self):
        for arg,check,start in (("keep-usb2","pair-check","pair-trial"),("keep-pin-c","preflight","trial")):
            pre=f"measure {check} measure"
            self.simulate("ok",0,f"{pre} arm {start}",arg=arg)
            self.simulate("wrong",1,pre+" arm",arg=arg)
            self.simulate("voltage",1,pre,arg=arg)
            for fault in ("serial","extra"):
                self.simulate(fault,1,f"{pre} arm {start} cancel",arg=arg)

    def test_explicit(self):
        self.simulate("ok",2,"",arg="audit-display")
        self.simulate("ok",1,"",user="501")
        self.simulate("ok",1,"",mode="0:666")
        self.simulate("expired",1,"")

    def test_quiet_pair(self):
        self.simulate("ok",0,"measure pair-check measure pair-trial",arg="test-usb2")
        self.simulate("fresh",1,"",arg="test-usb2")
        for fault in ("passive","crossed"):
            self.simulate(fault,1,"measure pair-check",arg="test-usb2")
        for fault in ("changed","voltage","contract","stale"):
            self.simulate(fault,1,"measure pair-check measure",arg="test-usb2")

    def test_only_checked_pair(self):
        self.simulate("passive",1,"measure preflight")
        for fault in ("changed","voltage","contract","stale"):
            with self.subTest(fault=fault):
                self.simulate(fault,1,"measure preflight measure")

    def test_distinguish_hub_and_hid(self):
        for fault,rc in (("ok",0),("no_hid",1)):
            self.simulate(fault,rc,"measure preflight measure trial")
