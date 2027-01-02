"""Exercise the SSH-safe USB observation tool with a scripted sysctl."""
import os
from pathlib import Path
import shutil
import subprocess
import unittest


ROOT = Path(__file__).resolve().parents[1]
SHELL = shutil.which("sh") or next((str(p) for p in [Path("C:/Program Files/Git/bin/sh.exe")] if p.is_file()), None)
SOURCE = (ROOT / "scripts/nx729j-usb-role.sh").read_text(encoding="utf8")
READY = "ucsi=ready gen=6 version=0120 status=402b004d age_ms=1"
PORT = "typec st=2 attached=yes cc=cc1 power=sink vbus=present data=host ucsi=1/402b004d"
QUERY = "-w kern.nxucsi_query=1"
STAGED = "-w kern.nxucsi_start=1"
NOTIFY = "-w kern.nxucsi_start=5"
IDLE = "ucsi=idle gen=5 version=0000 err=0 window_ms=4000"
NEW = READY + " window_ms=3000"
INITIAL = IDLE.replace("gen=5", "gen=0")
FRESH = NEW.replace("gen=6", "gen=1")
FAILED = "ucsi=failed gen=1 version=0110 err=2 window_ms=900"
TRACE = (" step=18 elapsed_ms=4000 cci=10000000 get_rx=1 ack_rx=1 reads=20 notify=2"
         " bell_type=00000002 bell_cci=20000000")
CURRENT = PORT + " in11=0 cc_match=1"
PROBE = "-w kern.nxprobe=2"
PATH_READY = NEW.replace("402b004d", "402b0000")
PATH_PORT = (CURRENT.replace("402b004d", "402b0000") +
             " ucsi_gen=6 model=5147 kind=02ae misc=a9 sm=39 sink=02 src=00")
PATH_OK = " path=pd-host gate=ok usb2=1 usb3=1"
PATH_BLOCKED = " path=blocked gate=pan-ack usb2=0 usb3=0"
USB2_ONLY = " path=pd-host gate=usb2-only usb2=1 usb3=0"
USB2_PORT = PATH_PORT + " dp=inactive" + USB2_ONLY


