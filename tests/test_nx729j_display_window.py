"""One fresh PAN followed by one connector GET. All controls are mocked."""
import os
from pathlib import Path
import shutil
import subprocess
import unittest

ROOT = Path(__file__).resolve().parents[1]
SH = shutil.which("sh") or next((str(p) for p in [Path("C:/Program Files/Git/bin/sh.exe")] if p.is_file()), None)
SOURCE = (ROOT / "scripts/nx729j-display-window.sh").read_text(encoding="ascii")
GET = "-w kern.nxucsi_start=1"
KEYS = ("-n kern.nxadsp_start kern.nxglink_start kern.nxucsi_start kern.nxucsi_events kern.nxpan kern.nxalt "
        "kern.nxpan_rx kern.nxpan_cause kern.nxbat kern.nxucsi kern.nxpd_contract kern.nxalt kern.nxpan kern.nxucsi_events kern.nxucsi_start")
PREVIOUS = ("pan=listening wait=0 notices=9 confirmed=9 err=0\n"
            "alt=expired port=0 events=9\npan=listening wait=0 notices=9 confirmed=9 err=0")
PAN = "pan=listening wait=0 notices=10 confirmed=10 err=0"
EVENTS = ("events gen=8 basic=1 ports=1 enabled=1 indications=6 confirmed=6 last_gen=7 last_status=406b0a44 "
          "cci=20000000 reads=3 bells=2 busy=0 diagnostic=0 features=0000 am_count=2")
OFFLINE = ("events gen=0 basic=0 ports=0 enabled=0 indications=0 confirmed=0 last_gen=0 last_status=00000000 "
           "cci=00000000 reads=0 bells=0 busy=0 diagnostic=0 features=0000 am_count=0")
BAT = "phase=6 percent=81 usb=1 details=1 status=1 uv=8263000 ua=114000 decic=300"
BEFORE = "ucsi=expired gen=8 version=0110 err=0 window_ms=3400"
AFTER = "ucsi=ready gen=9 version=0110 status=406b0000 age_ms=148 window_ms=3100"
PD = ("pd_cache=ready gen=9 version=0110 status=406b0000 age_ms=149 rdo=12340000 bc=2 cap_gen=2 "
      "attributes=00000000 ports=1 features=0000 am_count=2 bc_ver=0110 pd_ver=0300 typec_ver=0120")
RX = ("pan_rx=1 port0=10 early=0 foreign=0 legacy=0 invalid=0 other=0 last=port0 age_ms=301 "
      "op=22 type=2 bytes=32 port=0 orientation=0 mux=2 svid=ff01 pin=3 hpd=1 irq=0")
CAUSE = "pan_cause=1 events=10 reason=none delay_ms=0 gen=0 in_flight=0 cci=00000000 cc=-1 status=00000000 err=0"
ALT = ("alt=dp port=0 events=10 age_ms=300 orientation=normal svid=ff01 mux=2 pin=3 hpd=1 irq_event=0 dp_mux_lanes=4 "
       "aux_target=unknown gate=ucsi gen=0 qmp_plan=none usb_data=none qmp_gen=0 applied=0")
PAIRED = ALT.split(" aux_target=")[0] + " aux_target=normal gate=hpd gen=9 qmp_plan=dp4 usb_data=host qmp_gen=9 applied=0"
READY = "display_window=ready gen=9 events=10 notices=10 cc=cc1 pin=c hpd=1 age_ms=602 port_ms=148\n"


def frame(final=False):
    ev = EVENTS.replace("events gen=8", "events gen=9") if final else EVENTS
    alt = PAIRED if final else ALT
    row = "\n".join(["3", "3", "3", ev, PAN, alt, RX, CAUSE, BAT, AFTER if final else BEFORE,
                     PD if final else "pd_cache=expired gen=8 version=0110 err=0",
                     alt.replace("age_ms=300", "age_ms=302"), PAN, ev, "3"])
    return row.replace("age_ms=30", "age_ms=60") if final else row


