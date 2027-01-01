"""Drive the powered-hub script against isolated staged sysctl fixtures."""
import os
from pathlib import Path
import shutil
import subprocess
import unittest


ROOT = Path(__file__).resolve().parents[1]
SH = shutil.which("sh") or next((str(p) for p in [Path("C:/Program Files/Git/bin/sh.exe")] if p.is_file()), None)
SOURCE = (ROOT / "scripts/nx729j-host.sh").read_text(encoding="ascii")
WRITES = ["-w kern.nxucsi_start=1", "-w kern.nxusbinput_query=1", "-w kern.nxhost_start=3"]
STATUS = "-n kern.nxhost kern.nxucsi_events kern.nxucsi kern.nxusbinput kern.nxpan"
SNAP = ("-n kern.nxhost kern.nxadsp_start kern.nxglink_start kern.nxucsi_events kern.nxucsi_start"
        " kern.nxpan kern.nxbat kern.nxucsi kern.nxusbinput kern.nxpan kern.nxucsi_start kern.nxucsi_events")
DP_SNAP = SNAP.replace("nxpan kern.nxbat", "nxpan kern.nxalt kern.nxbat").replace(
    "nxusbinput kern.nxpan", "nxusbinput kern.nxalt kern.nxpan")
IDLE = ("host=idle gen=0 step=none input=0 rail=0 page=000 dma=0 pinned=0 phy=0 err=0 reg=00000000 "
        "value=00000000 writes=0 repeater=0 xhc=0 result=0 completions=0 halted=0 mbps=0 config=0")
HUB = ("host=hub gen=3 step=hub input=1 rail=2 page=000 dma=2 pinned=1 phy=6 err=0 reg=00000000 "
       "value=00000000 writes=9 repeater=2 xhc=12 result=15 completions=7 halted=1 mbps=480 config=1")
PAN = "pan=listening wait=0 notices=0 confirmed=0 err=0"
BAT = "phase=6 percent=99 usb=1 details=1 status=1 uv=8640000 ua=0 decic=320"
EVENTS = ("events gen=2 basic=1 ports=1 enabled=1 indications=0 confirmed=0 last_gen=0 last_status=00000000"
          " cci=20000000 reads=7 bells=0 busy=0 diagnostic=0 features=0012 am_count=1")
AFTER = EVENTS.replace("gen=2", "gen=3").replace("reads=7", "reads=3")
ACK = AFTER.replace("indications=0 confirmed=0 last_gen=0 last_status=00000000",
                    "indications=1 confirmed=1 last_gen=3 last_status=402b5a44").replace("reads=3", "reads=5")
PREV = "ucsi=expired gen=2 version=0110 err=0 window_ms=3000"
GET = "ucsi=ready gen=3 version=0110 status=402b0000 age_ms=100 window_ms=2800"
CHECK = GET.replace("age_ms=100", "age_ms=300")
INPUT = "usb_input=idle gen=0 err=0 window_ms=2900"
PAIR = "usb_input=ready gen=1 uv=5010000 ua=0 age_ms=12 window_ms=2400"

# Direct PC connection on 2aaa477. The role is unknown despite the USB
# capability bit. 27867a2 also saw BC with a DFP (202a5004 -> 202a0000).
# Input measurements and the 202b case below are synthetic.
PC_EVENTS = ("events gen=2 basic=1 ports=1 enabled=1 indications=1 confirmed=1 last_gen=2 last_status=002a5004"
             " cci=20000000 reads=9 bells=9 busy=0 diagnostic=0 features=0000 am_count=2")
PC_AFTER = PC_EVENTS.replace("events gen=2", "events gen=3").replace("reads=9 bells=9", "reads=3 bells=2")
PC_GET = GET.replace("402b", "002a")
PC_CHECK = CHECK.replace("402b", "002a")

# 2aaa477 saw 271 confirmed PANs, normal orientation, pin D and HPD low
# when HDMI was removed. Keep the registered connector history, including
# its last acknowledged change. Fresh GET and 5 V success are simulations.
DP_PAN = "pan=listening wait=0 notices=271 confirmed=271 err=0"
DP_EVENTS = ("events gen=3 basic=1 ports=1 enabled=1 indications=2 confirmed=2 last_gen=3 last_status=406b0800"
             " cci=20000000 reads=5 bells=4 busy=0 diagnostic=0 features=0000 am_count=2")