@unittest.skipUnless(SHELL, "requires POSIX sh")
class USBRoleTool(unittest.TestCase):
    def run_tool(self, *args, **changes):
        # Use shell functions only in this in-memory copy. No real sysctl
        # invocation, privileged operation, filesystem state or delay.
        mock = r"""
uname() { echo "$platform_name"; }
id() { echo "$uid_answer"; }
stage=initial
sleep() {
    [ "$1" = 1 ] || exit 92
    echo wait >&2
    case "$stage" in initial) stage=window ;; first) stage=second ;; *) stage=third ;; esac
}
fake_sysctl() {
    [ "$#" = 2 ] || exit 93
    case "$*" in
        '-n kern.nxucsi')
            if [ "$stage" = initial ] && [ -n "${gate-}" ] && [ -n "$recheck" ]; then
                echo "$recheck"; return 0
            fi
            case "$stage" in
                initial) [ "$initial" != absent ] || return 1; echo "$initial" ;;
                window) echo "$next_window" ;;
                first) echo "$first" ;;
                second) echo "$second" ;;
                third) echo "$third" ;;
                after) echo "$after" ;;
            esac ;;
        '-n kern.nxtypec') echo "$port" ;;
        '-n kern.nxalt') echo alt=offline ;;
        '-n kern.nxpan') echo pan=offline ;;
        '-n kern.nxdpsw') echo DPSW st=partial aux_latch=isolated applied=0 ;;
        '-n kern.nxadsp_start'|'-n kern.nxglink_start'|'-n kern.nxucsi_start')
            [ "$deny" != "$2" ] || return 1
            case "$2" in
                kern.nxadsp_start) echo "$adsp" ;;
                kern.nxglink_start) echo "$glink" ;;
                kern.nxucsi_start)
                    case "$stage" in
                        initial|window) echo "$before_gate" ;;
                        first) echo "$first_gate" ;;
                        second|third) echo "$last_gate" ;;
                        after) echo "$after_gate" ;;
                    esac ;;
            esac ;;
        '-n kern.nxucsi_query'|'-n kern.nxprobe') [ "$deny" != "$2" ] || return 1; echo 0 ;;
        '-w kern.nxucsi_start=1'|'-w kern.nxucsi_start=5') echo "$*" >&2; stage=first; [ "$deny" != staged ] ;;
        '-w kern.nxucsi_query=1') echo "$*" >&2; stage=first; [ "$deny" != query ] ;;
        '-w kern.nxprobe=2') echo "$*" >&2; stage=after; [ "$deny" != probe ] ;;
        *) echo unexpected >&2; exit 94 ;;
    esac
}
"""
        fixture = dict(platform_name="Darwin", uid_answer="0", initial="ucsi=idle gen=5",
                       first=READY, second=READY, third=READY, after=READY, port=PORT, deny="",
                       adsp="3", glink="3", before_gate="1", first_gate="3", last_gate="3",
                       after_gate="3", recheck="")
        fixture["next_window"] = "ucsi=idle gen=5 window_ms=4000"
        fixture.update(changes)
        # Avoid the Windows Git shell launcher's command-line length limit.
        proc = subprocess.run([SHELL, "-s", "--", *args],
                              input=mock + SOURCE.replace("/usr/sbin/sysctl", "fake_sysctl"),
                              env=dict(os.environ, **fixture), capture_output=True, text=True, timeout=15)
        self.assertNotIn("unexpected", proc.stderr)
        writes = [s for s in proc.stderr.splitlines() if s.startswith("-w ")]
        return proc, writes

    def staged(self, **changes):
        case = dict(initial=IDLE, first=NEW, second=NEW, third=NEW, after=NEW, port=CURRENT)
        case.update(changes)
        return self.run_tool("staged-sample", **case)

    def notify(self, **changes):
        case = dict(initial=INITIAL, next_window=INITIAL, first=FRESH, second=FRESH, third=FRESH,
                    after=FRESH, port=CURRENT + " ucsi_gen=1")
        case.update(changes)
        return self.run_tool("staged-notify", **case)

    def test_default_cache_and_explicit_allowed_commands(self):
        subprocess.run([SHELL, "-n"], input=SOURCE, text=True, check=True)
        writes = [line.split("sysctl ", 1)[1].split(" >", 1)[0] for line in SOURCE.splitlines()
                  if "sysctl -w" in line]
        self.assertEqual(writes, [NOTIFY, STAGED, QUERY, PROBE])
        for args in ((), ("status",)):
            p, writes = self.run_tool(*args, initial="absent", uid_answer="501")
            self.assertEqual((p.returncode, writes), (0, []))
            self.assertIn("cached kern.nxucsi unavailable", p.stdout)
            self.assertIn("cached kern.nxtypec " + PORT, p.stdout)
            self.assertIn("cached kern.nxalt alt=offline", p.stdout)
            self.assertIn("cached kern.nxpan pan=offline", p.stdout)
            self.assertIn("cached kern.nxdpsw DPSW st=partial aux_latch=isolated applied=0", p.stdout)
        for args in (("sample", "again"), ("",), ("start",), ("staged-notify", "again"), ("notify",)):
            p, writes = self.run_tool(*args)
            self.assertEqual((p.returncode, writes), (2, []))

    def test_notify_requires_first_idle_nondiagnostic_window(self):
        for case in (dict(), dict(deny="kern.nxucsi_query"), dict(initial=INITIAL.replace("4000", "499")),
                     dict(port=CURRENT+" ucsi_gen=1 unused=UNVERIFIED"),
                     dict(recheck=INITIAL.replace("4000", "500")),
                     dict(first_gate="2", first=INITIAL.replace("idle", "pending")),
                     dict(first_gate="2", first=INITIAL.replace("idle", "running").replace("gen=0", "gen=1"))):
            with self.subTest(case=case):
                p, writes = self.notify(**case)
                self.assertEqual((p.returncode, writes), (0, [NOTIFY, PROBE]), p.stderr)
                self.assertIn("typec attached=yes cc=cc1 power=sink vbus=present data=host", p.stdout)
                self.assertNotIn("UNVERIFIED", p.stdout)
                self.assertIn("Snapshots agree on UCSI gen=1 status=402b004d", p.stdout)
        # Identical prerequisites never implicitly opt the older mode in.
        p, writes = self.staged(initial=INITIAL, first=FRESH, after=FRESH)
        self.assertEqual((p.returncode, writes), (0, [STAGED, PROBE]), p.stderr)

    def test_notify_refuses_wrong_session_even_if_it_changes_during_preflight(self):
        bad = [dict(uid_answer="501"), dict(platform_name="Linux"), dict(deny="kern.nxprobe"),
               dict(adsp="1"), dict(glink="2"), dict(recheck=INITIAL.replace("4000", "499")),
               dict(initial=INITIAL.replace("4000", "0"), next_window=INITIAL.replace("idle", "expired"))]
        bad += [dict(before_gate=g) for g in ("0", "2", "3", "4", "01", "1\n1")]
        for report in (IDLE, FRESH.replace("gen=1", "gen=0"), INITIAL.replace("0000", "0110"),
                       INITIAL.replace("idle", "expired"), INITIAL.replace("idle", "pending"),
                       INITIAL.replace("4000", "750") + " diagnostic=1", INITIAL.replace("err=0", "err=1")):
            bad.extend([dict(initial=report), dict(recheck=report)])
        for case in bad:
            with self.subTest(case=case):
                p, writes = self.notify(**case)
                self.assertEqual((p.returncode, writes, p.stdout), (1, [], ""), p.stderr)

    def test_notify_never_retries_or_falls_back(self):
        pending = INITIAL.replace("idle", "pending")
        for case in (dict(deny="staged"), dict(first_gate="1"), dict(first_gate="4", first=pending),
                     dict(first_gate="2", first=pending, last_gate="1"),
                     dict(first_gate="2", first=pending, last_gate="2", second=pending, third=pending),
                     dict(first_gate="3", first=pending), dict(first=NEW),
                     dict(first=FRESH.replace("3000", "990")+" diagnostic=1")):
            with self.subTest(case=case):
                p, writes = self.notify(**case)
                self.assertEqual((p.returncode, writes, p.stdout), (1, [NOTIFY], ""), p.stderr)
        for case in (dict(after_gate="4"), dict(after=NEW), dict(port=CURRENT+" ucsi_gen=2"),
                     dict(port=CURRENT+"\nUNVERIFIED"), dict(after=FRESH+" UNVERIFIED")):
            with self.subTest(case=case):
                p, writes = self.notify(**case)
                self.assertEqual((p.returncode, writes, p.stdout), (1, [NOTIFY, PROBE], ""), p.stderr)
                self.assertNotIn("UNVERIFIED", p.stderr)

    def test_staged_failure_is_validated_with_or_without_trace(self):
        # The report can be published just before or after the staged gate.
        for suffix, gate in (("", "4"), (TRACE, "2"), (TRACE, "4"), (TRACE.replace("step=18", "step=0"), "4"),
                             (TRACE.replace("step=18", "step=11").replace("4000", "4294967295"), "4")):
            with self.subTest(suffix=suffix, gate=gate):
                p, writes = self.notify(first_gate=gate, first=FAILED+suffix)
                self.assertEqual((p.returncode, writes, p.stdout), (1, [NOTIFY], ""), p.stderr)
                self.assertIn("gen=1 version=0110 err=2 (timeout)" + suffix, p.stderr)
                self.assertIn("No retry sent", p.stderr)
        p, writes = self.staged(first_gate="2", first=IDLE.replace("idle", "pending"), last_gate="4",
                                second=FAILED.replace("gen=1", "gen=6")+TRACE.replace("step=18", "step=6"))
        self.assertEqual((p.returncode, writes, p.stdout), (1, [STAGED], ""), p.stderr)
        self.assertIn("err=2 (timeout) step=6", p.stderr)
        p, writes = self.staged(initial=INITIAL.replace("4000","800")+" diagnostic=1", first_gate="4",
                                first=FAILED+TRACE+" diagnostic=1")
        self.assertEqual((p.returncode, writes), (1, [STAGED]), p.stderr)
        self.assertIn("err=2 (timeout)"+TRACE, p.stderr)

    def test_staged_rejects_malformed_failure_without_echo(self):
        valid = FAILED+TRACE
        bad = [valid+" UNVERIFIED", valid+"\nUNVERIFIED", valid+" step=18", valid.rsplit(" ", 1)[0]]
        bad += [valid.replace(a, b) for a,b in (("err=2", "err=0"), ("err=2", "err=8"), ("gen=1", "gen=2"),
                ("step=18", "step=19"), ("step=18", "step=01"), ("4000", "4294967296"),
                ("cci=10000000", "cci=UNVERIFIED"), ("get_rx=1","get_rx=2"), ("ack_rx=1", "ack_rx=01"),
                ("reads=20", "reads=-1"), ("notify=2", "notify=4294967296"),
                ("bell_type=00000002", "bell_type=0"), ("bell_cci=20000000", "bell_cci=aaaaaaaaa"))]
        for report in bad:
            with self.subTest(report=report):
                p, writes = self.notify(first_gate="4", first=report)
                self.assertEqual((p.returncode, writes, p.stdout), (1, [NOTIFY], ""), p.stderr)
                self.assertNotIn("UNVERIFIED", p.stderr)
                self.assertNotIn("err=", p.stderr)

    def test_staged_first_and_later_samples(self):
        pending = IDLE.replace("idle", "pending")
        running = pending.replace("pending", "running").replace("gen=5", "gen=6")
        v11 = NEW.replace("0120", "0110")
        for case in (dict(deny="kern.nxucsi_query"), dict(before_gate="3", initial=NEW.replace("gen=6", "gen=5")),
                     dict(first=v11, after=v11), dict(first_gate="2", first=pending),
                     dict(first_gate="2", first=running), dict(first_gate="2", first=NEW),
                     dict(initial=IDLE.replace("4000", "100"), next_window=IDLE),
                     dict(after=NEW.replace("age_ms=1", "age_ms=3999"))):
            with self.subTest(case=case):
                p, writes = self.staged(**case)
                self.assertEqual((p.returncode, writes), (0, [STAGED, PROBE]), p.stderr)
                self.assertIn("Snapshots agree on UCSI gen=6 status=402b004d", p.stdout)
        p, writes = self.run_tool("sample", deny="kern.nxucsi_start")
        self.assertEqual((p.returncode, writes), (0, [QUERY, PROBE]), p.stderr)

    def test_open_port_notification_distinguishes_pmic_from_ucsi_failure(self):
        port = ("typec st=-7 attached=unknown cc=unknown power=unknown vbus=unknown data=unknown dp=inactive "
                "ucsi=1/00000000 model=5147 kind=02ae sink=00 sm=00 misc=00 peer=unknown src=00 eusb=unknown "
                "rep=0000/00/00/00/00 ccmode=unknown term=unknown mismatch=sm untrusted=c3/c2 sm_e0_xor=00 "
                "sm_low_only=1 untrusted_misc=00/00")
        word = FRESH.replace("402b004d", "00000000").replace("version=0120", "version=0110")
        for value in (port, port.replace("misc=00/00", "misc=40/40"),
                      port.replace("c3/c2", "c6/c5").replace("misc=00/00", "misc=82/82 cc_open_hint=1")):
            p, writes = self.notify(first=word, after=word, port=value)
            self.assertEqual((p.returncode, writes), (1, [NOTIFY, PROBE]))
            self.assertIn("UCSI GET completed with no reported partner", p.stderr)
            self.assertNotIn("Snapshots agree", p.stdout)
        for value in (port+" private", port+"\n"+port, port.replace("c3/c2", "c3/42"),
                      port.replace("misc=00/00", "misc=00/40"), port.replace("low_only=1", "low_only=0")):
            p, writes = self.notify(first=word, after=word, port=value)
            self.assertEqual((p.returncode, writes), (1, [NOTIFY, PROBE]))
            self.assertNotIn("GET completed", p.stderr)
            self.assertNotIn("private", p.stdout+p.stderr)
        p, writes = self.notify(port=port)
        self.assertEqual((p.returncode, writes), (1, [NOTIFY, PROBE]))
        self.assertNotIn("GET completed", p.stderr)

    def test_staged_pc_then_powered_hub(self):
        # A PC and a PD hub can both supply the phone with opposite data roles.
        # Each explicit request must consume a different connector generation.
        for previous, gate, word, role, cc, pin in ((0, "1", "20290000", "device", "cc2", 1),
                                                   (1, "3", "402b0000", "host", "cc1", 0),
                                                   (4294967294, "3", "402b0000", "host", "cc2", 1)):
            sample = NEW.replace("gen=6", f"gen={previous+1}").replace("402b004d", word)
            port = PORT.replace("402b004d", word).replace("host", role).replace("cc1", cc)
            p, writes = self.staged(initial=IDLE.replace("gen=5", f"gen={previous}"), before_gate=gate,
                                    first=sample, after=sample, port=port + f" in11={pin} cc_match=1")
            self.assertEqual((p.returncode, writes), (0, [STAGED, PROBE]), p.stderr)
            self.assertIn(f"Snapshots agree on UCSI gen={previous+1}", p.stdout)

    def test_path_candidates_and_older_kernel(self):
        source = PATH_PORT.replace("power=sink", "power=source").replace(
            "misc=a9", "misc=69").replace("sink=02 src=00", "sink=00 src=28")
        for word, port, path in (
                ("402b0000", CURRENT.replace("402b004d", "402b0000"), ""),
                ("402b0000", PATH_PORT, PATH_OK),
                ("402b0000", PATH_PORT, PATH_BLOCKED),
                ("402b0004", PATH_PORT, PATH_BLOCKED.replace("pan-ack", "changed")),
                ("406b0000", PATH_PORT, PATH_OK.replace("usb3=1", "usb3=0")),
                ("406b0000", PATH_PORT, PATH_OK.replace("usb3=1", "usb3=0") +
                 " dp_sig=high dp_pin=c dp_dpair=independent dp_ss=occupied"),
                ("802b0000", PATH_PORT.replace("cc1", "cc2").replace("in11=0", "in11=1").replace(
                    "misc=a9", "misc=ab").replace("sm=39", "sm=19"), PATH_OK),
                ("202d0000", PATH_PORT.replace("data=host", "data=device"), PATH_OK.replace("pd-host", "device")),
                ("203b0000", source.replace("data=host", "data=device"), PATH_OK.replace("pd-host", "device")),
                ("40390000", source, PATH_OK.replace("pd-host", "source-host"))):
            ready = PATH_READY.replace("402b0000", word)
            with self.subTest(word=word, path=path):
                p, writes = self.staged(first=ready, after=ready, port=port.replace("402b0000", word)+path)
                self.assertEqual((p.returncode, writes), (0, [STAGED, PROBE]), p.stderr)
                self.assertIn("enumeration remains unverified", p.stdout)
                if path:
                    self.assertIn(path.partition(" dp_sig=")[0]+"\n", p.stdout)
                    self.assertIn("protocol candidates only", p.stdout)
                else:
                    self.assertNotIn("path=", p.stdout)

    def test_path_rejects_bad_tuple_without_echo_or_retry(self):
        for path in (PATH_OK[:-1], PATH_OK[:-7], " path", " gate=ok", " usb2=1", " usb3=1",
                     PATH_OK+" usb2=1", PATH_OK.replace("pd-host","source-host"),
                     PATH_OK.replace("pd-host","device"), PATH_OK.replace("pd-host","UNVERIFIED"),
                     PATH_OK.replace("usb2=1","usb2=0"), PATH_OK.replace("usb3=1","usb3=0"),
                     PATH_OK.replace("usb3=1","usb3=01"), PATH_OK.replace("gate=ok","gate=pan"),
                     PATH_BLOCKED.replace("pan-ack","UNVERIFIED"), PATH_BLOCKED.replace("pan-ack","ok"),
                     PATH_BLOCKED.replace("usb2=0","usb2=1"), PATH_BLOCKED.replace("usb3=0","usb3=1")):
            with self.subTest(path=path):
                p, writes = self.staged(first=PATH_READY, after=PATH_READY, port=PATH_PORT+path)
                self.assertEqual((p.returncode, writes, p.stdout), (1, [STAGED, PROBE], ""), p.stderr)
                self.assertNotIn("UNVERIFIED", p.stderr)

    def test_usb2_only_is_an_independent_candidate(self):
        source = USB2_PORT.replace("power=sink", "power=source").replace(
            "misc=a9", "misc=69").replace("sink=02 src=00", "sink=00 src=28")
        for word, port, path in (
                ("402b0000", USB2_PORT, "pd-host"),
                ("802b0000", USB2_PORT.replace("cc1", "cc2").replace("in11=0", "in11=1").replace(
                    "misc=a9", "misc=2b"), "pd-host"),
                ("202b0000", USB2_PORT.replace("data=host", "data=device"), "device"),
                ("203b0000", source.replace("data=host", "data=device"), "device"),
                ("40390000", source, "source-host")):
            ready = PATH_READY.replace("402b0000", word)
            port = port.replace("402b0000", word).replace("pd-host", path)
            with self.subTest(word=word):
                p, writes = self.staged(first=ready, after=ready, port=port)
                self.assertEqual((p.returncode, writes), (0, [STAGED, PROBE]), p.stderr)
                self.assertIn(USB2_ONLY.replace("pd-host", path)+"\n", p.stdout)
                self.assertIn("protocol candidates only", p.stdout)
                self.assertIn("enumeration remains unverified", p.stdout)

    def test_usb2_only_requires_inactive_dp_clean_status_and_matching_cc(self):
        bad = [(" dp=inactive", ""), ("dp=inactive", "dp=active"), ("dp=inactive", "dp=unknown"),
               ("dp=inactive", "dp=inactive dp=inactive"), ("usb2=1", "usb2=0"), ("usb3=0", "usb3=1"),
               ("usb3=0", "usb3=00"), ("usb2-only", "ok"), ("usb2-only", "usb2-only gate=ok"),
               ("pd-host", "device"), ("pd-host", "source-host"), ("pd-host", "blocked"),
               ("data=host", "data=unknown"), (" ucsi_gen=6", ""), ("ucsi_gen=6", "ucsi_gen=5"),
               ("cc_match=1", "cc_match=0"), ("in11=0", "in11=1"), ("misc=a9", "misc=ab"),
               ("misc=a9", "misc=ad"), ("sm=39", "sm=c0"), ("sink=02", "sink=00"),
               (" src=00", ""), ("model=5147", "model=5148"), ("kind=02ae", "kind=02af"),
               ("src=00", "src=00 spmi=00000000 apid=4"), ("402b0000", "406b0000")]
        bad.extend(("402b0000", f"402b{1 << bit:04x}") for bit in range(16))
        for old, new in bad:
            ready = PATH_READY.replace(old, new)
            with self.subTest(old=old, new=new):
                p, writes = self.staged(first=ready, after=ready, port=USB2_PORT.replace(old, new))
                self.assertEqual((p.returncode, writes, p.stdout), (1, [STAGED, PROBE], ""), p.stderr)

    def test_acknowledged_bc_never_implies_device(self):
        ready = PATH_READY.replace("402b0000", "002a0000")
        obs = (PATH_PORT.replace("402b0000", "002a0000").replace("data=host","data=unknown") +
               " dp=inactive" + PATH_BLOCKED.replace("pan-ack","partner"))
        for old,new in (("partner","partner"), ("partner","pending"), ("cc1","cc2"),
                        ("usb2=0","usb2=1"), ("data=unknown","data=device"), ("sm=39","sm=39 spmi=00000009"),
                        ("ucsi_gen=6","ucsi_gen=5"), ("partner","ucsi"), ("sm=39","sm=c3")):
            p,writes=self.staged(first=ready,after=ready,port=obs.replace(old,new))
            self.assertEqual((p.returncode,writes),(1,[STAGED,PROBE]))
            self.assertEqual("BC input detected" in p.stderr, new in ("partner","pending"), p.stderr)
            self.assertNotIn("data=device", p.stdout)

    def test_latched_change_reports_only_the_ucsi_partner(self):
        # Two actual 1.1 observations. A dock and a PC both supplied VBUS.
        # The physical samples agree, but neither status can establish a role.
        for gen, word, cc, misc, pin, partner in ((1, "202b5a44", "cc2", "ab", 1, "DFP"),
                                                 (2, "402b5a44", "cc1", "29", 0, "UFP")):
            ready = f"ucsi=ready gen={gen} version=0110 status={word} age_ms=1100 window_ms=0"
            port = (f"typec st=2 attached=yes cc={cc} power=sink vbus=present data=unknown dp=inactive "
                    f"ucsi=1/{word} model=5147 kind=02ae sink=02 sm=39 misc={misc} peer=rp-3 src=00 "
                    f"eusb=unforced in11={pin} cc_match=1 ucsi_gen={gen}"
                    " path=blocked gate=pending usb2=0 usb3=0")
            opts = dict(initial=IDLE.replace("gen=5", f"gen={gen-1}"), before_gate="1" if gen == 1 else "3",
                        first=ready, after=ready.replace("1100", "1500"), port=port)
            with self.subTest(partner=partner):
                p, writes = (self.notify if gen == 1 else self.staged)(**opts)
                self.assertEqual((p.returncode, writes, p.stdout), (1, [NOTIFY if gen == 1 else STAGED, PROBE], ""))
                self.assertIn(f"UCSI reports a {partner} partner", p.stderr)
                self.assertIn("change flags are still set", p.stderr)
                for key in ("data=", "path=", "usb2=", "usb3=", "Snapshots agree", "succeeded"):
                    self.assertNotIn(key, p.stderr)

    def test_latched_change_diagnostic_requires_paired_raw_evidence(self):
        ready = PATH_READY.replace("402b0000", "402b5a44")
        observed = PATH_PORT.replace("402b0000", "402b5a44").replace("data=host", "data=unknown")
        observed += " dp=inactive" + PATH_BLOCKED.replace("pan-ack", "changed")
        for old, new in ((" ucsi_gen=6", ""), ("ucsi_gen=6", "ucsi_gen=5"), ("cc_match=1", "cc_match=0"),
                         ("in11=0", "in11=1"), ("cc1", "cc2"), ("misc=a9", "misc=ab"), ("sm=39", "sm=c1"),
                         ("power=sink", "power=source"), ("present", "absent"), ("kind=02ae", "kind=02af"),
                         ("sink=02", "sink=00"), (" src=00", ""), ("src=00", "src=00 vconn_oc=1"),
                         ("src=00", "src=00 apid=2"), ("usb3=0", "usb3=1"), ("changed", "UNVERIFIED"),
                         ("data=unknown", "data=host"), ("dp=inactive", "dp=active"), (" path=blocked", ""),
                         ("age_ms=1", "age_ms=0"), ("version=0120", "version=0110")):
            with self.subTest(old=old, new=new):
                p, writes = self.staged(first=ready, after=ready.replace(old, new), port=observed.replace(old, new))
                self.assertEqual((p.returncode, writes, p.stdout), (1, [STAGED, PROBE], ""), p.stderr)
                self.assertNotIn("UCSI reports", p.stderr)
                self.assertNotIn("UNVERIFIED", p.stderr)

    def test_path_rejects_mixed_generations_or_contact(self):
        for old, new in ((" ucsi_gen=6",""), ("ucsi_gen=6","ucsi_gen=5"), ("model=5147","model=05147"),
                         ("kind=02ae","kind=02af"), ("misc=a9","misc=ab"), ("misc=a9","misc=69"),
                         ("misc=a9","misc=ad"), ("misc=a9","misc=zz"), ("sm=39","sm=00"),
                         ("sm=39","sm=c0"), ("src=00","src=04"), ("sink=02","sink=06"),
                         (" src=00",""), ("sink=02","sink=02 sink=02"), ("402b0000","402b1000"),
                         ("402b0000","402b004d")):
            ready = PATH_READY.replace(old, new)
            with self.subTest(old=old, new=new):
                p, writes = self.staged(first=ready, after=ready, port=PATH_PORT.replace(old,new)+PATH_OK)
                self.assertEqual((p.returncode, writes, p.stdout), (1, [STAGED, PROBE], ""), p.stderr)

    def test_path_unstaged_requires_fresh_bracketing_reports(self):
        for after, rc in ((PATH_READY,0), (PATH_READY.replace("age_ms=1","age_ms=0"),1),
                          (PATH_READY.replace("0120","0110"),1), (PATH_READY.replace("age_ms=1","age_ms=4000"),1),
                          (PATH_READY.replace(" age_ms=1",""),1)):
            with self.subTest(after=after):
                p, writes = self.run_tool("sample", first=PATH_READY, after=after, port=PATH_PORT+PATH_OK)
                self.assertEqual((p.returncode, writes), (rc, [QUERY, PROBE]), p.stderr)
                self.assertEqual(PATH_OK in p.stdout, rc==0)

    def test_staged_gates_and_window_fail_before_write(self):
        bad = [dict(initial="ucsi=idle gen=5"), dict(uid_answer="501"), dict(platform_name="Linux"),
               dict(initial=IDLE.replace("0000", "0100")), dict(initial=IDLE.replace("5 ", "4294967295 ")),
               dict(recheck=IDLE.replace("4000", "499")), dict(recheck=IDLE.replace("gen=5", "gen=6")),
               dict(recheck=IDLE.replace("idle", "running")), dict(deny="kern.nxprobe")]
        for oid in ("nxadsp_start", "nxglink_start", "nxucsi_start"):
            bad.append(dict(deny="kern." + oid))
        for state in ("0", "1", "2", "4", "03", "3\n3"):
            bad += [dict(adsp=state), dict(glink=state)]
            if state != "1":
                bad.append(dict(before_gate=state))
        for case in bad:
            with self.subTest(case=case):
                p, writes = self.staged(**case)
                self.assertEqual((p.returncode, writes), (1, []), p.stderr)

    def test_staged_diagnostic_is_protocol_only(self):
        marker = " diagnostic=1"
        idle = IDLE.replace("4000", "990") + marker
        ready = NEW.replace("3000", "810") + marker
        p, writes = self.staged(initial=idle, first=ready, deny="kern.nxprobe")
        self.assertEqual((p.returncode, writes), (0, [STAGED]), p.stderr)
        self.assertIn("USB role and enumeration remain unverified", p.stdout)
        self.assertNotIn("Snapshots agree", p.stdout)
        for first in (NEW, ready.replace("810", "1001"), ready.replace("810", "0")):
            p, writes = self.staged(initial=idle, first=first)
            self.assertEqual((p.returncode, writes), (1, [STAGED]), p.stderr)

    def test_staged_local_expiry_is_not_success_or_a_retry(self):
        for gate in (1, 2):
            p, writes = self.staged(first_gate=str(gate), last_gate="1",
                                    first=IDLE.replace("idle", "pending"))
            self.assertEqual((p.returncode, writes), (1, [STAGED]), p.stderr)
            self.assertIn("Local queue may have expired", p.stderr)
            self.assertIn("No retry sent", p.stderr)
            self.assertNotIn("Snapshots agree", p.stdout)

    def test_staged_no_retry_after_submission(self):
        bad = [dict(deny="staged"), dict(first_gate="2", last_gate="2"),
               dict(first_gate="2", first=IDLE.replace("idle", "pending").replace("gen=5", "gen=7")),
               dict(first=IDLE.replace("idle", "running")), dict(first=NEW+" version=0120"),
               dict(first=NEW+" age_ms=1"), dict(first=NEW+" diagnostic=1"), dict(first=READY)]
        bad += [dict(first_gate=g) for g in ("0", "1", "4", "03", "3\n3")]
        bad += [dict(first=NEW.replace("0120", s)) for s in ("0000", "0200", "01200")]
        bad += [dict(first=NEW.replace("gen=6", "gen="+s)) for s in ("5", "7", "06")]
        bad += [dict(first=NEW.replace("age_ms=1", "age_ms="+s)) for s in ("-1", "01", "4000")]
        for case in bad:
            with self.subTest(case=case):
                p, writes = self.staged(**case)
                self.assertEqual((p.returncode, writes), (1, [STAGED]), p.stderr)
                self.assertNotIn("Snapshots agree", p.stdout)

    def test_staged_port_cache_generation(self):
        p, writes = self.staged(port=CURRENT+" ucsi_gen=6")
        self.assertEqual((p.returncode, writes), (0,[STAGED,PROBE]), p.stderr)
        for tail in ("ucsi_gen=5", "ucsi_gen=06", "ucsi_gen=7", "ucsi_gen=0", "ucsi_gen",
                     "ucsi_gen=6 ucsi_gen=6", "ucsi_gen=6 vconn_oc=1"):
            p, writes = self.staged(port=CURRENT+" "+tail)
            self.assertEqual((p.returncode, writes), (1,[STAGED,PROBE]), p.stderr)
            self.assertNotIn("Snapshots agree",p.stdout)

    def test_staged_require_same_generation_version_age_and_direction(self):
        for case in (dict(after_gate="4"), dict(port=PORT), dict(port=CURRENT.replace("in11=0", "in11=1")),
                     dict(after=NEW.replace("gen=6", "gen=7")), dict(after=NEW.replace("0120", "0110")),
                     dict(after=NEW.replace("age_ms=1", "age_ms=0")), dict(after=NEW.replace("age_ms=1", "age_ms=4000")),
                     dict(after=NEW.replace("004d", "004f")), dict(after=IDLE.replace("idle", "expired"))):
            with self.subTest(case=case):
                p, writes = self.staged(**case)
                self.assertEqual((p.returncode, writes), (1, [STAGED, PROBE]), p.stderr)
                self.assertNotIn("Snapshots agree", p.stdout)

    def test_refuse_unsafe_initial_state(self):
        invalid = ["absent", "ucsi=unknown gen=5", "ucsi=idle gen=-1", "ucsi=ready gen=5", "ucsi=idle gen=4294967295",
                   "ucsi=idle gen=5 gen=6", "ucsi=idle gen=4294967296", "ucsi=idle gen=1\n" + READY]
        invalid += [f"ucsi={phase} gen=5" for phase in ("offline", "pending", "running", "failed")]
        for case in [{"uid_answer": "501"}, {"platform_name": "Linux"}, {"deny": "kern.nxucsi_query"},
                     {"deny": "kern.nxprobe"}] + [{"initial": x} for x in invalid]:
            with self.subTest(case=case):
                p, writes = self.run_tool("sample", **case)
                self.assertEqual((p.returncode, writes), (1, []), p.stderr)

    def test_one_query_and_one_probe(self):
        for case in [{}, {"initial": "ucsi=expired gen=5", "first": "ucsi=pending gen=5",
                         "second": "ucsi=running gen=6", "after": READY.replace("ms=1", "ms=229")},
                     {"initial": READY.replace("gen=6", "gen=5"), "port": PORT.replace("4d", "4D")}]:
            with self.subTest(case=case):
                p, writes = self.run_tool("sample", **case)
                self.assertEqual((p.returncode, writes), (0, [QUERY, PROBE]), p.stderr)
                self.assertIn("Snapshots agree on UCSI gen=6 status=402b004d", p.stdout)
                self.assertIn("enumeration remains unverified", p.stdout)

    def test_diagnostic_only_queries_ucsi(self):
        marker = " diagnostic=1"
        idle = "ucsi=idle gen=5 window_ms=999" + marker
        ready = READY + " window_ms=800" + marker
        for case in (dict(initial=idle, first=ready),
                     dict(initial=idle.replace("999", "250"), next_window=idle,
                          first="ucsi=pending gen=5" + marker, second="ucsi=running gen=6" + marker,
                          third=ready)):
            with self.subTest(case=case):
                # The diagnostic owner can work with no local probe handler.
                p, writes = self.run_tool("sample", deny="kern.nxprobe", **case)
                self.assertEqual((p.returncode, writes), (0, [QUERY]), p.stderr)
                self.assertIn(ready, p.stdout)
                self.assertIn("UCSI diagnostic succeeded", p.stdout)
                self.assertIn("USB role and enumeration remain unverified", p.stdout)
                self.assertNotIn("Snapshots agree", p.stdout)
                self.assertNotIn(PORT, p.stdout)

    def test_diagnostic_rejects_malformed_changed_or_stale_reports(self):
        marker = " diagnostic=1"
        idle = "ucsi=idle gen=5 window_ms=980" + marker
        for suffix in (" diagnostic", " diagnostic=0", " diagnostic=01", marker + marker,
                       marker + " window_ms=1000"):
            with self.subTest(suffix=suffix):
                p, writes = self.run_tool("sample", initial="ucsi=idle gen=5" + suffix)
                self.assertEqual((p.returncode, writes), (1, []), p.stderr)
        p, writes = self.run_tool("sample", initial=idle.replace("980", "0"))
        self.assertEqual((p.returncode, writes), (1, []), p.stderr)
        for case in (dict(initial=idle), dict(first=READY + marker),
                     dict(initial=idle, first="ucsi=pending gen=5" + marker, second=READY),
                     dict(initial=idle, first=READY.replace("gen=6", "gen=5") + marker),
                     dict(initial=idle, first="ucsi=failed gen=6" + marker),
                     dict(initial=idle, first=READY + marker + marker)):
            with self.subTest(case=case):
                p, writes = self.run_tool("sample", **case)
                self.assertEqual((p.returncode, writes), (1, [QUERY]), p.stderr)
                self.assertNotIn("diagnostic succeeded", p.stdout)

    def test_power_and_data_are_separate(self):
        for word, power, data in (("402b004d", "sink", "host"), ("203b004d", "source", "device"),
                                  ("2029004d", "sink", "device"), ("8039004d", "source", "host"),
                                  ("00000000", "none", "none")):
            ready = READY.replace("402b004d", word)
            port = PORT.replace("402b004d", word).replace("sink", power).replace("host", data)
            if data == "none":
                port = port.replace("yes", "no").replace("cc1", "none").replace("present", "absent")
            with self.subTest(word=word):
                p, writes = self.run_tool("sample", first=ready, after=ready, port=port)
                self.assertEqual((p.returncode, writes), (0, [QUERY, PROBE]), p.stderr)
                self.assertIn("Snapshots agree", p.stdout)

    def test_same_sample_orientation(self):
        for cc, pin in (("cc1", "0"), ("cc2", "1")):
            p, writes = self.run_tool("sample", port=PORT.replace("cc1", cc) + f" in11={pin} cc_match=1")
            self.assertEqual((p.returncode, writes), (0, [QUERY, PROBE]), p.stderr)
        for fields in ("in11=1 cc_match=1", "in11=0 cc_match=0", "in11=na cc_match=na",
                       "in11=0", "cc_match=1", "in11=00 cc_match=1", "in11=0 cc_match=1 in11=1"):
            with self.subTest(fields=fields):
                p, writes = self.run_tool("sample", port=PORT + " " + fields)
                self.assertEqual((p.returncode, writes), (1, [QUERY, PROBE]), p.stderr)
                self.assertNotIn("Snapshots agree", p.stdout)
        unplugged = READY.replace("402b004d", "00000000")
        port = "typec st=2 attached=no cc=none power=none vbus=absent data=none ucsi=1/00000000 in11=0"
        for match, rc in (("na", 0), ("1", 1)):
            p, writes = self.run_tool("sample", first=unplugged, after=unplugged, port=port + " cc_match=" + match)
            self.assertEqual((p.returncode, writes), (rc, [QUERY, PROBE]), p.stderr)

    def test_reject_echo_without_matching_role(self):
        for old, new in (("attached=yes", "attached=no"), ("cc1", "unknown"), ("present", "absent"),
                         ("sink", "source"), ("host", "device"), ("host", "unknown"),
                         ("data=host", ""), ("cc=cc1", "cc=cc1 cc=cc2"), ("power=sink", "power=sink power=sink"),
                         ("402b004d", "4023004d"), ("402b004d", "402b80cd"), ("402b004d", "400b004d"),
                         ("402b004d", "402b00cd"), ("402b004d", "402b014d"), ("402b004d", "402b084d"),
                         ("402b004d", "402b404d"), ("402b004d", "602b004d"), ("402b004d", "4029004d")):
            ready = READY.replace(old, new)
            with self.subTest(old=old, new=new):
                p, writes = self.run_tool("sample", first=ready, after=ready, port=PORT.replace(old, new))
                self.assertEqual((p.returncode, writes), (1, [QUERY, PROBE]), p.stderr)
                self.assertNotIn("Snapshots agree", p.stdout)
                self.assertIn("Cannot cross-check", p.stderr)

    def test_wait_only_for_cached_battery_window(self):
        p, writes = self.run_tool("sample", initial="ucsi=idle gen=5 window_ms=300")
        self.assertEqual((p.returncode, writes), (0, [QUERY, PROBE]), p.stderr)
        self.assertEqual(p.stderr.count("wait\n"), 1)
        for other in ("ucsi=idle gen=6 window_ms=1000", "ucsi=failed gen=5 window_ms=4000",
                      "ucsi=ready gen=5 window_ms=1 window_ms=2", "ucsi=idle gen=5 window_ms=6000"):
            p, writes = self.run_tool("sample", initial="ucsi=idle gen=5 window_ms=0", next_window=other)
            self.assertEqual((p.returncode, writes), (1, []), p.stderr)

    def test_no_probe_after_failed_or_old_query(self):
        busy = "ucsi=running gen=6"
        for case in [{"initial": READY}, {"initial": "ucsi=idle gen=4"}, {"deny": "query"},
                     {"first": READY + " status=01020304"},
                     {"first": READY.replace("402b004d", "abcd")}, {"first": "ucsi=failed gen=6"},
                     {"first": busy, "second": busy, "third": busy}]:
            with self.subTest(case=case):
                p, writes = self.run_tool("sample", **case)
                self.assertEqual((p.returncode, writes), (1, [QUERY]), p.stderr)
                self.assertEqual(p.stderr.count("wait\n"), 6 if "third" in case else 0)

    def test_reject_independent_or_stale_port_data(self):
        for case in [{"deny": "probe"}, {"after": "ucsi=expired gen=6"}, {"after": READY.replace("gen=6", "gen=7")},
                     {"after": READY.replace("004d", "00ce")}, {"port": PORT.replace("st=2", "st=-7")},
                     {"port": PORT.replace("ucsi=1", "ucsi=0")}, {"port": PORT.replace("004d", "00ce")},
                     {"port": "typec st=2"}, {"port": PORT + " ucsi=1/402b004d"}]:
            with self.subTest(case=case):
                p, writes = self.run_tool("sample", **case)
                self.assertEqual((p.returncode, writes), (1, [QUERY, PROBE]), p.stderr)
                self.assertNotIn("Snapshots agree", p.stdout)
                if "deny" not in case:
                    self.assertIn("Cannot cross-check", p.stderr)