def pin_d(s):
    return (s.replace("mux=2","mux=3").replace("pin=3","pin=4")
            .replace("dp_mux_lanes=4","dp_mux_lanes=2").replace("qmp_plan=dp4","qmp_plan=usb3-dp2"))


def withdrawn():
    first="alt=invalid port=0 events=10 age_ms=600 reason=change"
    old=PAIRED.replace("age_ms=300","age_ms=600")
    trigger="pan_cause=1 events=10 reason=ucsi-read delay_ms=401 gen=9 in_flight=1 cci=20000002 cc=-1 status=00000000 err=0"
    return (frame(True).replace("indications=6 confirmed=6 last_gen=7", "indications=7 confirmed=7 last_gen=9")
            .replace("reads=3","reads=5").replace(CAUSE,trigger).replace(old,first)
            .replace(old.replace("600","602"),first.replace("600","602")))


MOCK = r"""
exec 3>&2
phase=0
ticks=0
fake_uname() { echo "$platform"; }
fake_id() { echo "$user_id"; }
fake_sleep() {
    case "$1" in 0.50) phase=1 ;; 0.10) ticks=$((ticks+1)) ;; *) exit 95 ;; esac
}
fake_sysctl() {
    echo "$*" >&3
    case "$*" in
        '-n kern.nxpan kern.nxalt kern.nxpan') echo "$baseline" ;;
        "$keys") case "$phase" in 0) echo "$initial" ;; 1) echo "$waiting" ;; 2) echo "$completed" ;; esac ;;
        '-w kern.nxucsi_start=1') phase=2; [ "$reject" = 0 ] ;;
        '-n kern.nxucsi_start') if [ "$ticks" -lt "$delay" ]; then echo 2; else echo "$gate_value"; fi ;;
        *) echo unexpected >&3; exit 99 ;;
    esac
}
"""