DP_AFTER = DP_EVENTS.replace("events gen=3", "events gen=4").replace("reads=5 bells=4", "reads=3 bells=2")
DP_WAIT = ("alt=dp-hpd-low port=0 events=271 age_ms=1200 orientation=normal svid=ff01 mux=3 pin=4"
           " hpd=0 irq_event=0 dp_mux_lanes=2 aux_target=unknown gate=ucsi gen=0 qmp_plan=none"
           " usb_data=none qmp_gen=0 applied=0")
DP_LINK = ("alt=dp-hpd-low port=0 events=271 age_ms=1440 orientation=normal svid=ff01 mux=3 pin=4"
           " hpd=0 irq_event=0 dp_mux_lanes=2 aux_target=normal gate=hpd-low gen=4 qmp_plan=usb3-dp2"
           " usb_data=host qmp_gen=4 applied=0")
DP_CHECK = DP_LINK.replace("age_ms=1440", "age_ms=1640")
DP_GET = GET.replace("gen=3", "gen=4").replace("402b", "406b")
DP_HUB = HUB.replace("gen=3", "gen=4")
DP_WRITES = WRITES[:2]+["-w kern.nxhost_start=4"]

MOCK = r"""
exec 3>&2
id() { echo "$user_id"; }
uname() { echo "$platform_name"; }
stage=0
waited=0
fixed_gate=$gate
sleep() {
    case "$1" in 1|0.10) ;; *) echo unexpected >&3; exit 93 ;; esac
    waited=$((waited+1))
}
fake_sysctl() {
    echo "$*" >&3
    [ "$*" != "$deny" ] || return 1
    case "$*" in
        "$status_keys") printf '%s\n' "$host" "$pre" "$prev" "$in0" "$pan" ;;
        '-n kern.nxbat')
            if [ "$waited" -lt "$refresh" ]; then echo 'phase=1 percent=-1 usb=-1 details=0'
            else echo "$bat"; fi ;;
        "$snap_keys")
            case "$stage" in
                0) events=$pre; end=$pre_end; port=$prev; input=$in0
                   first=$alt0; last=$alt0_end; leftpan=$pan; rightpan=$pan_end ;;
                1) events=$after; end=$after_end; port=$get; input=$in1
                   first=$alt1; last=$alt1_end; leftpan=$pan1; rightpan=$pan1_end ;;
                2) events=$later; end=$later_end; port=$check; input=$pair
                   first=$alt2; last=$alt2_end; leftpan=$pan2; rightpan=$pan2_end ;;
                *) echo unexpected >&3; exit 94 ;;
            esac
            printf '%s\n' "$host" "$adsp" "$glink" "$events" "$fixed_gate" "$leftpan"
            if [ "$dp" = 1 ]; then printf '%s\n' "$first"; fi
            printf '%s\n' "$bat" "$port" "$input"
            if [ "$dp" = 1 ]; then printf '%s\n' "$last"; fi
            printf '%s\n' "$rightpan" "$fixed_gate" "$end" ;;
        '-w kern.nxucsi_start=1') stage=1; waited=0 ;;
        '-n kern.nxucsi_start')
            if [ "$waited" -lt "$delay" ]; then echo 2; else echo "$gate_after"; fi ;;
        '-w kern.nxusbinput_query=1') stage=2; waited=0 ;;
        '-n kern.nxusbinput')
            if [ "$waited" -lt "$delay" ]; then echo 'usb_input=running gen=1 err=0 window_ms=0'
            else echo "$pair"; fi ;;
        '-n kern.nxpd_contract') printf '%s\n' "$contract" ;;
        "-w kern.nxhost_start=$target") stage=3; waited=0 ;;
        '-n kern.nxhost')
            if [ "$waited" -lt "$delay" ]; then echo "host=running gen=$target step=none"
            else echo "$result"; fi ;;
        *) echo unexpected >&3; exit 95 ;;
    esac
}
"""


@unittest.skipUnless(SH, "requires POSIX sh")
class HostTool(unittest.TestCase):
    def check(self, code, writes, *args, **changes):
        env = dict(status_keys=STATUS, snap_keys=SNAP, platform_name="Darwin", user_id="0", deny="",
                   host=IDLE, adsp="3", glink="3", pre=EVENTS, gate="3", gate_after="3", bat=BAT, pan=PAN,
                   prev=PREV, in0=INPUT, after=AFTER, get=GET, check=CHECK, pair=PAIR, result=HUB, delay="0",
                   target="3", refresh="0", alt0=DP_WAIT, alt1=DP_LINK, alt2=DP_CHECK)
        if args == ("staged-dp-idle",):
            env.update(snap_keys=DP_SNAP, pan=DP_PAN, pre=DP_EVENTS, after=DP_AFTER,
                       prev=PREV.replace("gen=2", "gen=3"), get=DP_GET,
                       check=DP_GET.replace("age_ms=100", "age_ms=300"), result=DP_HUB, target="4")
        if args == ("sample-pc-input",):
            env.update(pre=PC_EVENTS, after=PC_AFTER, get=PC_GET, check=PC_CHECK)
        env.update(changes)
        for name, original in (("pre_end", "pre"), ("pan_end", "pan"), ("in1", "in0"),
                               ("pan1", "pan"), ("pan2", "pan"), ("pan1_end", "pan1"), ("pan2_end", "pan2"),
                               ("alt0_end", "alt0"), ("alt1_end", "alt1"), ("alt2_end", "alt2"),
                               ("after_end", "after"), ("later", "after"), ("later_end", "later")):
            env.setdefault(name, env[original])
        src = SOURCE.replace("/usr/sbin/sysctl", "fake_sysctl")
        self.assertNotRegex(src, r"\bsysctl\s+-")
        proc = subprocess.run([SH, "-s", "--", *args], text=True, input=MOCK+src, capture_output=True,
                              timeout=18, env=dict(os.environ, **env))
        self.assertNotIn("unexpected", proc.stderr)
        self.assertNotIn("UNVERIFIED", proc.stdout)
        actual = [s for s in proc.stderr.splitlines() if s.startswith("-w ")]
        self.assertEqual((proc.returncode, actual), (code, writes), proc.stderr)
        return proc

    def test_darwin_awk_conditionals(self):
        # The system awk on the phone rejects an unescaped newline after
        # either operand separator, even in a parenthesized expression.
        for line in SOURCE.splitlines():
            if "?" in line and not line.lstrip().startswith("#"):
                self.assertFalse(line.rstrip().endswith(("?", ":")), line)

    def test_passive(self):
        subprocess.run([SH, "-n"], input=SOURCE, text=True, check=True)
        self.assertEqual(SOURCE.count("sysctl -w"), 3)
        for args in ((), ("status",)):
            p = self.check(0, [], *args, user_id="501")
            self.assertEqual(p.stderr.splitlines(), [STATUS])
            self.assertIn(IDLE, p.stdout)
        for args in (("",), ("start",), ("staged-hub", "2")):
            self.check(2, [], *args)

    def test_resume_measurements(self):
        host=HUB+" hid=1 inputs=2 input_err=0 unresolved=0 kbd_reports=1 mouse_reports=1"
        for source in (False, True):
            key="sample-source-" if source else "sample-replug-"
            bat=BAT.replace("usb=1","usb=0").replace("status=1","status=2") if source else BAT
            events=EVENTS.replace("gen=2","gen=4")
            status="403d0000" if source else "402b0000"
            get=GET.replace("gen=3","gen=5").replace("402b0000",status)
            before=GET.replace("gen=3","gen=4").replace("402b0000",status).replace("2800","3900")
            base=dict(host=host,pre=events,after=events.replace("gen=4","gen=5"),prev=before,
                      in0=PAIR.replace("gen=1","gen=2").replace("2400","3900"),get=get,bat=bat,
                      check=get.replace("age_ms=100","age_ms=300"),pair=PAIR.replace("gen=1","gen=3"))
            proc=self.check(0,WRITES[:2],key+"first",**base)
            self.assertIn("sample gen=5 input=3 status="+status,proc.stdout)
            self.check(0,WRITES[:2],key+"follow","4","2",**base)
            self.check(1,[],key+"first",**{**base,"host":host.replace("halted=1","halted=0")})
            self.check(1,[],key+"first",**{**base,"bat":bat.replace("320","421")})
            self.check(1,WRITES[:2],key+"first",**{**base,"pair":base["pair"].replace("5010000","4749999")})
            self.check(1,[],key+"first",**{**base,"host":IDLE})
            self.check(1,[],"sample-first",**base)

    def test_adjacent_measurements(self):
        wide = dict(prev=PREV.replace("3000","3940"), in0=INPUT.replace("2900","3930"))
        self.check(0,WRITES[:2],"sample-first",**wide)
        self.check(1,[],"sample-first",in0=wide["in0"])
        self.check(1,[],"sample-first",prev=wide["prev"])
        self.check(2,[],"sample-follow")
        self.check(2,[],"sample-follow","2","03")
        self.check(2,[],"sample-follow","2","3\\n")
        self.check(2,[],"sample-follow","-1","3")
        args=("sample-follow","2","3")
        old=GET.replace("gen=3","gen=2")
        inp=PAIR.replace("gen=1","gen=3")
        follow=dict(prev=old,in0=inp,pair=PAIR.replace("gen=1","gen=4"))
        self.check(0,WRITES[:2],*args,**follow)
        for bad in [dict(prev=PREV),dict(in0=INPUT),dict(in0=PAIR),
                    dict(prev=old.replace("age_ms=100","age_ms=2500")),
                    dict(prev=old.replace("2800","1499")),
                    dict(in0=inp.replace("2400","1499")),
                    dict(in0=inp.replace("5010000","4734000")),
                    dict(in0=inp.replace("ms=12","ms=100"))]:
            result=self.check(1,[],*args,**{**follow,**bad})
            self.assertEqual(result.stderr.splitlines().count(SNAP),1)
        stale=self.check(1,[],*args,refresh="1",**follow)
        self.assertNotIn(SNAP,stale.stderr)

    def test_sample_dock_never_submits_host_or_requires_a_new_pan(self):
        sample = PAIR.replace("5010000 ua=0", "8502000 ua=1541000")
        pd = ("pd_cache=ready gen=3 version=0110 status=406b0000 age_ms=308 "
              "rdo=12340000 bc=2 cap_gen=2")
        kwargs = dict(pan=DP_PAN, get=GET.replace("402b", "406b"), check=CHECK.replace("402b", "406b"),
                      pair=sample, contract=pd)
        result = self.check(0, WRITES[:2], "sample-input", **kwargs)
        self.assertIn("status=406b0000 uv=8502000 ua=1541000 port_ms=300 input_ms=12 host_request=0",result.stdout)
        self.assertIn("pd_cache=ready gen=3 rdo=12340000 bc=2",result.stdout)
        result = self.check(0, WRITES[:2], "sample-input", deny="-n kern.nxpd_contract", **kwargs)
        self.assertIn("pd_cache=unavailable",result.stdout)
        for old in [pd.replace("gen=3","gen=2"),pd.replace("406b","402b"),pd.replace("308","4000"),pd+"\nUNVERIFIED"]:
            result=self.check(0, WRITES[:2], "sample-input", **dict(kwargs,contract=old))
            self.assertIn("pd_cache=unmatched",result.stdout)
        for bad in [dict(pair=sample.replace("gen=1","gen=2")), dict(pair=sample.replace("ms=12","ms=300")),
                    dict(pan2=DP_PAN.replace("271","272")),dict(check=CHECK)]:
            result=self.check(1, WRITES[:2], "sample-input", **{**kwargs,**bad})
            self.assertEqual(result.stdout,"")
        self.check(1, [], "sample-input", user_id="501", **kwargs)
        self.check(1, [], "sample-input", **dict(kwargs,pan=DP_PAN.replace("confirmed=271","confirmed=270")))
        result = self.check(0, WRITES[:2], "sample-input", contract=pd)
        self.assertIn("uv=5010000 ua=0",result.stdout)

    def test_direct_computer_pairs(self):
        opts=dict(pre=PC_EVENTS.replace("002a","202a"),after=PC_AFTER.replace("002a","202a"),
                  prev=PREV.replace("3000","4000"),in0=INPUT.replace("2900","4000"),
                  get=PC_GET.replace("002a","202a"),check=PC_CHECK.replace("002a","202a"),
                  contract="pd_cache=ready gen=3 version=0110 status=202a0000 age_ms=310 rdo=00000000 bc=0")
        first=self.check(0,WRITES[:2],"sample-pc-first",**opts)
        self.assertIn("host_request=0\npd_cache=ready gen=3 rdo=00000000 bc=0",first.stdout)
        self.check(2,[],"sample-pc-follow")
        self.check(2,[],"sample-pc-follow","3","01")
        self.check(1,[],"sample-pc-first",**dict(opts,pre=PC_EVENTS))
        self.check(1,[],"sample-pc-first",**dict(opts,prev=opts["prev"].replace("0110","0120")))
        args=("sample-pc-follow","2","3")
        opts.update(prev=opts["get"].replace("gen=3","gen=2"),in0=PAIR.replace("gen=1","gen=3"),
                    pair=PAIR.replace("gen=1","gen=4"))
        p=self.check(0,WRITES[:2],*args,**opts)
        self.assertIn("gen=3 input=4 status=202a0000",p.stdout)
        for changes in (dict(prev=PREV),dict(in0=INPUT),dict(pre=PC_EVENTS),
                        dict(in0=opts["in0"].replace("5010000","4749999")),
                        dict(prev=opts["prev"].replace("202a0000","002a0000"))):
            self.check(1,[],*args,**dict(opts,**changes))
        self.check(1,[],*args,**dict(opts,refresh="1"))

    def test_sample_pc_only_reads_input(self):
        for status, history in (("002a0000", "002a5004"), ("202a0000", "202a5004"), ("202b0000", "202b5a44")):
            with self.subTest(status=status):
                get = PC_GET.replace("002a0000", status)
                p = self.check(0, WRITES[:2], "sample-pc-input", deny="-n kern.nxpd_contract",
                               pre=PC_EVENTS.replace("002a5004", history),
                               after=PC_AFTER.replace("002a5004", history), get=get,
                               check=PC_CHECK.replace("002a0000", status), pair=PAIR.replace("ua=0", "ua=-1234"))
                self.assertEqual(p.stdout, f"sample gen=3 input=1 status={status} uv=5010000 ua=-1234 "
                                 "port_ms=300 input_ms=12 host_request=0\npd_cache=unavailable\n")
                self.assertEqual(p.stderr.splitlines().count(SNAP), 3)
                for mode in ("sample-input", "staged-hub"):
                    self.check(1, WRITES[:1], mode, get=get)

    def test_bc_dfp_measurement_requires_stable_matching_history(self):
        # Start with an unexpired generation 2 registration, then GET generation 3.
        pd = "pd_cache=ready gen=3 version=0110 status=202a0000 age_ms=301 rdo=00000000 bc=2"
        pc = dict(pre=PC_EVENTS.replace("002a", "202a"), after=PC_AFTER.replace("002a", "202a"),
                  prev=PC_GET.replace("002a", "202a").replace("gen=3", "gen=2"),
                  get=PC_GET.replace("002a", "202a"), check=PC_CHECK.replace("002a", "202a"), contract=pd)
        p = self.check(0, WRITES[:2], "sample-pc-input", **pc)
        self.assertIn("status=202a0000 uv=5010000 ua=0 port_ms=300 input_ms=12 host_request=0\n"
                      "pd_cache=ready gen=3 rdo=00000000 bc=2\n", p.stdout)
        for word in ("202a5004", "202a8000", "002a0000", "202b0000", "402b0000"):
            with self.subTest(word=word):
                self.check(1, WRITES[:1], "sample-pc-input", **dict(pc, get=pc["get"].replace("202a0000", word)))
        self.check(1, WRITES[:2], "sample-pc-input", **dict(pc, check=PC_CHECK))
        self.check(1, [], "sample-pc-input", **dict(pc, pre=pc["pre"].replace("202a5004", "202a8004")))
        self.check(1, DP_WRITES[:1], "staged-dp-idle", get=DP_GET.replace("406b", "202a"))

    def test_pc_replug_after_two_changes(self):
        # 27867a2 saw 002a on replug, then a separate DFP change in GET 6.
        # The phone paired the input only after a settled GET 7 and a fresh GET 8.
        event = ("events gen=7 basic=1 ports=1 enabled=1 indications=5 confirmed=5 "
                 "last_gen=6 last_status=202a0800 cci=20000000 reads=3 bells=2 "
                 "busy=0 diagnostic=0 features=0000 am_count=2")
        port = "ucsi=ready gen=8 version=0110 status=202a0000 age_ms=160 window_ms=4238"
        p = self.check(0, WRITES[:2], "sample-pc-input", pre=event,
                       after=event.replace("gen=7", "gen=8"), prev=PREV.replace("gen=2", "gen=7"),
                       get=port.replace("age_ms=160", "age_ms=90"), check=port,
                       pair="usb_input=ready gen=1 uv=4870000 ua=831000 age_ms=16 window_ms=4238",
                       contract="pd_cache=ready gen=8 version=0110 status=202a0000 age_ms=190 rdo=00000000 bc=0")
        self.assertEqual(p.stdout, "sample gen=8 input=1 status=202a0000 uv=4870000 ua=831000 "
                         "port_ms=160 input_ms=16 host_request=0\npd_cache=ready gen=8 rdo=00000000 bc=0\n")

    def test_sample_pc_requires_prior_registration_and_no_pan(self):
        for case in (dict(user_id="501"), dict(pre=EVENTS), dict(pan=DP_PAN), dict(pan_end=DP_PAN),
                     dict(prev=GET.replace("gen=3", "gen=2")),
                     dict(pre=PC_EVENTS.replace("confirmed=1", "confirmed=0")),
                     dict(pre=PC_EVENTS.replace("enabled=1", "enabled=0")),
                     dict(pre=PC_EVENTS.replace("002a5004", "002a8000")),
                     dict(pre=PC_EVENTS.replace("002a5004", "402b5a44"))):
            with self.subTest(case=case):
                self.check(1, [], "sample-pc-input", **case)

    def test_sample_pc_rejects_changed_or_expired_connector(self):
        changed = PC_AFTER.replace("indications=1 confirmed=1 last_gen=2",
                                   "indications=2 confirmed=2 last_gen=3").replace("reads=3","reads=5")
        cases = [dict(after=changed), dict(pan1=DP_PAN), dict(get=PC_GET.replace("ms=100", "ms=2000"))]
        cases += [dict(get=PC_GET.replace("002a0000", status))
                  for status in ("002a5004", "202a0000", "202b0000", "002b0000", "402b0000", "406b0000", "802b0000")]
        for case in cases:
            with self.subTest(case=case):
                self.check(1, WRITES[:1], "sample-pc-input", **case)
        for case in (dict(check=PC_CHECK.replace("002a", "202b")), dict(later=changed),
                     dict(pan2_end=DP_PAN), dict(pair=PAIR.replace("gen=1", "gen=2")),
                     dict(pair=PAIR.replace("ms=12", "ms=300"))):
            with self.subTest(case=case):
                p = self.check(1, WRITES[:2], "sample-pc-input", **case)
                self.assertEqual(p.stdout, "")

    def test_get_voltage_and_generation_bound_handoff(self):
        for case in (dict(), dict(delay="2", after=ACK),
                     dict(get=GET.replace("402b", "802b"), check=CHECK.replace("402b", "802b")),
                     dict(host=IDLE.replace("idle gen=0", "retry gen=2"), pair=PAIR.replace("5010000", "4500000")),
                     dict(pair=PAIR.replace("5010000", "5500000").replace("ua=0", "ua=107000"))):
            with self.subTest(case=case):
                p = self.check(0, WRITES, "staged-hub", **case)
                self.assertEqual(p.stdout, HUB+"\n")
        n = 2147483647
        p = self.check(0, WRITES[:2]+[f"-w kern.nxhost_start={n}"], "staged-hub", target=str(n),
                       pre=EVENTS.replace("gen=2", f"gen={n-1}"), prev=PREV.replace("gen=2", f"gen={n-1}"),
                       after=AFTER.replace("gen=3", f"gen={n}"), get=GET.replace("gen=3", f"gen={n}"),
                       check=CHECK.replace("gen=3", f"gen={n}"), result=HUB.replace("gen=3", f"gen={n}"))
        self.assertIn(f"gen={n}", p.stdout)

    def test_dp_idle_usb2_only(self):
        for args in (dict(), dict(alt0=DP_WAIT.replace("normal", "reverse"),
                                   alt1=DP_LINK.replace("normal", "reverse"),
                                   alt2=DP_CHECK.replace("normal", "reverse")),
                     dict(prev=DP_GET.replace("gen=4", "gen=3"),
                          alt0=DP_LINK.replace("gen=4", "gen=3").replace("1440", "1200"))):
            with self.subTest(case=args):
                proc = self.check(0, DP_WRITES, "staged-dp-idle", **args)
                self.assertEqual(proc.stdout, DP_HUB+"\n")
                self.assertEqual(proc.stderr.splitlines().count(DP_SNAP), 3)
        self.check(1, [], "staged-hub", pan=DP_PAN)
        self.check(2, [], "staged-dp-idle", "2")

    def test_dp_idle_gate_before_any_get(self):
        cases = [dict(pan=PAN), dict(pan=DP_PAN.replace("confirmed=271", "confirmed=270")),
                 dict(pan_end=DP_PAN.replace("271", "272")), dict(pan=DP_PAN.replace("wait=0", "wait=1")),
                 dict(pre=DP_EVENTS.replace("enabled=1", "enabled=0")), dict(user_id="501"),
                 dict(alt0_end=DP_WAIT.replace("normal", "reverse"))]
        cases += [dict(alt0=DP_WAIT.replace(a,b)) for a,b in (
            ("events=271","events=270"), ("age_ms=1200","age_ms=30000"), ("port=0","port=1"),
            ("alt=dp-hpd-low","alt=expired"), ("svid=ff01","svid=0000"), ("mux=3","mux=2"),
            ("pin=4","pin=6"), ("hpd=0","hpd=1"), ("irq_event=0","irq_event=1"),
            ("dp_mux_lanes=2","dp_mux_lanes=4"), ("applied=0","applied=1"))]
        for case in cases:
            with self.subTest(case=case):
                self.check(1, [], "staged-dp-idle", **case)

    def test_dp_idle_get_confirms_same_dock(self):
        cases = [dict(alt1=DP_WAIT), dict(alt1=DP_LINK.replace("normal", "reverse")),
                 dict(alt1_end=DP_LINK.replace("age_ms=1440","age_ms=1439")),
                 dict(get=DP_GET.replace("406b0000", "402b0000")),
                 dict(get=DP_GET.replace("406b0000", "406b0800")),
                 dict(pan1=DP_PAN.replace("271", "272"), alt1=DP_LINK.replace("271", "272")),
                 dict(after=DP_EVENTS.replace("gen=3", "gen=4").replace("=2 confirmed=2", "=3 confirmed=3"))]
        cases += [dict(alt1=DP_LINK.replace(a,b)) for a,b in (
            ("aux_target=normal","aux_target=reverse"), ("gate=hpd-low","gate=hpd"), (" gen=4"," gen=3"),
            ("qmp_gen=4","qmp_gen=3"), ("usb3-dp2","dp4"), ("usb_data=host","usb_data=device"))]
        for case in cases:
            with self.subTest(case=case):
                self.check(1, DP_WRITES[:1], "staged-dp-idle", **case)

    def test_dp_idle_voltage_and_handoff(self):
        cases = [dict(alt2_end=DP_CHECK.replace("hpd=0","hpd=1")),
                 dict(alt2=DP_CHECK.replace("age_ms=1640","age_ms=28000")),
                 dict(alt2=DP_CHECK.replace("normal","reverse")),
                 dict(pan2_end=DP_PAN.replace("271","272")),
                 dict(pair="usb_input=ready gen=1 uv=8502000 ua=1541000 age_ms=6 window_ms=3878")]
        cases += [dict(pair=PAIR.replace("5010000",v)) for v in ("4499999", "5500001")]
        for case in cases:
            with self.subTest(case=case):
                self.check(1, DP_WRITES[:2], "staged-dp-idle", **case)

    def test_registration_withdraws_battery_until_normal_refresh(self):
        registered = ACK.replace("gen=3", "gen=2").replace("reads=5", "reads=9")
        following = ACK.replace("last_gen=3", "last_gen=2").replace("reads=5", "reads=3")
        p = self.check(0, WRITES, "staged-hub", refresh="2", pre=registered, after=following)
        self.assertEqual(p.stderr.splitlines()[:4], ["-n kern.nxbat"] * 3 + [SNAP])
        self.check(1, [], "staged-hub", bat=BAT.replace("phase=6", "phase=9"))

    def test_no_unregistered_or_unsafe_requests(self):
        cases = [dict(user_id="501"), dict(platform_name="Linux"), dict(deny=SNAP), dict(host=HUB),
                 dict(adsp="1"), dict(glink="2"), dict(gate="1"), dict(pre_end=AFTER),
                 dict(bat=BAT.replace("usb=1", "usb=0")), dict(pan=PAN.replace("notices=0", "notices=1")),
                 dict(pan_end=PAN.replace("wait=0", "wait=1")), dict(in0=INPUT.replace("idle", "running")),
                 dict(prev=PREV.replace("0110", "0000")), dict(pre=EVENTS+"\nUNVERIFIED")]
        cases += [dict(pre=EVENTS.replace(a, b)) for a, b in (("enabled=1","enabled=0"),("basic=1","basic=0"),
                  ("ports=1","ports=2"),("indications=0","indications=1"), ("20000000","20000002"),
                  ("busy=0","busy=1"), ("diagnostic=0","diagnostic=1"), ("am_count=1","am_count=256"))]
        for case in cases:
            with self.subTest(case=case):
                self.check(1, [], "staged-hub", **case)

    def test_get_must_be_clean_and_current(self):
        cases = [dict(deny=WRITES[0]), dict(gate_after="1"), dict(after=EVENTS), dict(after_end=EVENTS),
                 dict(in1=PAIR), dict(after=ACK.replace("reads=5", "reads=4"))]
        cases += [dict(get=GET.replace(a,b)) for a,b in (("402b0000","402b5a44"), ("402b0000","202b0000"),
                  ("402b0000","802b0001"), ("gen=3","gen=2"), ("0110","0120"), ("2800","300"),
                  ("age_ms=100","age_ms=2000"), ("2800","2800 diagnostic=1"))]
        for case in cases:
            with self.subTest(case=case):
                self.check(1, WRITES[:1], "staged-hub", **case)

    def test_input_order_and_power(self):
        cases = [dict(deny=WRITES[1]), dict(later=ACK), dict(later_end=EVENTS),
                 dict(check=CHECK.replace("402b", "802b")), dict(check=CHECK.replace("300","99")),
                 dict(pair=INPUT)]
        cases += [dict(pair=PAIR.replace(a,b)) for a,b in (("5010000","4499999"), ("5010000","5500001"),
                  ("ua=0","ua=-1"), ("ua=0","ua=2147483647"), ("gen=1","gen=2"), ("gen=1","gen=0"),
                  ("age_ms=12","age_ms=300"), ("2400","2400\nUNVERIFIED"))]
        for case in cases:
            with self.subTest(case=case):
                self.check(1, WRITES[:2], "staged-hub", **case)

    def test_uncertain_result_never_reissues(self):
        cases = [dict(deny=WRITES[2]), dict(deny="-n kern.nxhost"), dict(result=HUB+"\nUNVERIFIED"),
                 dict(result=HUB.replace("phy=6", "host=retained"))]
        cases += [dict(result=HUB.replace(a,b)) for a,b in (("gen=3","gen=2"), ("input=1","input=2"),
                  ("host=hub","host=retained"), ("host=hub","host=retry"), ("mbps=480","mbps=12"),
                  ("halted=1","halted=0"), ("config=1","config=0"), ("result=15","result=14"))]
        for case in cases:
            with self.subTest(case=case):
                self.check(1, WRITES, "staged-hub", **case)