@unittest.skipUnless(SH, "requires POSIX sh")
class DisplayWindow(unittest.TestCase):
    def check(self, rc, writes, *, args=("watch",), output="", **changes):
        env = dict(keys=KEYS, platform="Darwin", user_id="0", baseline=PREVIOUS, initial=frame(),
                   completed=frame(True), gate_value="3", delay="0", reject="0")
        env.update(changes)
        env.setdefault("waiting", env["initial"])
        src = SOURCE.replace("left=120", "left=2").replace("left=40", "left=2")
        for name in ("sysctl", "uname", "id", "sleep"):
            prefix = "/usr/sbin/" if name == "sysctl" else "/bin/" if name == "sleep" else "/usr/bin/"
            src = src.replace(prefix+name, "fake_"+name)
        self.assertNotIn("/usr/sbin/sysctl", src)
        p = subprocess.run([SH, "-s", "--", *args], input=MOCK+src, capture_output=True,
                           text=True, timeout=45, env=dict(os.environ, **env))
        self.assertNotIn("unexpected", p.stderr)
        calls = [s for s in p.stderr.splitlines() if s.startswith("-w ")]
        self.assertEqual((p.returncode, calls, p.stdout), (rc, [GET]*writes, output), p.stderr)

    def test_only_manual_get(self):
        subprocess.run([SH, "-n"], input=SOURCE, text=True, check=True)
        self.assertEqual(SOURCE.count("sysctl -w"), 1)
        for key in ("nxpan_enable", "nxhost", "nxhid", "nxprobe", "nxusbinput", "nxscreen_audit"):
            self.assertNotIn(key, SOURCE)
        for args in ((), ("watch", "1"), ("start",)):
            self.check(2, 0, args=args)
        self.check(1, 0, user_id="501")
        self.check(1, 0, platform="Linux")
        self.check(1, 0, baseline=PREVIOUS+"\n")

    def test_fresh_pin_c_both_orientations(self):
        self.check(0, 1, output=READY, delay="1")
        def reverse(s):
            return s.replace("normal", "reverse").replace("orientation=0", "orientation=1")
        self.check(0, 1, initial=reverse(frame()), completed=reverse(frame(True)), output=READY.replace("cc1", "cc2"))
        # Early PAN frames can make the two serials different.
        def early(s):
            return s.replace("events=10", "events=13").replace("port0=10 early=0", "port0=13 early=3")
        self.check(0, 1, baseline=PREVIOUS.replace("events=9", "events=12"), initial=early(frame()),
                   completed=early(frame(True)), output=early(READY))

    def test_wait_for_ack_and_power_window(self):
        for a, b in (("window_ms=3400", "window_ms=1300"), ("usb=1", "usb=0"), ("phase=6", "phase=3"),
                     ("wait=0 notices=10 confirmed=10", "wait=1 notices=10 confirmed=9"),
                     ("notices=10 confirmed=10", "notices=9 confirmed=9")):
            self.check(0, 1, initial=frame().replace(a, b), waiting=frame(), output=READY)

    def test_two_lane_capture(self):
        self.check(0,1,args=("watch-pin-d",),initial=pin_d(frame()),completed=pin_d(frame(True)),
                   output=READY.replace("pin=c","pin=d"))
        self.check(1,0,args=("watch-pin-d",))
        self.check(1,1,args=("watch-pin-d",),initial=pin_d(frame()),completed=frame(True))
        self.check(1,1,completed=frame(True).replace("rdo=12340000","rdo=10340000"))
        self.check(1,0,initial=frame().replace("age_ms=300","age_ms=7"))

    def test_ack_withdraws_same_notification(self):
        info="display_window=withdrawn gen=9 events=10 notices=10 cause=ucsi-read former=cc1\n"
        self.check(0,1,args=("track",),output=info,completed=withdrawn())
        self.check(0,1,args=("track-pin-d",),output=info,initial=pin_d(frame()),completed=pin_d(withdrawn()))
        self.check(0,1,args=("track",),output=READY)
        self.check(1,1,completed=withdrawn())
        for a,b in (("cci=20000002","cci=20000000"),("reads=5","reads=3"),("in_flight=1","in_flight=0"),
                    ("reason=ucsi-read","reason=ucsi-bell"),("delay_ms=401","delay_ms=301"),
                    ("reason=change","reason=irq"),("events=10","events=11"),("orientation=0","orientation=1"),
                    ("notices=10 confirmed=10","notices=11 confirmed=11"),("last_gen=9","last_gen=8"),
                    ("last_status=406b","last_status=202b"),("status=406b0000","status=406b0800")):
            self.check(1,1,args=("track",),completed=withdrawn().replace(a,b))

    def test_sync_drained_hpd_get(self):
        start=PAN+"\n"+ALT+"\n"+PAN
        first=frame().splitlines()
        first[2]=first[-1]="1"
        active="\n".join(first)
        self.check(0,1,args=("sync",),baseline=start,initial=active,output=READY)
        self.check(0,1,args=("sync-pin-d",),baseline=pin_d(start),initial=pin_d(active),
                   completed=pin_d(frame(True)),output=READY.replace("pin=c","pin=d"))
        early=active.replace("reads=3 bells=2","reads=1 bells=0")
        self.check(0,1,args=("sync",),baseline=start,initial=early,output=READY)
        self.check(1,0,args=("sync",),baseline=start)
        self.check(1,0,args=("sync",),initial=active)
        self.check(1,0,args=("watch",),initial=active)
        for a,b in (("bells=0","bells=1"),("reads=1","reads=2"),("cci=20000000","cci=20000002"),
                    ("last_gen=7","last_gen=8"),("irq_event=0","irq_event=1"),("events=10","events=11")):
            self.check(1,0,args=("sync",),baseline=start,initial=early.replace(a,b))

    def test_full_battery_split_frame_before_get_only(self):
        full="phase=6 percent=100 usb=1 details=1 status=1 uv=8724000 ua=-26000 decic=328"
        clean=full.replace("ua=-26000","ua=0")
        self.check(0,1,initial=frame().replace(BAT,full),waiting=frame().replace(BAT,clean),
                   completed=frame(True).replace(BAT,clean),output=READY)
        self.check(1,0,initial=frame().replace(BAT,full))
        self.check(1,1,completed=frame(True).replace(BAT,full))

    def test_battery_refresh_cannot_cross_get(self):
        offline = frame().replace(EVENTS, OFFLINE).replace(BAT, "phase=3 percent=81 usb=1 details=0")
        offline = offline.replace(BEFORE, "ucsi=offline gen=0 version=0000 err=0 window_ms=0")
        offline = offline.replace("pd_cache=expired gen=8 version=0110", "pd_cache=offline gen=0 version=0000")
        # A refresh may start or stop between the two copies of events.
        for initial in (offline, frame().replace(EVENTS, OFFLINE, 1),
                        offline.replace(OFFLINE, EVENTS, 1).replace("phase=3 percent=81 usb=1 details=0", BAT),
                        frame().replace(EVENTS, OFFLINE).replace(OFFLINE, EVENTS, 1)):
            self.check(0, 1, initial=initial, waiting=frame(), output=READY)
        self.check(1, 0, initial=offline)
        self.check(1, 1, completed=frame(True).replace(EVENTS.replace("events gen=8", "events gen=9"), OFFLINE))

    def test_old_invalid_or_unsafe_never_send(self):
        self.check(1, 0, baseline=PAN+"\n"+ALT+"\n"+PAN)
        for a, b in (("alt=dp", "alt=dp-hpd-low"), ("pin=3", "pin=4"), ("irq_event=0", "irq_event=1"),
                     ("last=port0", "last=foreign"), ("op=22", "op=19"), ("port0=10", "port0=9"),
                     ("orientation=0", "orientation=1"), ("reason=none", "reason=ucsi-read"),
                     ("age_ms=301", "age_ms=305"), ("age_ms=30", "age_ms=2950"),
                     ("cci=20000000", "cci=20000002"), ("confirmed=6", "confirmed=5"),
                     ("diagnostic=0", "diagnostic=1"), ("version=0110", "version=0120"),
                     ("percent=81", "percent=19"), ("decic=300", "decic=421")):
            with self.subTest(a=a, b=b):
                self.check(1, 0, initial=frame().replace(a, b))

    def test_generation_and_withdrawal(self):
        self.check(1, 1, reject="1")
        self.check(1, 1, delay="4")
        self.check(1, 1, gate_value="4")
        self.check(1, 1, completed=frame(True)+"\n")
        # The phone's first post-insertion GET returned a clean status
        # but also acknowledged a connection change and withdrew the PAN.
        changed = frame(True).replace("indications=6 confirmed=6 last_gen=7", "indications=7 confirmed=7 last_gen=9")
        self.check(1, 1, completed=changed)
        for a, b in (("alt=dp", "alt=invalid"), ("reason=none", "reason=ucsi-read"), ("gen=9", "gen=8"),
                     ("status=406b0000", "status=406b0a44"), ("age_ms=148", "age_ms=601"),
                     ("age_ms=60", "age_ms=20"), ("hpd=1", "hpd=0"), ("gate=hpd", "gate=ucsi"),
                     ("qmp_gen=9", "qmp_gen=8"), ("events=10", "events=11"),
                     ("usb_data=host", "usb_data=device"), ("applied=0", "applied=1"),
                     ("rdo=12340000", "rdo=00000000"), ("cap_gen=2", "cap_gen=8"),
                     ("age_ms=149", "age_ms=146"), ("age_ms=149", "age_ms=601"),
                     ("pd_cache=ready gen=9", "pd_cache=ready gen=8")):
            with self.subTest(a=a, b=b):
                self.check(1, 1, completed=frame(True).replace(a, b))
