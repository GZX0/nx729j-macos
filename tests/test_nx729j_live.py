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


class CachedSnapshot(unittest.TestCase):
    def frame(self, first=None, last=None, **rows):
        body = []
        for key, value in zip(live["_CACHE_KEYS"], [first] +
                              [rows.get(key) for _, key, _ in live["_CACHE_ROWS"]] + [last]):
            body.append(key.encode() + (b"|na|\n" if value is None else b"|ok|" + value + b"\n"))
        return b"".join(body)

    @staticmethod
    def stamp(gen=2, charge=2500, temp=900, index=None):
        ages = ["na"]*18
        ages[2], ages[7] = str(temp), str(charge)
        if index is not None:
            ages[index] = "1"
        return f"cache=1 gen={gen} age_ms={'/'.join(ages)}".encode()

    temp = (b"TSENS st=ok units=dC cpu=523 gpu=428 cpu0_2=440 cpu3_6=523 cpu7=467 ddr=412 "
            b"mapped=7 ready=7 valid=ffe0/20e/1fe enabled=ffe0/20e/1fe alarm=0/0/0 "
            b"v=20080000/20080000/20080000")
    charge = b"SCPQ st=2 phase=disabled path=usb chgr=87 en=00 ibat=05 dcdc=e2 usb=11"

    def test_single_exchange(self):
        data = self.frame(self.stamp(), self.stamp(charge=2516,temp=915),
                          nxtemp=self.temp,nxcharge=self.charge,
                          nxusbinput=b"usb_input=offline gen=0 err=0 window_ms=0",
                          nxrpc=b"rpc=uncertain applied=0")
        with patch("subprocess.run") as run:
            run.return_value.stdout = data
            summary = live["collect"](TARGET,hardware="snapshot")
            run.assert_called_once()
            self.assertEqual(run.call_args.kwargs["stderr"],subprocess.DEVNULL)
            cmd = run.call_args.kwargs["input"].decode("ascii")
            self.assertEqual(cmd.strip(),live["HARDWARE_QUERIES"]["snapshot"])
            self.assertIn('sysctl -n "kern.$key"',cmd)
            for forbidden in (" -w", "sudo", "nxprobe", "_query", "_start", "qbt_power", "sysctl -a"):
                self.assertNotIn(forbidden,cmd)
        self.assertIn("cached_only manual_gen=2 decoded=4/21",summary)
        self.assertIn("[temperature age_ms=915] cached TSENS ok cpu=52.3C",summary)
        self.assertIn("[charge-flags age_ms=2516] SCPQ",summary)
        self.assertIn("[input] usb_input=offline",summary)
        self.assertIn("[sensor-routes] rpc=uncertain",summary)
        slots = {3:"nxtemp",4:"nxfan",5:"nxadsp",6:"nxgame",7:"nxpdc6",8:"nxcharge",
                 9:"nxaudio",11:"nxaccessory",12:"nxdpsw",13:"nxbuses",14:"nxadc",
                 15:"nxsoc",16:"nxbcl",17:"nxusbsupply",18:"nxalarms"}
        self.assertEqual({i:k for _, k, i in live["_CACHE_ROWS"] if i},slots)
        self.assertEqual({k for _, k, i in live["_CACHE_ROWS"] if not i},
                         {"nxbt","nxrpc","nxsensors","nxsample","nxpower","nxusbinput"})

    def test_empty_success_before_first_sample(self):
        stamp = self.stamp(gen=0, temp="na", charge="na")
        empty = {key: b"" for _, key, _ in live["_CACHE_ROWS"]}
        data = self.frame(stamp, stamp, **empty)
        summary = live["hardware_report"](data, "snapshot")
        self.assertEqual(summary, "cached_only manual_gen=0 decoded=0/21\nunavailable=" +
                         ",".join(mode for mode, _, _ in live["_CACHE_ROWS"]))
        empty["nxusbinput"] = b"usb_input=offline gen=0 err=0 window_ms=0"
        summary = live["hardware_report"](self.frame(stamp, stamp, **empty), "snapshot")
        self.assertIn("manual_gen=0 decoded=1/21\n[input] usb_input=offline", summary)
        self.assertNotIn("unrecognized=", summary)
        legacy = live["hardware_report"](self.frame(nxtemp=b"", nxcharge=self.charge), "snapshot")
        self.assertIn("manual_age=unknown decoded=1/21", legacy)
        self.assertIn("unavailable=temperature,", legacy)

    def test_manual_value_presence_must_match_age(self):
        stamp = self.stamp(temp=0, charge="na")
        summary = live["hardware_report"](self.frame(stamp, stamp, nxtemp=self.temp, nxcharge=b""), "snapshot")
        self.assertIn("[temperature age_ms=0]", summary)
        for missing in (None, b""):
            with self.assertRaisesRegex(ValueError, "Manual cache changed.*Raw output withheld"):
                live["hardware_report"](self.frame(stamp, stamp, nxtemp=missing), "snapshot")
        idle = self.stamp(gen=0, temp="na", charge="na")
        with self.assertRaisesRegex(ValueError, "Manual cache changed.*Raw output withheld"):
            live["hardware_report"](self.frame(idle, idle, nxtemp=b"private"), "snapshot")
        with self.assertRaisesRegex(ValueError, "Invalid manual cache times.*Raw output withheld"):
            live["hardware_report"](self.frame(b"", b""), "snapshot")

    def test_legacy_and_unrecognized(self):
        summary = live["hardware_report"](self.frame(nxtemp=self.temp, nxgame=b"private",
                                  nxfan=b"\x1b[0Jprivate",nxcharge=self.charge),"snapshot")
        self.assertIn("manual_age=unknown decoded=2/21",summary)
        self.assertIn("unrecognized=fan,game",summary)
        self.assertNotIn("private",summary)
        self.assertNotIn("age_ms=",summary)
        self.assertNotIn("\x1b",summary)

    def test_changed_or_malformed_snapshot(self):
        ok = self.stamp()
        valid = self.frame(ok,ok,nxtemp=self.temp,nxcharge=self.charge)
        malformed = [b"private\n"+valid, valid+b"private\n", valid[:-1],
                     valid.replace(b"nxbt|na|",b"nxbt|na|private"),
                     valid.replace(b"nxadc|na|",b"nxadc|ok|hidden|private"),
                     valid.replace(b"nxadc|na|",b"nxrpc|na|"),valid.replace(b"nxadc|na|",b"nxadc|ok|private"),
                     self.frame(ok,ok,nxtemp=b"A"*512,nxcharge=self.charge),b"0"*16385]
        for bad in (None,ok+b"/na", self.stamp(gen=3), self.stamp(temp=899),
                    self.stamp(charge=2502),self.stamp(index=9),self.stamp(index=0),
                    self.stamp(charge="na"),self.stamp(gen=2**64),self.stamp(gen=0),
                    self.stamp(temp=18446744073710),self.stamp(temp="00")):
            malformed.append(self.frame(ok,bad,nxtemp=self.temp,nxcharge=self.charge))
        for data in malformed:
            with self.assertRaisesRegex(ValueError,"Raw output withheld"):
                live["hardware_report"](data,"snapshot")

    @unittest.skipUnless(SHELL,"requires sh")
    def test_exact_shell_allowlist(self):
        command = live["HARDWARE_QUERIES"]["snapshot"].removeprefix("/bin/sh -c '").removesuffix("'")
        fake = """sysctl() {
    [ "$#" -eq 2 ] && [ "$1" = -n ] || exit 10
    if [ "$2" = kern.nxcharge ]; then printf '%s\\n' '""" + self.charge.decode() + """'; return 0; fi
    echo 'discard failed result'; return 1
}
"""
        process = subprocess.run([SHELL],input=(fake+command.replace("/usr/sbin/sysctl","sysctl")).encode(),
                                 capture_output=True,timeout=10,check=True)
        self.assertEqual(process.stdout,self.frame(nxcharge=self.charge))


class NativeUsbInput(unittest.TestCase):
    first = (b"native=running gen=9 phase=9 err=0 port=1 claims=3 devices=3 active=3 pipes=8 "
             b"pending=2 requests=40 completed=38 aborted=0 denied=0 route_err=0 route=00000000 speed=0 "
             b"unsupported=0 setup=0000 ports=6 addressed=2 isolated=0 selected=2 input=2 lost=0 "
             b"controls=28 bitmap=2 blocked=0 stale=0 keys=10 mouse=23")
    watch = (b"watch=live root=9 input=4 mode=4 port=11 pair=6 rounds=2 stop=0 reason=0 "
             b"inputs=2 kbd_reports=10 mouse_reports=23")
    last = first.replace(b"keys=10 mouse=23", b"keys=11 mouse=45").replace(
        b"requests=40 completed=38", b"requests=63 completed=61")
    end = watch.replace(b"port=11 pair=6 rounds=2", b"port=12 pair=7 rounds=3").replace(
        b"kbd_reports=10 mouse_reports=23", b"kbd_reports=11 mouse_reports=45")

    def sample(self, a=None, b=None, w=None, z=None, counts=b"1 1 3 4 2"):
        return b"\n".join((a or self.first, w or self.watch, counts, b or self.last, z or self.end, b""))

    def report(self, data):
        return live["hardware_report"](data, "usb-hid")

    def test_stable_and_quiet(self):
        text = self.report(self.sample())
        self.assertIn("result=hid-bound", text)
        self.assertIn("keyboard_delta=1 mouse_delta=22", text)
        self.assertNotIn("route=", text)
        self.assertNotIn("setup=", text)
        for mode in (1, 3, 4, 7):
            sample = self.sample(b=self.first,z=self.watch).replace(b"mode=4", b"mode=%d" % mode)
            self.assertIn("keyboard_delta=0 mouse_delta=0", self.report(sample))

    def test_no_false_input(self):
        for sample in (
            self.sample(counts=b"1 1 2 4 2"), self.sample(counts=b"1 1 3 4 0"),
            self.sample(counts=b"0 0 0 0 0"), self.sample(counts=b"2 2 3 4 2"),
            self.sample().replace(b"port=1 claims=",b"port=0 claims="),
            self.sample(b=self.last.replace(b"active=3",b"active=2")),
            self.sample(b=self.last.replace(b"lost=0",b"lost=1")),
            self.sample(z=self.end.replace(b"watch=live",b"watch=expired")),
            self.sample().replace(b"mode=4",b"mode=8"),
            self.sample().replace(b"root=9",b"root=8").replace(b"port=11",b"port=10").replace(b"port=12",b"port=11"),
            self.sample().replace(b"rounds=2",b"rounds=1").replace(b"port=11 pair=6",b"port=10 pair=5"),
            self.sample().replace(b"stop=0",b"stop=1"),
        ):
            text=self.report(sample)
            self.assertNotIn("hid-bound",text)
            self.assertIn("keyboard_delta=na mouse_delta=na",text)

    def test_closed_or_rejected(self):
        failed = self.last.replace(b"running",b"failed").replace(b"phase=9 err=0",b"phase=3 err=3")
        lost = self.end.replace(b"live",b"lost").replace(b"reason=0",b"reason=11")
        text = self.report(self.sample(b=failed,z=lost))
        self.assertIn("result=usb-family-abi",text)
        self.assertIn("reason=thermal",text)
        self.assertIn("keyboard_delta=na",text)
        closed = self.last.replace(b"running",b"closed").replace(b"phase=9",b"phase=10")
        self.assertIn("result=closed",self.report(self.sample(b=closed,z=self.end.replace(b"live",b"closed"))))
        import re
        idle=re.sub(rb"=[0-9]+(?= |$)",b"=0",self.first.replace(b"running",b"idle"))
        idle=idle.replace(b"route=0 ",b"route=00000000 ").replace(b"setup=0 ",b"setup=0000 ")
        text=self.report(self.sample(a=idle,b=idle,w=b"watch=off",z=b"watch=off",counts=b"0 0 0 0 0"))
        self.assertIn("native=idle",text)
        self.assertIn("watch=off",text)

    def test_reject_incoherent_or_private(self):
        raw=self.sample()
        for bad in (
            b"",raw+b"private",raw.replace(b"keys=10",b"keys=42"),
            raw.replace(b"keys=10",b"keys=-1"),raw.replace(b"keys=10",b"mouse=10"),
            raw.replace(b"=0 ",b"=01 "),raw.replace(b"=running",b"=private"),
            raw.replace(b"gen=9",b"gen=8",1),raw.replace(b"pair=7",b"pair=6"),
            raw.replace(b"claims=3",b"claims=1"),raw.replace(b"err=0",b"err=2"),
            raw.replace(b"phase=9",b"phase=11"),raw.replace(b"input=2",b"input=9"),
            raw.replace(b"requests=40",b"requests=38"),raw.replace(b"mouse=45",b"mouse=4294967296"),
            raw.replace(b"route=00000000",b"route=secret"),raw.replace(b"setup=0000",b"setup=fffff"),
            raw.replace(b"1 1 3 4 2",b"\x1b[00m"),raw.replace(b"1 1 3 4 2",b"1 1 3 4 2 1"),
            raw.replace(b"reason=0",b"reason=13"),raw.replace(b"watch=live",b"watch=armed"),
        ):
            with self.assertRaisesRegex(ValueError, r"^Inconsistent USB HID counters\. Raw output withheld\.$"):
                self.report(bad)

    @unittest.skipUnless(SHELL, "needs POSIX shell")
    def test_local_mock_registry(self):
        query=live["HARDWARE_QUERIES"]["usb-hid"]
        self.assertNotIn("sysctl -w",query)
        self.assertNotIn("sudo",query)
        self.assertNotIn("nxprobe",query)
        self.assertIn("-r -n nx729j-physical-usb2",query)
        body=query.removeprefix("/bin/sh -c '").removesuffix("'")
        lines=["sysctl() {", ' [ "$*" = "-n kern.nxnative kern.nxhid_watch" ] || exit 3',
               " printf '%s\\n' '"+self.first.decode()+"' '"+self.watch.decode()+"'", "}",
               "sleep() { :; }", "ioreg() {", "cat <<'TREE'"]
        tree=["  +-o private <class "+name+", id 0x111, active>" for name in
              ["NxNativeController","NxNativePort"]+["IOUSBHostDevice"]*3+["IOUSBHostInterface"]*4+
              ["IOUSBHostHIDDevice","AppleUSBHostHIDDevice","IOHIDSystem"]]
        cmd="\n".join(lines+tree+["TREE","}",body])
        p=subprocess.run([SHELL],input=cmd.encode(),capture_output=True,check=True,timeout=10)
        self.assertEqual(p.stdout,self.sample(b=self.first,z=self.watch))
        self.assertNotIn(b"private",p.stdout)
        self.assertIn("hid-bound",self.report(p.stdout))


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


class WifiLinkProbe(unittest.TestCase):
    raw = (b"30742 6 wifi: 12 MSIs so far, vectors seen 000000a4\n"
           b"30742 6 wifi: DMA used 30295168 peak 30295296 total 100663296 failures 0\n"
           b"30742 6 wifi: link freq 5180 rssi -61 tx 866.7 Mbps flags 1a mcs 9 nss 2 bw-code 3 gi 0\n"
           b"30742 6 wifi: worker rounds 553 active-permille 17 max-step-us 70 yields 8\n"
           b"30743 6 wifi: worker cpu-ms 23 step-ms 21 frames 17 interrupts 11\n")
    wire = (b"1 30742 12 000000a4\n"
            b"2 30742 30295168 30295296 100663296 0\n"
            b"3 30742 5180 -61 866.7 1a 9 2 3 0\n"
            b"4 30742 553 17 70 8\n"
            b"5 30743 23 21 17 11\n")
    report = ("ms=30742 msis=12 vectors=000000a4\n"
              "ms=30742 dma_used=30295168 dma_peak=30295296 dma_total=100663296 dma_failures=0\n"
              "ms=30742 freq_mhz=5180 rssi_dbm=-61 tx_mbps=866.7 flags=1a mcs=9 nss=2 bw_code=3 gi=0\n"
              "ms=30742 rounds=553 active_permille=17 max_step_us=70 yields=8\n"
              "ms=30743 cpu_ms=23 step_ms=21 frames=17 interrupts=11")

    @unittest.skipUnless(SHELL, "POSIX shell needed for command fixture")
    def test_phone_filter_keeps_two_intervals_and_no_identifiers(self):
        # Replace sysctl with stdin. Exercise the exact awk command locally.
        query = live["WIFI_LINK_QUERY"].replace("/usr/sbin/sysctl -n kern.unixnu_wifi_log", "cat")
        other = (b"30742 6 wifi: connecting to ab:cd:ef:00:12:34\n"
                 b"30742 6 wifi: control owner 52345 opens 1 closes 0 last 8 status 0\n"
                 b"30742 6 wifi: link freq 5180 ssid=private\n"
                 b"30742 6 wifi: worker cpu-ms 22 step-ms 31 frames 0 interrupts 0 private\n")
        # Both newer intervals lack some rows. A time gap alone must start
        # a new one even if the next row's kind is numerically higher.
        partial = self.raw.splitlines(keepends=True)
        for data, expected in (
                (self.raw, self.wire),
                (self.raw.replace(b"3074", b"74") + other + self.raw + other + self.raw.replace(b"3074", b"6074"),
                 self.wire + self.wire.replace(b"3074", b"6074")),
                (self.raw.replace(b"3074", b"74") + partial[0] + other + partial[-1].replace(b"3074", b"6074"),
                 b"1 30742 12 000000a4\n5 60743 23 21 17 11\n")):
            result = subprocess.check_output([SHELL, "-c", query], input=data)
            self.assertEqual(result, expected)
            self.assertTrue(live["wifi_link_report"](result))
        result = subprocess.run([SHELL, "-c", query], input=other, stdout=subprocess.PIPE)
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(result.stdout, b"")

    def test_only_numeric_values_two_intervals_and_no_extra_output(self):
        decode = live["wifi_link_report"]
        for wire in (self.wire, self.wire.rstrip(b"\n")):
            self.assertEqual(decode(wire), self.report)
        invalid = [b"", b"\xff", b"private\n" + self.wire, self.wire + b"\n",
                   self.wire + b"private", self.wire * 3, b"0 7 2\n", b"1 1 1 00000004 7\n"]
        invalid.extend(self.wire.replace(old, new) for old, new in (
            (b"30742", b"4294967296"), (b"000000a4", b"000000aZ"), (b"-61", b"-129"),
            (b"866.7", b"866.77"), (b"866.7", b"429496729.6"), (b"1a ", b"aa:bb:cc "),
            (b"9 2 3 0", b"9 256 3 0"), (b"553 17", b"553 1001"), (b" 11\n", b" -1\n"),
            (b" 553 ", b" 18446744073709551616 "), (b" 70 ", b" 70\t")))
        for reply in invalid:
            with self.subTest(reply=reply), self.assertRaisesRegex(ValueError, "Raw output withheld"):
                decode(reply)

    def test_key_and_pinned_sessions_use_same_fixed_filter(self):
        query = live["WIFI_LINK_QUERY"]
        with patch("subprocess.run") as run, patch("sys.stdout", io.StringIO()) as out:
            run.return_value.stdout = self.wire
            live["main"](["--ssh", "redmagic", "--wifi-link"])
            self.assertEqual(run.call_args.kwargs["input"], (query + "\n").encode("ascii"))
            self.assertIn("BatchMode=yes", run.call_args.args[0])
            self.assertIn("ConnectTimeout=30", run.call_args.args[0])
            self.assertEqual(run.call_args.kwargs["timeout"], 90)
            self.assertEqual(out.getvalue(), self.report + "\n")
        with patch("subprocess.run") as run, patch("sys.stdout", io.StringIO()) as out:
            run.side_effect = [subprocess.CompletedProcess([], 0, x) for x in (ROW, KEYGEN, self.wire)]
            self.assertEqual(live["main"](["--connect", TARGET, "--fingerprint", PRINT, "--wifi-link"]), 0)
            cmd = run.call_args.args[0]
            self.assertEqual(cmd[-3:], ["-n", TARGET, query])
            self.assertIn("-T", cmd)
            self.assertIn("StrictHostKeyChecking=yes", cmd)
            self.assertEqual(run.call_args.kwargs["timeout"], 120)
            self.assertEqual(out.getvalue(), self.report + "\n")

    def test_unexpected_reply_prints_nothing(self):
        for options, prefix in ((["--ssh", "alias"], []), (["--connect", TARGET, "--fingerprint", PRINT], [ROW, KEYGEN])):
            with patch("subprocess.run") as run, patch("sys.stdout", io.StringIO()) as out:
                run.side_effect = [subprocess.CompletedProcess([], 0, x) for x in (*prefix, self.wire + b"private")]
                with self.assertRaises(SystemExit) as err:
                    live["main"]([*options, "--wifi-link"])
                self.assertNotIn("private", str(err.exception))
                self.assertEqual(run.call_args.kwargs["stderr"], subprocess.DEVNULL)
                self.assertEqual(out.getvalue(), "")

    def test_report_modes_are_mutually_exclusive(self):
        with patch("subprocess.run") as run, patch("sys.stderr", io.StringIO()):
            with self.assertRaises(SystemExit):
                live["main"](["--ssh", "alias", "--wifi", "--wifi-link"])
            with self.assertRaises(ValueError):
                live["collect"]("alias", wifi=True, wifi_link=True)
            for flags in ({"wifi": True}, {"board_report": True}):
                with self.assertRaises(ValueError):
                    live["connect"](TARGET, PRINT, wifi_link=True, **flags)
            run.assert_not_called()


class WifiTrafficProbe(unittest.TestCase):
    raw = (b"10001 6 wifi-net: input stalls 1, kicks 2, cleared after a kick 1, longest 3 s\n"
           b"10001 6 wifi-net: rx no buffer 4, chained 5, longest frame 1514; tx refused 6\n"
           b"10001 6 wifi-net: tcp segments in order 551, ahead of a gap 7, late 8\n"
           b"10001 6 wifi-net: tcp gaps closed after <2ms 1 <10ms 2 <50ms 0 <150ms 3 more 1\n"
           b"10002 6 wifi-net: tx src 42 0 0 1 0 fw 1 0 0 0 0 0 0 tqm 32 0 0 0 2 0 0 0 0 0 3 4 5 6 7\n"
           b"30500 6 wifi: rx reo 512 2 34 11 err 7 push 1 2 3 4 dma4=1 reo0=5\n"
           b"30500 6 wifi: rx rings refill free 64; waiting 0 1 2 3; queued 0, dropped 9\n"
           b"30742 6 wifi: worker rounds 553 active-permille 17 max-step-us 70 yields 8\n"
           b"30743 6 wifi: worker cpu-ms 23 step-ms 21 frames 17 interrupts 11\n")
    wire = (b"stalls 10001 1 2 1 3\n"
            b"buffers 10001 4 5 1514 6\n"
            b"tcp 10001 551 7 8\n"
            b"gaps 10001 1 2 0 3 1\n"
            b"tqm 10002 32 2 3 4 5 6 7\n"
            b"reo 30500 512 2 34 11 7\n"
            b"drops 30500 9\n"
            b"worker 30742 553 17 70 8\n"
            b"irq 30743 23 21 17 11\n")
    report = ("ms=10001 input_stalls=1 kicks=2 cleared_after_kick=1 longest_stall_s=3\n"
              "ms=10001 rx_no_buffer=4 rx_chained=5 rx_longest_bytes=1514 tx_refused=6\n"
              "ms=10001 tcp_in_order=551 tcp_ahead=7 tcp_late=8\n"
              "ms=10001 gap_lt2ms=1 gap_2_10ms=2 gap_10_50ms=0 gap_50_150ms=3 gap_ge150ms=1\n"
              "ms=10002 tqm_acked=32 tqm_aged=2 tqm_drop_threshold=3 tqm_drop_no_desc=4 "
              "tqm_drop_invalid=5 tqm_drop_multicast=6 tqm_drop_vdev=7\n"
              "ms=30500 reo_rx0=512 reo_rx1=2 reo_rx2=34 reo_rx3=11 rx_err_ring=7\n"
              "ms=30500 rx_boundary_dropped=9\n"
              "ms=30742 rounds=553 active_permille=17 max_step_us=70 yields=8\n"
              "ms=30743 cpu_ms=23 step_ms=21 frames=17 interrupts=11")

    @unittest.skipUnless(SHELL, "POSIX shell needed for command fixture")
    def test_cached_beacon_timing_excludes_identity(self):
        query = live["WIFI_TRAFFIC_QUERY"].replace("/usr/sbin/sysctl -n kern.unixnu_wifi_log", "cat")
        data = (b"234 6 wifi: cached beacon-tu 100 dtim 0\n"
                b"235 6 wifi: cached beacon-tu 100 dtim 1 private\n"
                b"236 6 wifi: cached beacon-tu 100 dtim 3\n")
        result = subprocess.check_output([SHELL, "-c", query], input=data)
        self.assertEqual(live["wifi_traffic_report"](result),
                         "ms=234 beacon_tu=100 dtim_period=0\nms=236 beacon_tu=100 dtim_period=3")

    @unittest.skipUnless(SHELL, "POSIX shell needed for command fixture")
    def test_filter_releases_only_complete_counters_in_ring_order(self):
        query = live["WIFI_TRAFFIC_QUERY"].replace("/usr/sbin/sysctl -n kern.unixnu_wifi_log", "cat")
        tx = self.raw.splitlines()[4]
        # A 100-byte body ending partway into the final decimal counter
        # still matches the grammar. The total line can also hit 111 bytes.
        clipped = b"wifi-net: tx src 123456789 0 0 1 0 fw 1 0 0 0 0 0 0 tqm 32 0 0 0 2 0 0 0 0 0 3 4 5 6 "
        clipped = clipped.replace(b"tqm 32", b"tqm 12345678")
        other = (b"10001 6 wifi-net: en0 address 192.0.2.1, packets in 2 out 5; frames to the stack 2, refused 0 (last 0)\n"
                 b"10001 6 wifi: link ssid private 00:11:22:33:44:55\n"
                 b"10001 6 wifi: control owner 9452 opens 1 closes 0 last 8 status 0\n"
                 b"10001 6 wifi-net: input stalls 1, kicks 2, cleared after a kick 1, longest 3 s private\n"
                 b"10001 6 wifi: rx rings queued 0, dropped 4 private\n"
                 + tx[:-2] + b"\n" + tx.replace(b"42 0 0 1 0 fw", b"42 0 0 1 fw") + b"\n"
                 + b"12345 6 " + clipped.ljust(100, b"9") + b"\n"
                 + b"1234567890 6 " + clipped.ljust(98, b"9") + b"\n")
        self.assertEqual(subprocess.check_output([SHELL, "-c", query], input=other + self.raw + other), self.wire)
        result = subprocess.run([SHELL, "-c", query], input=other, stdout=subprocess.PIPE)
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(result.stdout, b"")

    @unittest.skipUnless(SHELL, "POSIX shell needed for command fixture")
    def test_suppressed_samples_are_neither_duplicated_nor_filled_with_zero(self):
        query = live["WIFI_TRAFFIC_QUERY"].replace("/usr/sbin/sysctl -n kern.unixnu_wifi_log", "cat")
        raw = self.raw.splitlines(keepends=True)
        data = (raw[0] + raw[1] + raw[0].replace(b"10001", b"20003") + raw[-1]
                + b"31000 6 wifi: rx rings queued 0, dropped 1\n"
                + raw[0].replace(b"10001", b"43003") + b"60000 6 wifi: rx rings dropped 2\n")
        result = subprocess.check_output([SHELL, "-c", query], input=data)
        self.assertEqual(result, b"buffers 10001 4 5 1514 6\nstalls 20003 1 2 1 3\nirq 30743 23 21 17 11\n"
                                 b"drops 31000 1\nstalls 43003 1 2 1 3\ndrops 60000 2\n")
        self.assertNotIn("tcp", live["wifi_traffic_report"](result))

    def test_numeric_only_with_independent_sample_limits(self):
        decode = live["wifi_traffic_report"]
        self.assertEqual(decode(self.wire), self.report)
        self.assertEqual(decode(self.wire.rstrip()), self.report)
        self.assertEqual(decode(b"drops 0 0\n"), "ms=0 rx_boundary_dropped=0")
        self.assertEqual(decode(b"drops 4294967295 1\ndrops 1 2"), "ms=4294967295 rx_boundary_dropped=1\nms=1 rx_boundary_dropped=2")
        for bad in (b"beacon 0 0 1", b"beacon 0 65536 0", b"beacon 0 100 256",
                    b"", b"\xff", self.wire + b"\n", self.wire + b"private", b"stalls 2 3 4 5 6 7",
                    b"drops 1 2\n" * 3, b"drops 0 4294967296", b"irq 0 18446744073709551616 1 1 1",
                    b"worker 0 1 1001 0 0", b"drops 3 -2", b"tcp 1 2 3 4\t", b"tqm 2 1 2 3 4 5 6"):
            with self.subTest(bad=bad), self.assertRaisesRegex(ValueError, "Raw output withheld"):
                decode(bad)

    def test_fixed_read_only_ssh_query_and_fail_closed_output(self):
        query = live["WIFI_TRAFFIC_QUERY"]
        for options, prefix in ((["--ssh", "alias"], []), (["--connect", TARGET, "--fingerprint", PRINT], [ROW, KEYGEN])):
            for bad in (False, True):
                data = self.wire + (b"private" if bad else b"")
                with patch("subprocess.run") as run, patch("sys.stdout", io.StringIO()) as out:
                    run.side_effect = [subprocess.CompletedProcess([], 0, x) for x in (*prefix, data)]
                    if bad:
                        with self.assertRaises(SystemExit) as err:
                            live["main"]([*options, "--wifi-traffic"])
                        self.assertNotIn("private", str(err.exception))
                        self.assertEqual(out.getvalue(), "")
                    else:
                        live["main"]([*options, "--wifi-traffic"])
                        self.assertEqual(out.getvalue(), self.report + "\n")
                    if prefix:
                        self.assertEqual(run.call_args.args[0][-3:], ["-n", TARGET, query])
                    else:
                        self.assertEqual(run.call_args.kwargs["input"], (query + "\n").encode("ascii"))
                    self.assertEqual(run.call_args.kwargs["stderr"], subprocess.DEVNULL)
        with patch("subprocess.run") as run, patch("sys.stderr", io.StringIO()):
            with self.assertRaises(SystemExit):
                live["main"](["--wifi-link", "--wifi-traffic"])
            with self.assertRaises(ValueError):
                live["collect"]("alias", wifi_traffic=True, wifi=True)
            with self.assertRaises(ValueError):
                live["connect"](TARGET, PRINT, wifi_traffic=True, battery="service")
            run.assert_not_called()


class InteractiveLan(unittest.TestCase):
    def test_overlay_still_requires_a_single_pinned_peer(self):
        for ip in ("100.64.0.1", "100.98.7.6", "100.127.255.254"):
            target = "local_test@" + ip
            row = ip.encode() + b" " + KEY + b"\n"
            with self.subTest(ip=ip), patch("subprocess.run") as run, patch("sys.stdout", io.StringIO()):
                run.side_effect = [subprocess.CompletedProcess([], 0, x) for x in (row, KEYGEN, WIFI)]
                self.assertEqual(live["connect"](target, PRINT, wifi=True), 0)
                self.assertEqual(run.call_args_list[0].args[0][-1], ip)
                args = run.call_args.args[0]
                self.assertIn("StrictHostKeyChecking=yes", args)
                self.assertEqual(args[-2:], [target, "/usr/sbin/sysctl -n kern.wcn"])
            with patch("subprocess.run") as run, self.assertRaises(ValueError):
                run.return_value.stdout = ROW
                live["connect"](target, PRINT)
            self.assertEqual(run.call_count, 1)
            with patch("subprocess.run") as run, self.assertRaisesRegex(ValueError, "mismatch"):
                run.side_effect = [subprocess.CompletedProcess([], 0, x)
                                   for x in (row, KEYGEN.replace(b"x", b"y"))]
                live["connect"](target, PRINT)
            self.assertEqual(run.call_count, 2)
        with patch("subprocess.run") as run:
            for ip in ("100.63.255.255", "100.128.0.0", "100.64.0.0/10", "100.64.0.2:22"):
                with self.subTest(ip=ip), self.assertRaises(ValueError):
                    live["connect"]("local_test@" + ip, PRINT)
            run.assert_not_called()

    def test_keyscan_comment_and_windows_retry_still_pin_the_host(self):
        banner = f"# {ADDRESS}:22 SSH-2.0-OpenSSH_10.5\n".encode()
        negotiation = subprocess.CalledProcessError(
            1, ["ssh-keyscan"], stderr=b"choose_kex: unsupported KEX method example")
        with patch("sys.platform", "win32"), patch.object(Path, "is_file", return_value=True), \
                patch("subprocess.run") as run:
            run.side_effect = [negotiation, subprocess.CompletedProcess([], 0, banner + ROW),
                               subprocess.CompletedProcess([], 0, KEYGEN)]
            self.assertEqual(live["verified_host_line"](TARGET, PRINT), ROW)
            self.assertEqual(run.call_args_list[1].args[0][0], str(live["_GIT_KEYSCAN"]))
            self.assertEqual(run.call_args_list[2].kwargs["input"], KEY + b" nx729j\n")
        for bad in (banner + banner, banner.replace(b":22", b":2222"), b"# ignored\n"):
            with patch("subprocess.run") as run, self.assertRaises(ValueError):
                run.return_value.stdout = bad + ROW
                live["verified_host_line"](TARGET, PRINT)
            self.assertEqual(run.call_count, 1)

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
                    self.assertEqual(args[1:], ["-4", "-T", "30", "-t", "ed25519", ADDRESS])
                    self.assertEqual(kwargs["timeout"], 35)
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
                             "ForwardAgent=no", "ForwardX11=no", "ClearAllForwardings=yes", "ConnectTimeout=30", "-t"):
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
                self.assertEqual(kwargs["timeout"], 10)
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
                         "UpdateHostKeys=no", "ClearAllForwardings=yes", "HostKeyAlgorithms=ssh-ed25519",
                         "ConnectTimeout=10"):
                self.assertIn(flag, args)
            files.append(Path(kwargs["cwd"]) / "known_hosts")
            self.assertEqual(files[-1].read_bytes(), self.row)
            return subprocess.CompletedProcess(args, 0)

        with patch("subprocess.run", side_effect=simulate):
            self.assertEqual(live["main"](self.cli), 0)
        self.assertEqual(calls, ["ssh-keyscan", "ssh-keygen", "ssh"])
        self.assertFalse(files[0].parent.exists())


class HardwareReports(unittest.TestCase):
    irq = b"ADSP rsc=60 ipcc=30 wdog=20 conflict=0 unknown=0 pdc6=unchecked "
    drv2 = b"drv2=2 issues=0 irq=1/0 wait=0/0/0 commands=3 xo=unknown applied=0"

    game_up = b"GAME st=ok pos=up gpio17=0 gpio85=1 cfg17=1c3 cfg85=000"

    def test_adsp_cache_only_over_ssh(self):
        self.check_cache("adsp", "/usr/sbin/sysctl -n kern.nxadsp", self.irq + self.drv2)

    def test_adsp_load_cache_only_over_ssh(self):
        polled = (b"load v=2 mode=2 receipt=0 phase=5 why=0 line=261 flags=63 masked=61"
                  b" reads=2 wrote=0 base=3 posted=1 irq=3 aop=3 empty=0 gate=pass post=63 delta=0")
        for good in (b"load v=2 mode=0 receipt=none", polled,
                     polled.replace(b"mode=2", b"mode=1").replace(b"base=3", b"base=2"),
                     polled.replace(b"2 wrote=0", b"3 wrote=1").replace(b"masked=61", b"masked=65"),
                     polled.replace(b"gate=pass post=63 delta=0", b"gate=stop post=63 delta=5"),
                     polled.replace(b"gate=pass post=63", b"gate=stop post=67"),
                     polled.replace(b"receipt=0", b"receipt=-18").replace(b"posted=1", b"posted=0")
                           .replace(b"gate=pass", b"gate=stop")):
            self.check_cache("adsp-load", "/usr/sbin/sysctl -n kern.nxload", good)
        for bad in (polled + b" private", polled + b"\n" + polled,
                    *(polled.replace(a, b) for a, b in (
                        (b"mode=2", b"mode=1"), (b"masked=61", b"masked=65"), (b"posted=1", b"posted=0"),
                        (b"reads=2", b"reads=1"), (b"wrote=0", b"wrote=1"), (b"flags=63", b"flags=67"),
                        (b"empty=0", b"empty=1"), (b"base=3", b"base=4"), (b"irq=3", b"irq=4"),
                        (b"delta=0", b"delta=8"), (b"delta=0", b"delta=5"),
                        (b"post=63", b"post=67"), (b"receipt=0", b"receipt=-5"),
                        (b"base=3", b"base=4294967296"), (b"line=261", b"line=518")))):
            with self.assertRaisesRegex(ValueError, "Unexpected ADSP load"):
                live["hardware_report"](bad, "adsp-load")

    def test_ipcc_standalone_cache_only(self):
        self.assertNotIn("nxipcc_claim", live["HARDWARE_QUERIES"]["snapshot"])
        for state, name in enumerate(("idle", "claiming", "reserved_masked", "quarantined")):
            self.check_cache("ipcc", "/usr/sbin/sysctl -n kern.nxipcc_claim", str(state).encode(),
                             f"ipcc_claim={state} state={name}")
        for bad in (b"", b"4", b"-1", b"01", b" 2", b"2 ", b"2\r\n", b"2\n\n", b"2\nprivate",
                    b"1\x00", b"3\xff", b"ipcc_claim=2", b"0" * 512):
            with self.subTest(data=bad), self.assertRaisesRegex(ValueError, "Raw output withheld"):
                live["hardware_report"](bad, "ipcc")

    def test_adsp_reserved_ipcc_requires_exact_owner_and_quiet_peers(self):
        irq = self.irq.replace(b"ipcc=30", b"ipcc=61").replace(b"conflict=0", b"conflict=2")
        # Another kernel client may own that IRQ. The unmarked legacy
        # conflict report has no ACK claim and must stay visible.
        self.check_cache("adsp", "/usr/sbin/sysctl -n kern.nxadsp", irq + self.drv2)
        for mode in (b"explicit", b"read", b"na"):
            ack = b" ipcc_ack=" + mode
            row = irq + self.drv2.replace(b" applied", ack + b" ipcc_held=1 applied")
            self.check_cache("adsp", "/usr/sbin/sysctl -n kern.nxadsp", row)
            for peer in (b"20", b"30", b"60", b"70"):
                quiet = row.replace(b"rsc=60", b"rsc=" + peer).replace(b"wdog=20", b"wdog=" + peer)
                self.assertEqual(live["hardware_report"](quiet, "adsp"), quiet.decode())
            bad = [row.replace(ack, b""), row.replace(b" ipcc_held=1", b""),
                   row.replace(b"ipcc_held=1", b"ipcc_held=0"),
                   row.replace(b"ipcc_held=1", b"ipcc_held=1 ipcc_held=1"),
                   row.replace(b"ipcc=61", b"ipcc=60").replace(b"conflict=2", b"conflict=0"),
                   row.replace(b"rsc=60", b"rsc=61").replace(b"conflict=2", b"conflict=3"),
                   row.replace(b"wdog=20", b"wdog=24").replace(b"conflict=2", b"conflict=6"),
                   row.replace(b"rsc=60", b"rsc=40").replace(b"unknown=0", b"unknown=1"),
                   row.replace(b"wdog=20", b"wdog=00").replace(b"unknown=0", b"unknown=4")]
            bad.extend(row.replace(b"ipcc=61", b"ipcc=" + f)
                       for f in (b"21", b"62", b"63", b"65", b"69", b"71"))
            for data in bad:
                with self.subTest(data=data), self.assertRaisesRegex(ValueError, "Raw output withheld"):
                    live["hardware_report"](data, "adsp")

    def test_pdc_parent_result_only(self):
        self.assertNotIn("nxpdc_parent", live["HARDWARE_QUERIES"]["snapshot"])
        for i, label in enumerate(("idle", "testing", "spi_all_ones", "spi486_changed", "failed")):
            self.check_cache("pdc-parent", "/usr/sbin/sysctl -n kern.nxpdc_parent", str(i).encode(),
                             f"pdc_parent={i} result={label}")
        for bad in (b"", b"5", b"04", b"-1", b"3\n0", b"blocked", b"1 "):
            with self.assertRaises(ValueError):
                live["hardware_report"](bad, "pdc-parent")

    def test_masked_direct_pin(self):
        self.assertNotIn("nxpdc_pin", live["HARDWARE_QUERIES"]["snapshot"])
        for i, label in enumerate(("idle", "testing", "type_verified_masked", "uncertain")):
            self.check_cache("pdc-pin", "/usr/sbin/sysctl -n kern.nxpdc_pin", str(i).encode(),
                             f"pdc_pin={i} result={label}")
        for data in (b"", b"4", b"02", b"1 2", b"1\n1"):
            with self.assertRaises(ValueError):
                live["hardware_report"](data, "pdc-pin")
        sample = (b"PDC6 masked=1 type_bits=4 enable_bit=0 wdog=71 spis=47 gpios=96 direct=1 "
                  b"spi_ones=7/7 smem=5 change=0 slave=zero veto=0 applied=0")
        # 8efec2c on NX729J, before and after the sole masked type write.
        phone = (b"PDC6 masked=1 type_bits=4 enable_bit=0 wdog=71 spis=47 gpios=96 direct=1 "
                 b"spi_ones=3/7 smem=0 change=0 slave=absent veto=0 applied=0")
        for row in (sample, sample.replace(b"type_bits=4", b"type_bits=6"),
                    phone, phone.replace(b"type_bits=4", b"type_bits=6"),
                    sample.replace(b"change=0", b"change=4").replace(b"veto=0", b"veto=1"),
                    sample.replace(b"spis=47 gpios=96 direct=1", b"spis=255 gpios=255 direct=0")):
            self.check_cache("pdc", "/usr/sbin/sysctl -n kern.nxpdc6", row, row.decode())
        for old, new in ((b"masked=1", b"masked=0"), (b"enable_bit=0", b"enable_bit=1"),
                         (b"wdog=71", b"wdog=75"), (b"spis=47", b"spis=6"),
                         (b"gpios=96", b"gpios=256"), (b"ones=7", b"ones=0"),
                         (b"change=0", b"change=-1"), (b"change=0", b"change=4"),
                         (b"change=0", b"change=2 veto=1"), (b"zero", b"busy"),
                         (b"applied=0", b"applied=1")):
            with self.assertRaises(ValueError):
                live["hardware_report"](sample.replace(old, new), "pdc")

    def test_masked_spi_trial(self):
        self.assertNotIn("nxpdc_spi", live["HARDWARE_QUERIES"]["snapshot"])
        for i, label in enumerate(("idle", "active", "verified_masked", "uncertain", "refused")):
            self.check_cache("pdc-spi", "/usr/sbin/sysctl -n kern.nxpdc_spi", str(i).encode(),
                             f"pdc_spi={i} result={label}")
        for bad in (b"", b"-1", b"5", b"02", b" 2", b"1\n1", b"2\n\n", b"2 trailing"):
            with self.assertRaises(ValueError):
                live["hardware_report"](bad, "pdc-spi")

    def test_usb_link_sticky_changes_and_independent_usb2(self):
        # Follow the physical cable transitions observed on 2c4d9ee.
        # Even consecutive, matching 5a44 values do not clear those bits.
        def snapshot(word, generation, suffix, role=b"unknown", reverse=False):
            cc, pin, misc = (b"cc2", b"1", b"ab") if reverse else (b"cc1", b"0", b"29")
            data=(b"typec st=2 attached=yes cc="+cc+b" power=sink vbus=present data="+role+
                  b" dp=inactive ucsi=1/"+word+b" model=5147 kind=02ae sink=02 sm=19 misc="+misc+
                  b" src=00 in11="+pin+b" cc_match=1 ucsi_gen="+generation+b" "+suffix)
            def book(age, elapsed):
                cache=b"cache=1 gen=9 age_ms=na/"+age+b"/na"*16
                row=(b"ucsi=ready gen="+generation+b" version=0110 status="+word+
                     b" age_ms="+elapsed+b" window_ms=0")
                return [b"2",b"3",b"3",b"3",cache,row]
            return b"\n".join(book(b"101",b"1310")+[data,b"AppleUSBXHCI 0",b"IOUSBHostController 0",
                b"IOUSBHostDevice 0",b"IOUSBHostInterface 0"]+book(b"424",b"1633"))

        report=lambda data:live["hardware_report"](data,"usb-link")
        blocked=b"path=blocked gate=pending usb2=0 usb3=0"
        for g in (b"1", b"2", b"3"):
            pc=g==b"1"
            row=snapshot(b"202b5a44" if pc else b"402b5a44",g,blocked,reverse=pc)
            out=report(row)
            peer="dfp" if pc else "ufp"
            self.assertIn(f"reported_partner={peer} changes=5a44 routing=blocked",out)
            self.assertIn("matched_data_role=unknown",out)
            self.assertNotIn("path_candidate=",out)
            for field,other in ((b"cc_match=1",b"cc_match=0"),(b"sm=19",b"sm=00"),
                                (b"ucsi_gen="+g,b"ucsi_gen=7"),(b"5a44",b"da44"),
                                (b"5a44",b"5ac4"),(b"2b5a44",b"6b5a44"),
                                (b"src=00",b"src=00 spmi=00000000 apid=4"),
                                (b"age_ms=na/424",b"age_ms=na/1001"),
                                (b"window_ms=0",b"window_ms=0 diagnostic=1")):
                self.assertNotIn("reported_partner=",report(row.replace(field,other)))
        hs=b"path=pd-host gate=usb2-only usb2=1 usb3=0"
        hub=snapshot(b"402b0000",b"4",hs,b"host")
        pc=snapshot(b"202b0000",b"5",hs.replace(b"pd-host",b"device"),b"device",True)
        source=(hub.replace(b"402b0000",b"40390000").replace(b"power=sink",b"power=source")
                .replace(b"misc=29",b"misc=69").replace(b"sink=02",b"sink=00")
                .replace(b"src=00",b"src=08").replace(b"pd-host",b"source-host"))
        for data,kind in ((hub,"pd-host"),(pc,"device"),(source,"source-host")):
            self.assertIn(f"path_candidate={kind} usb2=1 usb3=0",report(data))
            self.assertIn("path_candidate=unverified",report(data.replace(b"cc_match=1",b"cc_match=0")))
            self.assertIn("path_candidate=unverified",report(data.replace(b"src=",b"untrusted=1 src=")))
        for old,new in ((b"usb3=0",b"usb3=1"),(b"usb2=1",b"usb2=0"),(b"pd-host",b"device"),
                        (b"dp=inactive",b"dp=active"),(b" dp=inactive",b""),
                        (b"402b0000",b"402b0002"),(b"402b0000",b"406b0000")):
            with self.assertRaises(ValueError):
                report(hub.replace(old,new))

    def test_usb_link_read_only_bookends(self):
        query=live["HARDWARE_QUERIES"]["usb-link"]
        self.assertNotIn("nxprobe",query)
        self.assertNotIn("sysctl -w",query)
        self.assertNotIn("sudo",query)
        self.assertEqual(query.splitlines().count("snapshot"),2)
        def stamp(ms,gen=1):
            fields=[b"na"]*18
            fields[1]=str(ms).encode() if ms is not None else b"na"
            return b"cache=1 gen=%d age_ms="%gen + b"/".join(fields)
        flags=[b"2",b"3",b"3",b"3"]
        port=(b"typec st=2 attached=yes cc=cc2 power=sink vbus=present data=host dp=inactive "
              b"ucsi=1/402b0000 model=5147 kind=02ae sink=02 sm=39 misc=ab peer=rp-3 src=00 "
              b"in11=1 cc_match=1 ucsi_gen=6")
        ready=b"ucsi=ready gen=6 version=0110 status=402b0000 age_ms=250 window_ms=2100"
        reply=ready.replace(b"250",b"380")
        nodes=[b"AppleUSBXHCI 0",b"IOUSBHostController 0",b"IOUSBHostDevice 0",b"IOUSBHostInterface 0"]
        lines=flags+[stamp(5),ready,port]+nodes+flags+[stamp(135),reply]
        one=b"\n".join(lines)
        expected=("stages pdc=2 adsp=3 glink=3 ucsi=3\nconnector=ready gen=6 diagnostic=0\n"
                  "typec_cache_ms=135 st=2 cached_cc=cc2 cached_power=sink cached_vbus=present\n"
                  "matched_data_role=host\nregistered xhci=0 controllers=0 devices=0 interfaces=0")
        self.check_cache("usb-link",query,one,expected)
        report=lambda x:live["hardware_report"](x,"usb-link")
        path=b" path=pd-host gate=ok usb2=1 usb3=1"
        self.assertIn("path_candidate=pd-host usb2=1 usb3=1",report(one.replace(port,port+path)))
        dp=one.replace(port,port+path[:-1]+b"0").replace(b"402b0000",b"406b0000")
        suffix=b" dp_sig=high dp_pin=c dp_dpair=independent dp_ss=occupied"
        self.assertEqual(report(dp),report(dp.replace(b"usb3=0",b"usb3=0"+suffix)))
        self.assertIn("path_candidate=unverified",report(one.replace(port,port+path).replace(
            b"ucsi_gen=6",b"ucsi_gen=5")))
        stopped=b" path=blocked gate=pan-ack usb2=0 usb3=0"
        self.assertIn("cached_path=blocked gate=pan-ack",report(one.replace(port,port+stopped)))
        for bad in (path[:-1],path[:-7],path.replace(b"pd-host",b"device"),path.replace(b"pd-host",b"source-host"),
                    path.replace(b"usb3=1",b"usb3=0"),stopped.replace(b"pan-ack",b"other"),
                    stopped.replace(b"usb2=0",b"usb2=1"),stopped+path):
            with self.assertRaises(ValueError):
                report(one.replace(port,port+bad))
        for change in (b"ucsi_gen=5",b"",b"ucsi_gen=6 vconn_oc=1"):
            self.assertIn("matched_data_role=unknown",report(one.replace(b"ucsi_gen=6",change).replace(b" \n",b"\n")))
        for f,t in [(b"in11=1",b"in11=0"),(b"power=sink",b"power=source"),(b"cc_match=1",b"cc_match=na"),
                    (b"402b0000",b"402b8000"),(b"data=host",b"data=device"),(b"window_ms=2100",b"window_ms=500 diagnostic=1"),
                    (b"402b0000",b"402c0000"),(b"kind=02ae",b"kind=0000"),
                    (b"misc=ab",b"misc=af"),(b"misc=ab",b"misc=a9"),(b"misc=ab",b"misc=eb"),
                    (b"misc=ab",b"misc=8b"),(b"misc=ab",b"misc=bb"),(b"misc=ab",b"misc=zz"),
                    (b"sm=39",b"sm=00"),(b"sm=39",b"sm=c0"),(b"src=00",b"src=08"),
                    (b"sink=02",b"sink=06"),(b" src=00",b"")]:
            self.assertIn("matched_data_role=unknown",report(one.replace(f,t)))
        self.assertIn("matched_data_role=host",report(one.replace(b"sm=39",b"sm=19")))
        source=(one.replace(b"402b0000",b"40390000").replace(b"power=sink",b"power=source")
                .replace(b"misc=ab",b"misc=6b").replace(b"sink=02",b"sink=00")
                .replace(b"src=00",b"src=28").replace(b"peer=rp-3",b"peer=rd-open"))
        self.assertIn("matched_data_role=host",report(source))
        for f,t in [(b"sink=00",b"sink=80"),(b"src=28",b"src=02"),(b"src=28",b"src=0c"),
                    (b"src=28",b"src=00"),(b"misc=6b",b"misc=2b")]:
            self.assertIn("matched_data_role=unknown",report(source.replace(f,t)))
        self.assertIn("matched_data_role=device",
                      report(one.replace(b"402b0000",b"20290000").replace(b"data=host",b"data=device")))
        older=one.replace(stamp(135),stamp(1350)).replace(stamp(5),stamp(1220))
        self.assertIn("matched_data_role=unknown",report(older))
        for idx,value in [(0,b"1"),(4,stamp(2,3)),(6,port+b" ucsi_gen=6"),(6,b"private"),
                          (7,b"AppleUSBXHCI 0 private"),(8,b"IOUSBHostController -1"),(11,b"4"),
                          (13,b"04"),(15,stamp(None)),(16,ready.replace(b"250",b"240")),
                          (16,reply.replace(b"gen=6",b"gen=7")),(16,reply+b" diagnostic=1")]:
            damaged=lines[:]
            damaged[idx]=value
            with self.assertRaises(ValueError):
                report(b"\n".join(damaged))
        failed=[b"2",b"4",b"4",b"4"]
        offline=b"ucsi=offline gen=0 version=0000 err=0 window_ms=0"
        book=failed+[stamp(None),offline]
        missing=report(b"\n".join(book+[b""]+nodes+book))
        self.assertIn("typec=unsampled",missing)
        self.assertIn("matched_data_role=unknown",missing)
        failure=b"ucsi=failed gen=1 version=0110 err=2 window_ms=0"
        trace=(b" step=12 elapsed_ms=4002 cci=00000000 get_rx=0 ack_rx=0 reads=1 notify=0"
               b" bell_type=00000000 bell_cci=00000000")
        def fault(a,b=None):
            stages=[b"2",b"3",b"3",b"4",stamp(None)]
            return report(b"\n".join(stages+[a,b""]+nodes+stages+[a if b is None else b]))
        self.assertIn("version=0110 err=2 trace=unavailable",fault(failure))
        self.assertIn("stage=wait-notify step=12",fault(failure+trace))
        self.assertIn("stage=wait-notify-verify",fault(failure+trace.replace(b"12 ",b"18 ")))
        self.assertIn("matched_data_role=unknown",fault(failure+trace+b" diagnostic=1"))
        for broken in (trace+b" extra",trace+b" get_rx=1",trace[:-1],trace.replace(b"12 ",b"19 "),
                       trace.replace(b"reads=1",b"reads=4294967296"),trace.replace(b"rx=0",b"rx=2")):
            with self.assertRaises(ValueError):
                fault(failure+broken)
        for bad in (ready+trace,offline+trace,failure.replace(b"err=2",b"err=0")+trace):
            with self.assertRaises(ValueError):
                fault(bad)
        with self.assertRaises(ValueError):
            fault(failure+trace,failure+trace.replace(b"4002",b"4003"))

    def dock_fixture(self):
        audit = (b"audit=blocked gen=7 input=4 step=rails rail=-9 page=6aa phy=0 err=0 "
                 b"reg=00000000 value=00000000 writes=0 dma=0 display=unknown")
        # Test selectors are synthetic. Older device logs have no per-rail rows.
        rails = (b"supplies=cached gen=7 input=4 rail=-9 page=6aa verified_step=0"
                 b" s6g=1c11/878f8787/80/1860/1872 l15b=04ae/87878787/80/1800/1800"
                 b" l1e=04ad/80808080/80/896/896 l3e=04ad/80808080/80/1200/1200"
                 b" l5b=04b3/80808080/80/3104/3104 l3f=0000/00000000/00/0/0")
        pd = (b"pd_cache=ready gen=7 version=0110 status=406b0000 age_ms=659 rdo=1304b12c bc=2"
              b" cap_gen=2 attributes=00004046 ports=1 features=0000 am_count=2 bc_ver=0120"
              b" pd_ver=0300 typec_ver=0130")
        usb = b"usb_input=ready gen=4 uv=4570000 ua=1444000 age_ms=559 window_ms=1737"
        return [audit, pd, usb, rails, usb.replace(b"559", b"561").replace(b"1737", b"1735"),
                pd.replace(b"659", b"662"), audit]

    def test_dock_pairs_blocked_audit_with_live_caches_without_a_get(self):
        query = ("/usr/sbin/sysctl -n kern.nxhost_audit kern.nxpd_contract kern.nxusbinput "
                 "kern.nxhost_rails kern.nxusbinput kern.nxpd_contract kern.nxhost_audit")
        rows = self.dock_fixture()
        sample = b"\n".join(rows)
        expected = (rows[0] + b"\n" + rows[3]).decode() + (
            "\npair=matched uv=4570000 ua=1444000 port_ms=662 input_ms=561 hid_voltage=low authority=none")
        self.check_cache("dock", query, sample, expected)
        for uv, band in ((4500000, "low"), (4749999, "low"), (4750000, "in-range"),
                         (5250000, "in-range"), (5250001, "high"), (9500000, "high")):
            data = sample.replace(b"4570000", str(uv).encode())
            self.assertTrue(live["hardware_report"](data, "dock").endswith(
                f"hid_voltage={band} authority=none"))
        observed = (sample.replace(b"rail=-9 page=6aa", b"rail=2 page=000")
                    .replace(b"verified_step=0", b"verified_step=1").replace(b"1872", b"1856")
                    .replace(b"blocked", b"observed").replace(b"step=rails", b"step=handoff")
                    .replace(b"phy=0", b"phy=3").replace(b"unknown", b"cc1"))
        self.assertIn("hid_voltage=low authority=none", live["hardware_report"](observed, "dock"))
        for old, new in ((b"cc1", b"unknown"), (b"phy=3", b"phy=0"), (b"err=0", b"err=3")):
            with self.assertRaises(ValueError):
                live["hardware_report"](observed.replace(old, new), "dock")

    def test_dock_rejects_cross_generation_expired_and_ambiguous_samples(self):
        rows = self.dock_fixture()
        data = b"\n".join(rows)
        bad = [b"", data+b"\nprivate", data+b"\n\n", b"\n".join(rows[1:]), b"x"*2201]
        for i, old, new in (
                (0, b"blocked", b"observed"), (6, b"gen=7", b"gen=8"), (3, b"input=4", b"input=3"),
                (3, b"gen=7", b"gen=8"), (3, b"1872", b"1856"), (1, b"659", b"663"),
                (4, b"561", b"563"), (4, b"561", b"558"), (4, b"1444000", b"1444001"),
                (5, b"1304b12c", b"1304b12d"), (5, b"662", b"4000"), (1, b"659", b"559"),
                (5, b"0110", b"0120"), (4, b"4570000", b"4576000")):
            item = rows.copy()
            item[i] = item[i].replace(old, new)
            bad.append(b"\n".join(item))
        for old, new in (
                (b"writes=0", b"writes=1"), (b"dma=0", b"dma=1"), (b"phy=0", b"phy=4294967296"),
                (b"blocked", b"observed"), (b"step=rails", b"step=dock"), (b"406b0000", b"406b0800"),
                (b"cap_gen=2", b"cap_gen=8"), (b"1304b12c", b"00000000"), (b"4570000", b"4499999"),
                (b"4570000", b"9500001"), (b"1444000", b"-1"), (b"usb_input=ready", b"usb_input=expired"),
                (b"pd_cache=ready", b"pd_cache=diagnostic"), (b"pd_cache=ready gen=7", b"pd_cache=ready gen=8"),
                (b"usb_input=ready gen=4", b"usb_input=ready gen=5"), (b"gen=7", b"gen=2")):
            bad.append(data.replace(old, new))
        for item in bad:
            with self.subTest(item=item), self.assertRaises(ValueError) as err:
                live["hardware_report"](item, "dock")
            self.assertNotIn("private", str(err.exception))

    def test_host_rails_are_read_only_and_bound_to_a_sample(self):
        mode="host-rails"
        sample=(b"supplies=cached gen=7 input=4 rail=2 page=000 verified_step=1"
                b" s6g=1c11/878f8787/80/1860/1856 l15b=04ae/87878787/80/1800/1800"
                b" l1e=04ad/80808080/80/896/896 l3e=04ad/80808080/80/1200/1200"
                b" l5b=04b3/80808080/80/3104/3104 l3f=0000/00000000/00/0/0")
        self.check_cache(mode,"/usr/sbin/sysctl -n kern.nxhost_rails",sample)
        report=lambda x:live["hardware_report"](x,mode)
        fail=sample.replace(b"2 page=000",b"-9 page=6aa").replace(b"step=1",b"step=0").replace(b"1856",b"1872")
        for data in (fail,b"supplies=none",b"supplies=busy",sample.replace(b"1856",b"1864"),
                     sample.replace(b"2 page=000",b"-7 page=6aa"),
                     sample.replace(b"2 page=000",b"-8 page=5c3").replace(
                         b"0000/00000000/00/0/0",b"04ad/80808080/80/896/896")):
            self.assertEqual(report(data),data.decode())
        for bad in (sample+b" extra",sample[:-3],sample.replace(b"gen=7",b"gen=2147483648"),
                    sample.replace(b"step=1",b"step=0"),sample.replace(b"1856",b"1872"),
                    sample.replace(b"1c11",b"1c12"),sample.replace(b"878f",b"87a7"),
                    sample.replace(b"1800/1800",b"1800/1808"),sample.replace(b"1200/1200",b"1208/1208"),
                    fail.replace(b"6aa",b"1cf"),sample.replace(b"3104/3104",b"99999/99999")):
            with self.assertRaises(ValueError):
                report(bad)

    def test_unstable_preclaim_preserves_the_first_failure_without_authority(self):
        old = b"rails=preclaim st=-7 page=6aa l15b=04ae/87/80/0/0 s6g=1c11/87/80/0/0 applied=0"
        report = lambda data: live["hardware_report"](data, "usb-rails")
        for page in (b"6aa", b"1cf"):
            before = old.replace(b"6aa", page)
            variants = [before, before+b" change=status previous=8f"]
            variants.extend(before+b" change="+k+b" previous=00"
                            for k in (b"layout", b"route", b"vset", b"valid", b"both"))
            for sample in variants:
                self.assertEqual(report(sample), sample.decode()+"\nselectors=unverified ownership=unknown")
        change = old + b" change=status previous=8f"
        for src, dst in ((b"8f",b"87"),(b"8f",b"00"),(b"8f",b"af"),(b"8f",b"fe"),
                         (b"1c11",b"0000"),(b"1c11/87",b"1c11/20"),(b"1c11/87/80",b"1c11/87/00"),
                         (b"status",b"route"),(b"status",b"private"),(b"-7",b"-4"),(b"0/0 ",b"0/1800 ")):
            with self.assertRaises(ValueError):
                report(change.replace(src, dst))
        for malformed in (b" change=vset", b" change=both previous=01", b" previous=8f"):
            with self.assertRaises(ValueError):
                report(old+malformed)
        with self.assertRaises(ValueError):
            report(old.replace(b"04ae/87", b"0000/00")+b" change=valid previous=00")

    def test_preclaim_usb_selectors_are_not_a_power_grant(self):
        valid=b"rails=preclaim st=2 page=000 l15b=04ae/80/80/1800/1800 s6g=1c11/80/80/1864/1864 applied=0"
        self.check_cache("usb-rails","/usr/sbin/sysctl -n kern.nxusbrails",valid,
                         valid.decode()+"\nselectors=stable ownership=unknown")
        report=lambda x:live["hardware_report"](x,"usb-rails")
        self.assertIn("selectors=unverified",report(valid.replace(b"2 page=000",b"-9 page=6aa")
                      .replace(b"1864/1864",b"1860/1864")))
        layout = b"rails=preclaim st=-1 page=000 l15b=0000/00/00/0/0 s6g=0000/00/00/0/0 applied=0"
        early = valid.replace(b"1800/1800", b"0/0").replace(b"1864/1864", b"0/0")
        for case in (layout, layout.replace(b"-1 page=000", b"-2 page=6aa"),
                     early.replace(b"2 page=000", b"-7 page=1cf"),
                     valid.replace(b"2 page=000", b"-8 page=1cf").replace(b"1800", b"1750"),
                     valid.replace(b"2 page=000", b"-8 page=6aa").replace(b"1864", b"1860")):
            self.assertIn("selectors=unverified", report(case))
        for bad in (valid+b" extra",valid+b"\n\n",valid.replace(b"applied=0",b"applied=1"),
                    valid.replace(b"2 page=000", b"-3 page=1cf"),
                    valid.replace(b"2 page=000", b"-9 page=1cf"),
                    valid.replace(b"2 page=000", b"-8 page=1cf").replace(b"1864", b"1860"),
                    early.replace(b"2 page=000", b"-7 page=000"),
                    layout.replace(b"0000/", b"04ae/"),
                    valid.replace(b"1800/1800",b"1801/1800"),valid.replace(b"1864",b"1860"),
                    valid.replace(b"04ae",b"04af"),valid.replace(b"page=000",b"page=1cf"),
                    valid.replace(b"/80/",b"/a0/"),valid.replace(b"1864",b"99999")):
            with self.assertRaises(ValueError):
                report(bad)

    def test_io_plan_legacy_and_detailed(self):
        header = (b"io=preview vrm=3b bcm=7f xo=1 mx=7 cx=5 mmcx=1/1/3/4 "
                  b"baseline=unknown applied=0")
        traffic = (b"\nSN2@3=452/1320,1886/4716 SN0@3=452/1320,1886/4716 SH1@1=0/1,0/1 "
                   b"SH0@1=57/666,238/2380 MC0@0=57/666,238/2380 ACV@12=0/8,0/8 CN0@5=1/1,1/1")
        one = header + traffic
        bad = [one+b"\nprivate", one+b"\n\n", header, header+b" vrm_check=000000"+traffic]
        for marker,reason in [(b"", "unresolved"), (b" vrm_check=005000", "alias"),
                              (b" vrm_check=006000", "short"), (b" vrm_check=007000", "kind")]:
            data = header+marker+traffic
            expected = data.decode()+f"\nrail_checks L15B={reason} (metadata only, power unknown)"
            self.check_cache("io-plan", "/usr/sbin/sysctl -n kern.nxio_plan", data, expected)
        for a,b in [(b"vrm=3b",b"vrm=7b"),(b"7f",b"3f"),(b"1/1/3/4",b"1/-1/3/4"),
                    (b"7 cx",b"16 cx"), (b"applied=0",b"applied=1"), (b"SN0@",b"SN2@"),
                    (b"@12",b"@256"), (b"1886",b"100"), (b"4716",b"16384"),
                    (b"0/8,0/8",b"0/8,0/7"), (b"CN0@5=1",b"CN0@5=0")]:
            bad.append(one.replace(a,b))
        for sample in bad:
            with self.assertRaisesRegex(ValueError, "withheld"):
                live["hardware_report"](sample,"io-plan")
        limited = header.replace(b"7f",b"38").replace(b"3b",b"3f")+b" vrm_check=000000"
        self.assertIn("all-checked", live["hardware_report"](limited,"io-plan"))

    def test_io_plan_l15b_peer_stays_blocked(self):
        prefix = (b"io=preview vrm=3b bcm=38 xo=1 mx=7 cx=5 mmcx=1/1/3/4 "
                  b"baseline=unknown applied=0 vrm_check=005000 l15b_first=")
        for peer in (b"smpg6@4", b"bobb1@8", b"ldob10@0", b"other@c", b"cross@f", b"other@0"):
            raw = prefix + peer
            self.assertEqual(live["hardware_report"](raw+b"\n","io-plan"), raw.decode() +
                             "\nrail_checks L15B=alias (metadata only, power unknown)")
        both = prefix.replace(b"3b",b"1b").replace(b"005000",b"005003") + b"ldob16@8"
        self.assertIn("L15B=alias L16B=route",live["hardware_report"](both,"io-plan"))
        for value in [prefix+p for p in (b"ldob16@8", b"ldob15@0", b"ldo1@4", b"other@10",
                                         b"ldob01@0", b"ldob123@0", b"OTHER@0", b"private@1",
                                         b"other@0 extra", b"smpg6@0\nprivate", b"ldoX1@0")] + [
                prefix.replace(b"005000",b"006000")+b"other@0",
                prefix.replace(b" vrm_check=005000",b"")+b"other@4"]:
            with self.assertRaisesRegex(ValueError, "withheld"):
                live["hardware_report"](value,"io-plan")

    def test_io_plan_zero_offset_metadata(self):
        prefix = (b"io=preview vrm=3b bcm=38 xo=1 mx=7 cx=5 mmcx=1/1/3/4 "
                  b"baseline=unknown applied=0 vrm_check=005000 l15b_first=")
        for value in (b"na", b"4:1/4:1/equal", b"4:1/4:1/shared", b"4:1/4:1/diff",
                      b"4:1/4:e/diff", b"4:1/8:1/diff", b"8:a/8:a/equal",
                      b"4:1/0:-/opaque", b"3:-/1:-/opaque", b"9:1/9:1/opaque",
                      b"65535:f/65535:f/shared"):
            for label in (b"other", b"clka1", b"clka4", b"clka6", b"clka8"):
                raw = prefix + label + b"@0 l15b_aux=" + value
                self.assertEqual(live["hardware_report"](raw, "io-plan"), raw.decode() +
                                 "\nrail_checks L15B=alias (metadata only, power unknown)")
        good = b"other@0 l15b_aux=4:1/4:1/equal"
        # Upper bound with every numeric slot at its widest, even for
        # fixed-mask links. Leave space for SYSCTL_OUT's terminating NUL.
        longest = (prefix.replace(b"38", b"7f").replace(b"mx=7 cx=5", b"mx=15 cx=15")
                   .replace(b"1/1/3/4", b"15/15/15/15") +
                   b"ldob10@0 l15b_aux=65535:f/65535:f/shared\n")
        links = (b"SN2", b"SN0", b"SH1", b"SH0", b"MC0", b"ACV", b"CN0")
        self.assertLess(len(longest + b" ".join(link + b"@255=16383/16383,16383/16383"
                                                for link in links)), 384)
        fixed = {b"SH1": b"0/1,0/1", b"ACV": b"0/8,0/8", b"CN0": b"1/1,1/1"}
        full = longest + b" ".join(link + b"@255=" + fixed.get(link, b"16383/16383,16383/16383")
                                   for link in links)
        self.assertIn("L15B=alias", live["hardware_report"](full, "io-plan"))
        bad = [good.replace(b"other@0", name) for name in
               (b"clka0@0", b"clka5@0", b"clka9@0", b"other@4", b"cross@0", b"private@0")]
        bad += [b"other@0 l15b_aux=" + value for value in
                (b"4:1/4:2/equal", b"8:1/4:1/shared", b"4:1/4:f/shared", b"0:-/4:1/diff",
                 b"3:3/3:3/equal", b"4:1/4:-/opaque", b"04:1/4:1/equal", b"4:1/4:1/opaque",
                 b"65536:a/4:1/diff", b"9:1/9:1/equal", b"9:1/9:1/diff", b"private", b"na extra")]
        for peer in bad:
            with self.assertRaisesRegex(ValueError, "withheld"):
                live["hardware_report"](prefix + peer, "io-plan")

    def test_online_stage_queries(self):
        for name, good in (("pdc-enable", "uncertain"), ("adsp-start", "smp2p_ready"),
                           ("glink-start", "connector_window_seen"), ("ucsi-start", "reply_received")):
            key = name.replace("-", "_")
            self.check_cache(name, "/usr/sbin/sysctl -n kern.nx" + key, b"3", f"{key}=3 result={good}")
            for bad in (b"", b"5", b"01", b"2\n1", b"-1", b"2 ", b"3\n\n"):
                with self.assertRaises(ValueError):
                    live["hardware_report"](bad, name)

    def test_masked_spi_sample(self):
        sample = (b"PDC6 masked=1 type_bits=6 enable_bit=0 wdog=71 spis=47 gpios=96 direct=1 "
                  b"spi_ones=3/7 smem=0 change=0 slave=absent veto=0 "
                  b"spi486=ones layout=1 bank_idle=1 guard=1 missing=0 block=none applied=0")
        edge = sample.replace(b"spi486=ones", b"spi486=edge").replace(b"3/7", b"2/7")
        active = edge.replace(b"enable_bit=0", b"enable_bit=1").replace(b"bank_idle=1", b"bank_idle=0")
        self.check_cache("pdc", "/usr/sbin/sysctl -n kern.nxpdc6", active)
        for invalid in (active.replace(b"bank_idle=0", b"bank_idle=1"),
                        active.replace(b"edge", b"ones").replace(b"2/7", b"3/7"),
                        active.replace(b"enable_bit=1", b"enable_bit=0")):
            with self.assertRaises(ValueError):
                live["hardware_report"](invalid, "pdc")
        blocked = sample.replace(b"veto=0", b"veto=1").replace(b"guard=1", b"guard=0")
        mismatch = sample.replace(b"layout=1", b"layout=0").replace(b"missing=0 block=none", b"missing=3 block=layout")
        for row in (sample, edge, mismatch,
                    blocked.replace(b"none", b"bank").replace(b"bank_idle=1", b"bank_idle=0"),
                    *(blocked.replace(b"none", r) for r in
                      (b"route", b"changed", b"veto", b"group", b"enabled", b"pending", b"active"))):
            self.check_cache("pdc", "/usr/sbin/sysctl -n kern.nxpdc6", row)
        for base, valid in ((sample, (3,)), (edge, (2,)), (mismatch, range(1, 7))):
            for i in range(9):
                row = base.replace(b"2/7" if base == edge else b"3/7", f"{i}/7".encode())
                if i in valid:
                    self.assertEqual(live["hardware_report"](row, "pdc"), row.decode())
                else:
                    with self.assertRaises(ValueError):
                        live["hardware_report"](row, "pdc")
        for bad in (edge.replace(b"type_bits=6", b"type_bits=4"),
                    blocked, sample.replace(b"missing=0", b"missing=01"), sample.replace(b"missing=0", b"missing=1"),
                    mismatch.replace(b"missing=3", b"missing=112"), blocked.replace(b"none",b"unknown"),
                    sample.replace(b"block=none", b"block=active"),
                    sample.replace(b"spi486=ones", b"spi486=level"),
                    sample.replace(b" layout=1", b""), sample.replace(b" guard=1", b""),
                    sample.replace(b"layout=1", b"layout=2"), sample.replace(b"bank_idle=1", b"bank_idle=01"),
                    sample.replace(b"guard=1", b"guard=-1"), sample.replace(b"guard=1", b"guard=1 guard=0"),
                    sample.replace(b"slave=absent", b"slave=busy"), sample + b"\ntrailing"):
            with self.assertRaises(ValueError):
                live["hardware_report"](bad, "pdc")

    def test_adsp_ipcc_config_is_not_a_received_id(self):
        for mode in (b"explicit", b"read", b"na"):
            row = self.irq + self.drv2.replace(b" applied", b" ipcc_ack=" + mode + b" applied")
            self.assertEqual(live["hardware_report"](row, "adsp"), row.decode())
            for bad in (row.replace(b"ipcc_ack=", b"ipcc_ack=1"),
                        row.replace(b"ipcc=30", b"ipcc=32").replace(b"conflict=0", b"conflict=2"),
                        row.replace(b"ipcc=30", b"ipcc=10").replace(b"unknown=0", b"unknown=2")):
                with self.assertRaises(ValueError):
                    live["hardware_report"](bad, "adsp")

    def test_usb_supply_without_changing_role(self):
        base = (b"USBSUPPLY st=2 path=usb chgr=87 dcdc=e2 rt=11 bst=00 apsd=01 result=84 "
                b"icl=3c321e14 otg=disabled apsd_port=cdp icl_ma=3000/2500/1500/1000 applied=0")
        self.check_cache("supply", "/usr/sbin/sysctl -n kern.nxusbsupply", base)
        unknown = base.replace(b"cdp", b"unknown").replace(b"3000/2500/1500/1000", b"na")
        for row in (b"USBSUPPLY st=-8 page=000 reg=00 applied=0", b"USBSUPPLY st=-7 page=727 reg=0d applied=0",
                    unknown.replace(b"rt=11",b"rt=91"), unknown.replace(b"usb chgr=87 dcdc=e2 rt=11",
                    b"battery chgr=07 dcdc=01 rt=04").replace(b"bst=00",b"bst=02").replace(b"disabled",b"enabled"),
                    base.replace(b"result=84",b"result=68").replace(b"cdp",b"qc3"),
                    base.replace(b"apsd=01",b"apsd=00").replace(b"cdp",b"unknown"),
                    unknown.replace(b"cdp",b"unknown").replace(b"bst=00",b"bst=0f").replace(b"disabled",b"unknown"),
                    unknown.replace(b"unknown",b"cdp").replace(b"3c32",b"6532")):
            self.assertEqual(live["hardware_report"](row+b"\n", "supply"), row.decode())
        for bad in (base+b"\nsecret", base+b"\n\n", base.replace(b"3000",b"3100"), base.replace(b"cdp",b"sdp"),
                    base.replace(b"result=84",b"result=80"), base.replace(b"rt=11",b"rt=51"),
                    base.replace(b"bst=00",b"bst=02"), base.replace(b"3c32",b"ff32"),
                    base.replace(b"apsd=01",b"apsd=ff"), base.replace(b"applied=0",b"applied=1"),
                    b"USBSUPPLY st=-7 page=726 reg=0d applied=0",b"USBSUPPLY st=-8 page=727 reg=06 applied=0",
                    b"USBSUPPLY st=-6 page=701 reg=04 applied=0",b"USBSUPPLY st=-5 page=729 reg=0a applied=0"):
            with self.assertRaisesRegex(ValueError,"Raw output withheld"):
                live["hardware_report"](bad,"supply")

    def test_charge_cache_only_over_ssh(self):
        sample = b"SCPQ st=2 phase=taper path=usb chgr=84 en=1f ibat=00 dcdc=e6 usb=01"
        self.check_cache("charge", "/usr/sbin/sysctl -n kern.nxcharge", sample)
        for row in (b"SCPQ st=-4 page=726 reg=06", b"SCPQ st=-8 page=000 reg=00",
                    b"SCPQ st=2 phase=disabled path=battery chgr=07 en=20 ibat=03 dcdc=0d usb=00",
                    b"SCPQ st=2 phase=fault path=unknown chgr=8c en=20 ibat=01 dcdc=e6 usb=03",
                    b"SCPQ st=2 phase=unknown path=unknown chgr=40 en=00 ibat=01 dcdc=00 usb=00"):
            self.assertEqual(live["hardware_report"](row+b"\n", "charge"), row.decode())
        for row in (sample+b"\nprivate", sample+b"\r\n", b"SCPQ st=-4 page=726 reg=46",
                    sample.replace(b"84", b"8c"), sample.replace(b"01", b"03"), sample.replace(b"e6", b"ee"),
                    sample.replace(b"1f", b"ff"), sample.replace(b"taper", b"fullon"), b"x"*130):
            with self.assertRaisesRegex(ValueError, "Unexpected SCPQ"):
                live["hardware_report"](row, "charge")

    def test_unplugged_phone_uv_only(self):
        decode = live["hardware_report"]
        phone = b"SCPQ st=2 phase=disabled path=unknown chgr=07 en=20 ibat=05 dcdc=01 usb=04"
        self.assertEqual(decode(phone, "charge"), phone.decode() + " decoded_path=battery")
        current = phone.replace(b"unknown", b"battery")
        self.assertEqual(decode(current, "charge"), current.decode())
        for gt in (b"10", b"30", b"f0"):
            old = current.replace(b"usb=04", b"usb=" + gt)
            self.assertEqual(decode(old, "charge"), old.decode() + " decoded_path=unknown")
            updated = old.replace(b"battery", b"unknown")
            self.assertEqual(decode(updated, "charge"), updated.decode())
            with self.assertRaises(ValueError):
                decode(old.replace(b"01", b"e2"), "charge")
        for before, after in ((b"07", b"87"), (b"01", b"e2"), (b"04", b"14"), (b"04", b"05"),
                              (b"04", b"06"), (b"04", b"0c"), (b"20", b"ff")):
            with self.assertRaises(ValueError):
                decode(current.replace(before, after), "charge")

    def test_scpq_flags_are_independent_of_input_selection(self):
        decode = live["hardware_report"]
        phone = b"SCPQ st=2 phase=disabled path=usb chgr=87 en=00 ibat=05 dcdc=e2 usb=11"
        self.assertEqual(decode(phone, "charge-flags"), phone.decode() +
                         " chg_enable=0 chg_disable=0 zero_ibat=1 forced_zero=0 pre_term=1")
        for bits in range(32):
            en, ibat = (bits & 3) << 4, bits >> 2
            row = phone.replace(b"en=00", b"en=%02x" % en).replace(b"ibat=05", b"ibat=%02x" % ibat)
            result = decode(row+b"\n", "charge-flags")
            self.assertEqual([int(pair.split("=")[-1]) for pair in result.split()[-5:]],
                             [bits >> shift & 1 for shift in range(5)])
        self.assertEqual(decode(b"SCPQ st=-8 page=000 reg=00", "charge-flags"), "SCPQ st=-8 page=000 reg=00")
        for row in (phone+b"\nsecret", phone.replace(b"87", b"07"), phone.replace(b"05", b"ff")):
            with self.assertRaisesRegex(ValueError, "Raw output withheld"):
                decode(row, "charge-flags")

    def test_bt_runtime_without_tty_is_not_a_controller(self):
        query = live["BT_RUNTIME_QUERY"]
        for term in ("sysctl", "sudo", "ioreg", "qbt_power", "BlueTool", "system_profiler"):
            self.assertNotIn(term, query)
        self.assertEqual(query.replace(">/dev/null", "").count("/dev/"), 1)
        self.assertIn("[ -c /dev/cu.BLTH ]", query)
        row = b"BT staged=1 marker_match=1 daemon_match=1 running=1 cu_blth=0"
        self.check_cache("bt-runtime", query, row)
        for sample in (row.replace(b"staged=1", b"staged=0"), row + b"\nprivate",
                       row.replace(b"=0", b"=2"), row.replace(b"running", b"controller")):
            with self.assertRaisesRegex(ValueError, "Raw output withheld"):
                live["hardware_report"](sample, "bt-runtime")

    def test_pdc_cache_only_over_ssh(self):
        sample = b"PDC6 version=30200 type_bits=6 enable_bit=1 wdog=60 applied=0"
        self.check_cache("pdc", "/usr/sbin/sysctl -n kern.nxpdc6", sample)
        reset = b"PDC6 version=30000 type_bits=4 enable_bit=0 wdog=20 v30_reset=1 applied=0"
        self.check_cache("pdc", "/usr/sbin/sysctl -n kern.nxpdc6", reset)
        for bit in (b"0", b"1"):
            extended = reset.replace(b"v30_reset", b"spi_level=" + bit + b" v30_reset")
            self.check_cache("pdc", "/usr/sbin/sysctl -n kern.nxpdc6", extended)
        for bad in (extended.replace(b"30000", b"30200"), extended.replace(b"spi_level=1", b"spi_level=2"),
                    extended.replace(b"v30_reset=1 ", b""), extended + b"\nprivate"):
            with self.assertRaisesRegex(ValueError, "Unexpected PDC6"):
                live["hardware_report"](bad, "pdc")
        for old, new in ((b"30000", b"30100"), (b"bits=4", b"bits=6"), (b"bit=0", b"bit=1")):
            with self.assertRaisesRegex(ValueError, "Unexpected PDC6"):
                live["hardware_report"](reset.replace(old, new), "pdc")
        for old, new in ((b"30200", b"00000"), (b"30200", b"40200"), (b"bits=6", b"bits=1"),
                         (b"bit=1", b"bit=2"), (b"=60", b"=40"), (b"=60", b"=62"),
                         (b"applied=0", b"applied=1"), (b"PDC6", b"secret\nPDC6")):
            with self.assertRaisesRegex(ValueError, "Unexpected PDC6"):
                live["hardware_report"](sample.replace(old, new), "pdc")

    def test_game_cache_only_over_ssh(self):
        self.check_cache("game", "/usr/sbin/sysctl -n kern.nxgame", self.game_up)
        with patch("subprocess.run") as run, patch("sys.platform", "darwin"), patch("sys.stderr", io.StringIO()):
            with self.assertRaises(ValueError):
                live["collect"](hardware="game")
            with self.assertRaises(SystemExit):
                live["main"](["--hardware", "game"])
            run.assert_not_called()

    def test_game_reports(self):
        for data in (
                self.game_up,
                b"GAME st=ok pos=up gpio17=0 gpio85=1 cfg17=1803 cfg85=39c3",
                b"GAME st=config pos=unknown gpio17=na gpio85=na cfg17=1803 cfg85=39c3",
                b"GAME st=config pos=unknown gpio17=na gpio85=na cfg17=803 cfg85=1000",
                b"GAME st=ok pos=down gpio17=1 gpio85=0 cfg17=080 cfg85=043",
                b"GAME st=equal pos=unknown gpio17=0 gpio85=0 cfg17=001 cfg85=180",
                b"GAME st=equal pos=unknown gpio17=1 gpio85=1 cfg17=0c2 cfg85=003",
                b"GAME st=changed pos=unknown gpio17=na gpio85=na cfg17=000 cfg85=000",
                b"GAME st=changed pos=unknown gpio17=na gpio85=na cfg17=200 cfg85=000",
                b"GAME st=config pos=unknown gpio17=na gpio85=na cfg17=000 cfg85=004",
                b"GAME st=config pos=unknown gpio17=na gpio85=na cfg17=fffffffe cfg85=000",
                b"GAME st=invalid pos=unknown gpio17=na gpio85=na cfg17=000 cfg85=002",
                b"GAME st=invalid pos=unknown gpio17=na gpio85=na cfg17=200 cfg85=ffffffff"):
            for suffix in (b"", b"\n"):
                self.assertEqual(live["hardware_report"](data + suffix, "game"), data.decode())

    def test_reject_inconsistent_game_reports(self):
        data = self.game_up
        unknown = b"GAME st=changed pos=unknown gpio17=na gpio85=na cfg17=000 cfg85=000"
        bad = [b"", b"banner\n" + data, data + b"\nprivate", data + b"\r\n", data + b"\n\n", data + b"\xff",
               self.irq + self.drv2, data + b"x" * 512, unknown.replace(b"unknown", b"down"),
               unknown.replace(b"na", b"0"), unknown.replace(b"changed", b"config"),
               unknown.replace(b"changed", b"equal"), unknown.replace(b"000", b"ffffffff"),
               unknown.replace(b"changed", b"invalid").replace(b"000", b"004"),
               unknown.replace(b"changed", b"config").replace(b"000", b"ffffffff"),
               b"GAME st=equal pos=down gpio17=1 gpio85=1 cfg17=000 cfg85=000",
               b"GAME st=equal pos=unknown gpio17=1 gpio85=0 cfg17=000 cfg85=000",
               b"GAME st=equal pos=unknown gpio17=1 gpio85=1 cfg17=000 cfg85=200"]
        for key, values in ((b"st=ok", [b"st=busy", b"st=changed", b"st=invalid", b"st=config"]),
                            (b"pos=up", [b"pos=down", b"pos=unknown"]), (b"gpio17=0", [b"gpio17=1", b"gpio17=na"]),
                            (b"gpio85=1", [b"gpio85=0", b"gpio85=na"]), (b"1c3", [b"1C3", b"1c7", b"ffffffff"]),
                            (b"000", [b"0", b"00", b"0000", b"100000000", b"004", b"200", b"400",
                                      b"803", b"1003", b"1804", b"1a03", b"2001", b"3802", b"4003"])):
            bad.extend(data.replace(key, value) for value in values)
        bad.append(data.replace(b"1c3", b"803").replace(b"000", b"1003"))
        for row in bad:
            with self.subTest(row=row), self.assertRaisesRegex(ValueError, "Raw output withheld"):
                live["hardware_report"](row, "game")

    def test_socinfo_only_reads_cached_platform(self):
        row = b"SOC fmt=19 id=519 rev=2.0 hw=8 ver=65536 sub=0 mtp=1 applied=0"
        self.check_cache("soc", "/usr/sbin/sysctl -n kern.nxsoc", row)
        for other in (row.replace(b"519", b"536").replace(b"2.0", b"1.0"),
                      row.replace(b"hw=8", b"hw=11").replace(b"mtp=1", b"mtp=0")):
            self.assertEqual(live["hardware_report"](other+b"\n", "soc"), other.decode())
        for bad in (row+b"\nprivate", row+b"\n\n", row.replace(b"hw=8", b"hw=11"),
                    row.replace(b"=19", b"=5"), row.replace(b"=19", b"=20"), row.replace(b"2.0", b"2.1"),
                    row.replace(b"=519", b"=0519"), row.replace(b"mtp=1", b"mtp=0"), row[:-1]+b"1",
                    row.replace(b"519", b"4294967296").replace(b"mtp=1", b"mtp=0"),
                    row.replace(b"2.0", b"65536.0").replace(b"mtp=1", b"mtp=0")):
            with self.assertRaisesRegex(ValueError, "Raw output withheld"):
                live["hardware_report"](bad, "soc")

    def test_a17_power_sensor_cache(self):
        row = b"power=idle gen=0 field=0 blocked=00 err=0 window_ms=5000"
        self.check_cache("power", "/usr/sbin/sysctl -n kern.nxpower", row)
        decode = live["hardware_report"]
        for other in (row.replace(b"idle", b"offline").replace(b"5000", b"0"),
                      b"power=expired gen=0 field=1 blocked=01 err=0 window_ms=1500",
                      b"power=failed gen=25 field=8 blocked=81 err=5 window_ms=4999",
                      b"power=pending gen=0 field=7 blocked=bf err=0 window_ms=0",
                      b"power=running gen=4294967295 field=6 blocked=df err=0 window_ms=0"):
            self.assertEqual(decode(other+b"\n", "power"), other.decode())
        ready = "power=ready gen=4 field={} blocked=00 raw={} age_ms=3999 window_ms=250"
        for n, raw, value in ((1, -155, "usb_temp_c=-1.6"), (1, -4, "usb_temp_c=0.0"),
                              (1, 2865, "usb_temp_c=28.7"), (2, 0, "cycles=0"),
                              (3, 401, "pmic_raw=401"), (4, -1, "smb1_raw=-1"),
                              (5, 238, "smb2_raw=238"), (6, -9, "series_delta_raw=-9"),
                              (7, 2, "usb_present=1"), (7, 0, "usb_present=0"), (8, 9, "usb_type_raw=9")):
            msg = ready.format(n, raw)
            self.assertEqual(decode(msg.encode()+b"\n", "power"), msg+" "+value)
        base = ready.format(1, -155).encode()
        bad = [base.replace(a, b) for a,b in (
            (b"gen=4", b"gen=0"), (b"gen=4", b"gen=4294967296"), (b"blocked=00", b"blocked=01"),
            (b"3999", b"4000"), (b"250", b"5001"), (b"ready", b"failed"), (b"field=1", b"field=0"),
            (b"00", b"AA"), (b"raw=-155", b"raw=-0"), (b"gen=4", b"gen=04"))]
        bad += [ready.format(f,x).encode() for f,x in ((2,-1),(7,-2),(8,-3),(3,-2147483648),(4,2147483647))]
        for sample in bad + [base + b"\nsecret", base + b"\n\n", row.replace(b"err=0",b"err=1"),
                             row.replace(b"idle",b"offline"), row.replace(b"idle",b"pending"),
                             b"power=failed gen=1 field=7 blocked=20 err=3 window_ms=0",
                             b"power=failed gen=1 field=7 blocked=40 err=0 window_ms=0",
                             b"power=running gen=2 field=2 blocked=00 err=0 window_ms=50"]:
            with self.assertRaisesRegex(ValueError, "^Unexpected power sensor report. Raw output withheld.$"):
                decode(sample, "power")

    def test_pmic_alarms_and_limits(self):
        row = (b"PMALARM page=10a st=2 rev=02/00 ctl=80 status=20 stage=1 cfg=30/50/70 trip_mc=110000/130000/150000"
               b" page=70a st=2 rev=01/00 ctl=80 status=70 stage=3 cfg=03 trip_mc=105000/125000/155000"
               b" page=70c st=2 rev=01/01 ctl=80 status=01 stage=1 cfg=04/08 trip_mc=125000/na/160000 applied=0")
        self.check_cache("alarms", "/usr/sbin/sysctl -n kern.nxalarms", row)
        for ok in [row.replace(b"30/50/70 trip_mc=110000/130000/150000", b"40/50/70 trip_mc=na"),
                   b"PMALARM page=10a st=-1 page=70a st=0 page=70c st=0 applied=0",
                   b"PMALARM page=10a st=-2 page=70a st=-3 page=70c st=0 applied=0",
                   b"PMALARM page=10a st=1 rev=02/00 ctl=00 page=70a st=-4 page=70c st=-5 applied=0"]:
            self.assertEqual(live["hardware_report"](ok+b"\n","alarms"),ok.decode())
        for bad in [row+b"\nbad", row[:-1], row.replace(b"10a",b"70a"), row.replace(b"stage=1",b"stage=2"),
                    row.replace(b"st=2",b"st=1"), row.replace(b"st=2",b"st=0"), row.replace(b"80 status",b"00 status"),
                    row.replace(b"30/50/70",b"30/50"), row.replace(b"30/50/70",b"ff/50/70"),
                    row.replace(b"110000",b"110"), row.replace(b"155000",b"160000"), row.replace(b"125000/na",b"125000/0"),
                    row.replace(b"status=01",b"status=ff"), row.replace(b"cfg=04/08",b"cfg=00/08"),
                    b"PMALARM page=10a st=-3 page=70a st=-4 page=70c st=0 applied=0"]:
            with self.assertRaisesRegex(ValueError, "^Unexpected thermal alarm report. Raw output withheld.$"):
                live["hardware_report"](bad, "alarms")

    def test_pmic_alarm_bus_failures(self):
        row = b"PMALARM page=10a st=-2 page=70a st=-2 page=70c st=-4 fail=70c/46/1 bus=05 applied=0"
        for ok in (row, row.replace(b"70c/46/1", b"701/04/2"),
                   row.replace(b"-4 fail=70c/46/1 bus=05", b"-3 fail=70c/10/2 bus=0e"),
                   row.replace(b"10a st=-2", b"10a st=-4 fail=101/05/1 bus=03")):
            self.assertEqual(live["hardware_report"](ok, "alarms"), ok.decode())
        for old, new in ((b"-4", b"-2"), (b"-4", b"-3"), (b"/1 ", b"/0 "), (b"05 ", b"01 "),
                         (b"05 ", b"08 "), (b"70c/", b"701/"), (b"70c/", b"70a/"),
                         (b"46/", b"48/"), (b"46/", b"08/"), (b"46/", b"ff/")):
            with self.assertRaisesRegex(ValueError, "Unexpected thermal alarm"):
                live["hardware_report"](row.replace(old, new), "alarms")

    def test_bcl_recomputes_monitor_values(self):
        row = b"BCL st=2 rev=04/02 ctl=80 cap=01 v=50/50 i=fa/fa mon_mv=3986 mon_ma=-562 applied=0"
        self.check_cache("bcl", "/usr/sbin/sysctl -n kern.nxbcl", row)
        off = b"BCL st=1 rev=04/02 ctl=00 applied=0"
        na = row.replace(b"v=50/50", b"v=00/00").replace(b"3986", b"na")
        for other in (off, na.replace(b"cap=01", b"cap=02"), row.replace(b"04/", b"03/").replace(b"-562", b"-468"),
                      na.replace(b"00/00", b"7f/7f"), na.replace(b"00/00", b"50/51"),
                      row.replace(b"fa/fa", b"01/01").replace(b"-562", b"93"),
                      *(row.replace(b"fa/fa", v).replace(b"-562", b"na") for v in (b"00/00", b"ff/ff", b"fa/f9")),
                      *(b"BCL st=-" + v + b" applied=0" for v in
                        (b"1 page=000 reg=00", b"2 page=747 reg=00", b"3 page=701 reg=05", b"4 page=747 reg=86",
                         b"5 page=747 reg=04", b"6 page=747 reg=0e", b"7 page=701 reg=00", b"8 page=000 reg=00"))):
            self.assertEqual(live["hardware_report"](other+b"\n", "bcl"), other.decode())
        for bad in (row+b"\nextra", row+b"\n\n", row[:-1]+b"1", off.replace(b"ctl=00", b"ctl=80"),
                    row.replace(b"st=2", b"st=1"), row.replace(b"04/", b"00/"), row.replace(b"04/", b"03/"),
                    row.replace(b"/02", b"/ff"), row.replace(b"80", b"ff"), row.replace(b"80", b"00"),
                    row.replace(b"cap=01", b"cap=02"), row.replace(b"cap=01", b"cap=ff"),
                    row.replace(b"3986", b"3987"), row.replace(b"-562", b"-563"), row.replace(b"-562", b"-0562"),
                    row.replace(b"50/50", b"50/51"), row.replace(b"fa/fa", b"ff/ff"), row.replace(b"fa/fa", b"00/00"),
                    b"BCL st=-3 page=701 reg=86 applied=0", b"BCL st=-6 page=747 reg=76 applied=0",
                    b"BCL st=-2 page=147 reg=00 applied=0", b"BCL st=-7 page=000 reg=00 applied=0"):
            with self.assertRaisesRegex(ValueError, "Raw output withheld"):
                live["hardware_report"](bad, "bcl")

    def test_adc_only_observes_status(self):
        row = (b"ADC st=2 pmk=514a sdam=2e07 owner=5 bank0=01/00/00/00/00/00 "
               b"bank1=00/01/86/01/00/00 flags=0/f applied=0")
        self.check_cache("adc", "/usr/sbin/sysctl -n kern.nxadc", row)
        for state, page, reg in ((1, 0, 0), (2, 0x90, 0), (3, 1, 5), (4, 0x91, 0xe5),
                                 (5, 1, 4), (6, 0x90, 0x46), (7, 0x91, 0), (8, 0, 0)):
            msg = f"ADC st=-{state} page={page:03x} reg={reg:02x} applied=0"
            self.assertEqual(live["hardware_report"](msg.encode()+b"\n", "adc"), msg)
        for bad in (row + b"\nprivate", row + b"\n\n", row[:-1], row[:-1] + b"1", b"x"*161,
                    row.replace(b"514a", b"5147"), row.replace(b"2e07", b"2eff"), row.replace(b"2e", b"2E"),
                    row.replace(b"owner=5", b"owner=8"), row.replace(b"0/f", b"0/7"), row.replace(b"86", b"ff"),
                    row.replace(b"86", b"80"), row.replace(b"bank1", b"bank0"), row.replace(b"0/f", b"1/f"),
                    *(b"ADC st=-" + part + b" applied=0" for part in
                      (b"1 page=001 reg=00", b"2 page=000 reg=00", b"2 page=090 reg=04",
                       b"3 page=001 reg=45", b"4 page=091 reg=5c", b"5 page=090 reg=46",
                       b"6 page=091 reg=00", b"7 page=092 reg=00", b"8 page=000 reg=04"))):
            with self.assertRaisesRegex(ValueError, "Raw output withheld"):
                live["hardware_report"](bad, "adc")

    def test_cached_pin_roles(self):
        accessory = (b"ACCESSORY st=stable gpio62=00000000 gpio63=00000000 gpio9=00000801 gpio61=00000200 "
                     b"gpio8=00000000 gpio60=00000200 gpio14=00000200 applied=0")
        audio = b"AUDIO st=stable cfg=241/200/000/283/081 level=1/0/1/1/0 applied=0"
        dp = (b"DPSW st=stable cfg11=00000000 cfg90=00000200 cfg91=00001a03 in11=1 en_latch=1 "
              b"mode_latch=0 aux_latch=isolated applied=0")
        buses = (b"BUSES st=stable cfg=00001807/00000007/00000807/00002007/00003807/00000007/00000007/00000003 "
                 b"votes=3ff off=100 mux=5 gates=b applied=0")
        for wrong in (buses.replace(b"00000003", b"ffffffff"), buses.replace(b"00000807", b"00001807"),
                      buses.replace(b"3ff", b"7ff"), buses.replace(b"3ff", b"3df"), buses.replace(b"off=100", b"off=000"),
                      buses.replace(b"mux=5", b"mux=f"), buses.replace(b"gates=b", b"gates=3")):
            with self.assertRaises(ValueError):
                live["hardware_report"](wrong, "buses")
        for mode, row in (("accessory", accessory), ("audio", audio), ("dpsw", dp), ("buses", buses)):
            self.check_cache(mode, "/usr/sbin/sysctl -n kern.nx" + mode, row)
            for bad in (row + b"\nprivate", row + b"\n\n", row[:-1], row[:-1] + b"1", b"x"*257):
                with self.assertRaisesRegex(ValueError, "Raw output withheld"):
                    live["hardware_report"](bad, mode)
        legacy = b"AUDIO st=changed cfg=241/200/000/283/081 level=na/na/na/na/na applied=0"
        self.assertEqual(live["hardware_report"](legacy, "audio"), "AUDIO st=changed applied=0")
        for wrong in (audio.replace(b"241", b"041"), audio.replace(b"241", b"ffffffff"),
                      audio.replace(b"241", b"a41"), audio.replace(b"241", b"0241"),
                      audio.replace(b"241", b"2241"), audio.replace(b"stable", b"config"),
                      legacy.replace(b"na/", b"1/", 1)):
            with self.assertRaisesRegex(ValueError, "Raw output withheld"):
                live["hardware_report"](wrong, "audio")
        for wrong in (accessory.replace(b"gpio9", b"gpio8"), accessory.replace(b"00000801", b"ffffffff"),
                      b"ACCESSORY st=changed gpio=17 before=00000000 after=00000001 applied=0",
                      b"ACCESSORY st=changed gpio=14 before=00000001 after=00000001 applied=0"):
            with self.assertRaisesRegex(ValueError, "Raw output withheld"):
                live["hardware_report"](wrong, "accessory")
        for wrong in (dp.replace(b"isolated", b"normal"), dp.replace(b"stable", b"partial"),
                      dp.replace(b"00000000", b"00000200"), dp.replace(b"en_latch=1", b"en_latch=na"),
                      dp.replace(b"00001a03", b"ffffffff"), dp.replace(b"en_latch=1", b"en_latch=0")):
            with self.assertRaisesRegex(ValueError, "Raw output withheld"):
                live["hardware_report"](wrong, "dpsw")
        partial = dp.replace(b"stable", b"partial").replace(b"00001a03", b"00000800").replace(
            b"mode_latch=0", b"mode_latch=na")
        self.assertEqual(live["hardware_report"](partial, "dpsw"), partial.decode())
        original = (b"DPSW st=partial cfg11=00000001 cfg90=00000001 cfg91=00000001 in11=0 "
                    b"en_latch=na mode_latch=na aux_latch=unknown applied=0")
        self.assertEqual(live["hardware_report"](original, "dpsw"), original.decode())
        for v in range(8):
            pads = f"pad90={v>>1&1} pad91={v&1} applied=0".encode()
            row = original.replace(b"in11=0", b"in11=1" if v&4 else b"in11=0").replace(b"applied=0", pads)
            self.check_cache("dpsw", "/usr/sbin/sysctl -n kern.nxdpsw", row)
            for wrong in (dp.replace(b"applied=0", pads), row.replace(b"unknown", b"reverse"),
                          row.replace(b"cfg91=00000001", b"cfg91=00000801"),
                          row.replace(b"en_latch=na", b"en_latch=1"),
                          row.replace(b"pad91=", b"pad90="), row.replace(b"pad90=", b"pad90=1"),
                          row.replace(b"applied=0", b"applied=1")):
                with self.assertRaisesRegex(ValueError, "Raw output withheld"):
                    live["hardware_report"](wrong, "dpsw")

    def test_fan_telemetry(self):
        prefix = b"FAN st=egpio cfg=00000801 end=00000801 level=na pwm_en=1 rpm=na"
        timer = b" lpg=2 kind=130b duty_bp=1905 period_ns=39375 timer_match=1 enable=84 timing=03/22/000c"
        route = b" pmgpio9=2 subtype=12 ctrl=01/00/05/00/82/01/80 func1=1 route_match=1"
        rail = b" l16b=2 ldo_sub=91 status=80 en_ctl=80 request_mv=2800 ready=1 shared=1 applied=0"
        row = prefix + timer + route + rail
        self.check_cache("fan", "/usr/sbin/sysctl -n kern.nxfan", row)
        for old, new in ((b"egpio", b"ok"), (b"end=00000801", b"end=000001c3"), (b"level=na", b"level=0"),
                         (b"pwm_en=1", b"pwm_en=0"), (b"rpm=na", b"rpm=12000"), (b"130b", b"130c"),
                         (b"1905", b"1904"), (b"39375", b"39376"), (b"timer_match=1", b"timer_match=2"),
                         (b"enable=84", b"enable=80"), (b"03/22", b"00/22"), (b"000c", b"0040"),
                         (b"82/01", b"02/01"), (b"/05/", b"/ff/"), (b"func1=1", b"func1=0"),
                         (b"ldo_sub=91", b"ldo_sub=95"), (b"en_ctl=80", b"en_ctl=00"), (b"2800", b"2801"),
                         (b"2800", b"0"), (b"ready=1", b"ready=na"), (b"status=80", b"status=e0"),
                         (b"shared=1", b"shared=0"), (b"applied=0", b"applied=1"), (route, b""), (rail,b""),
                         (timer, b""), (b"lpg=2", b"lpg=2\nother")):
            with self.subTest(old=old), self.assertRaisesRegex(ValueError, "Raw output withheld"):
                live["hardware_report"](row.replace(old,new), "fan")

    def test_pdc_read_failures(self):
        partial = b"PDC6 version=30000 type_bits=4 enable_bit=0 wdog=60 spi_level=na spi_error=map applied=0"
        main = b"PDC6 error=pdc_map wdog=60 applied=0"
        for data in (partial, partial.replace(b"map", b"ones"),
                     *(main.replace(b"pdc_map", e) for e in
                       (b"pdc_map", b"version_ones", b"config_ones", b"bank_ones", b"reserved"))):
            self.assertEqual(live["hardware_report"](data + b"\n", "pdc"), data.decode())
        for data in (main.replace(b"pdc_map", b"map"), main.replace(b"60", b"61"),
                     partial.replace(b"30000", b"30200"), partial.replace(b"na ", b"1 "),
                     partial.replace(b"map ", b"ones v30_reset=1 "), partial.replace(b"map", b"raw"),
                     partial.replace(b"applied=0", b"applied=1"), partial + b"\nextra"):
            with self.assertRaisesRegex(ValueError, "Unexpected PDC6"):
                live["hardware_report"](data, "pdc")

    def test_bcl_observed_identity(self):
        row = b"BCL st=-5 page=747 reg=04 observed=ab12 applied=0"
        for data in (row, row.replace(b"04 observed=ab12", b"05 observed=0d10")):
            self.assertEqual(live["hardware_report"](data, "bcl"), data.decode())
        for bad in (row.replace(b"747", b"701"), row.replace(b"-5", b"-6"),
                    row.replace(b"04 ", b"05 "), row.replace(b"04 observed=ab", b"05 observed=0d"),
                    *(row.replace(b"ab12", v) for v in (b"0d13", b"AB12", b"00ab", b"ffab", b"ab00", b"abff"))):
            with self.assertRaisesRegex(ValueError, "Unexpected BCL"):
                live["hardware_report"](bad, "bcl")

    def test_bcl_board_revision_is_still_an_identity_rejection(self):
        old = b"BCL st=-5 page=747 reg=04 observed=0902 applied=0"
        row = old.replace(b" applied", b" rev=04/01 param=05/00 applied")
        early = row.replace(b"04/01 param=05/00", b"03/00 param=na")
        for data in (old, row, early, b"BCL st=-6 page=747 reg=0f applied=0",
                     b"BCL st=-3 page=747 reg=0f applied=0"):
            self.assertEqual(live["hardware_report"](data+b"\n", "bcl"), data.decode())
        for before, after in ((b"0902", b"0908"), (b"0902", b"0d12"), (b"747", b"147"),
                              (b"reg=04", b"reg=05"), (b"st=-5", b"st=2"),
                              (b"04/01", b"00/01"), (b"04/01", b"ff/01"),
                              (b"04/01", b"03/00"), (b"04/01", b"04/ff"),
                              (b"05/00", b"na"), (b"05/00", b"ff/00"), (b"05/00", b"00/ff"),
                              (b" applied", b" mon_ma=0 applied"), (b"applied=0", b"applied=1")):
            with self.assertRaisesRegex(ValueError, "Unexpected BCL"):
                live["hardware_report"](row.replace(before, after), "bcl")

    def test_bcl_enabled_bit_is_only_valid_on_observed_board(self):
        old = b"BCL st=-5 page=747 reg=04 observed=0902 rev=04/02 param=47/00 applied=0"
        new = old.replace(b" applied", b" monitor_en=1 applied")
        for data in (old, new, new.replace(b"en=1", b"en=0")):
            self.assertEqual(live["hardware_report"](data + b"\n", "bcl"), data.decode())
        for before, after in ((b"47/00", b"47/01"), (b"47/00", b"05/00"), (b"04/02", b"04/01"),
                              (b"04/02", b"05/02"), (b"0902", b"0d12"), (b"747", b"701"),
                              (b"en=1", b"en=2"), (b"en=1", b"en=01"), (b"en=1", b"en=1 mon_mv=1"),
                              (b"en=1", b"en=1 monitor_en=0"), (b"applied=0", b"applied=1")):
            with self.assertRaisesRegex(ValueError, "Unexpected BCL"):
                live["hardware_report"](new.replace(before, after), "bcl")

    def test_uart14_clock_snapshot(self):
        prefix = b"bt: state=done transport=2 files=46 check=0 errno=0 radio=untouched "
        pins = (b"pins=stable cfg76=00001804 cfg77=00001805 cfg78=00000007 cfg79=00000004"
                b" cfg81=00000200 egpio=00 claimed=03 unknown=00 irq493=60 ")
        clk = b"gcc=stable votes=40f off=010 pll=1 dfs=0 update=0 source=7372800"
        row = prefix + pins + clk
        self.check_cache("bt", "/usr/sbin/sysctl -n kern.nxbt", row)
        active = row + b" cfg=002601 hwcg=3"
        parked = prefix + pins + b"gcc=stable votes=000 off=412 pll=1 dfs=0 update=0 source=19200000 cfg=000001 hwcg=0"
        for cfg in (b"000000", b"100000", b"100001"):
            nominal = parked.replace(b"cfg=000001", b"cfg=" + cfg).replace(b"hwcg=0", b"hwcg=1")
            for data in (nominal, nominal.replace(b"19200000", b"0")):
                self.assertEqual(live["hardware_report"](data, "bt"), data.decode())
            for bad in (nominal.replace(b"dfs=0", b"dfs=1"), nominal.replace(b"update=0", b"update=1"),
                        nominal.replace(b"19200000", b"7372800"), nominal.replace(b"19200000", b"51200000")):
                with self.assertRaisesRegex(ValueError, "Unexpected UART14"):
                    live["hardware_report"](bad, "bt")
        for data in (active, active.replace(b"7372800", b"51200000"), parked,
                     parked.replace(b"19200000", b"0").replace(b"dfs=0", b"dfs=1"),
                     active.replace(b"7372800", b"0")):
            self.assertEqual(live["hardware_report"](data, "bt"), data.decode())
        for bad in (active.replace(b"002601", b"000001"), active.replace(b" hwcg=3", b""),
                    parked.replace(b"19200000", b"0"), parked.replace(b"000001", b"100002"),
                    active.replace(b"002601", b"102601"), parked.replace(b"000001", b"100100"),
                    parked.replace(b"dfs=0", b"dfs=1"), parked.replace(b"hwcg=0", b"hwcg=4"),
                    active.replace(b"7372800", b"0").replace(b"002601", b"400001")):
            with self.assertRaisesRegex(ValueError, "Unexpected UART14"):
                live["hardware_report"](bad, "bt")
        for data in (b"bt: state=running radio=untouched", prefix + b"pins=invalid irq493=na gcc=skipped",
                     prefix + pins + b"gcc=changed",
                     prefix.replace(b"46 check=0 errno=0", b"1 check=5 errno=5") + b"pins=skipped irq493=na gcc=skipped",
                     row.replace(b"cfg77=00001805", b"cfg77=00000805").replace(b"00 claimed=03", b"02 claimed=01")
                        .replace(clk, b"gcc=skipped")):
            self.assertEqual(live["hardware_report"](data, "bt"), data.decode())
        for old, new in ((b"files=46", b"files=45"), (b"errno=0", b"errno=6"), (b"transport=2", b"transport=0"),
                         (b"pins=stable", b"pins=invalid"), (b"00001805", b"00000805"), (b"claimed=03", b"claimed=02"),
                         (b"irq493=60", b"irq493=na"), (b"irq493=60", b"irq493=61"), (b"votes=40f", b"votes=42f"),
                         (b"off=010", b"off=111"), (b"dfs=0", b"dfs=1"), (b"update=0", b"update=1"),
                         (b"source=7372800", b"source=19200000"), (b"gcc=stable", b"gcc=skipped"),
                         (b"pll=1", b"pll=1\nextra")):
            with self.subTest(old=old), self.assertRaisesRegex(ValueError, "Raw output withheld"):
                live["hardware_report"](row.replace(old,new), "bt")

    def test_sensor_link_separates_domain_and_qrtr_advertisement(self):
        # d0eb069, after the domain listeners closed. No service 0x190.
        status = (b"qrtr: st=3 rx=22 data=10 bad=0 tx=11 ref=0 req=7 ans=7 "
                  b"node=5 svc=11 up=1 dn=0 unrt=0 last=740f")
        entries = b"301:1 42:4a01 2b:1402 f:2001 f:2101 f:2201 f:2301 33:501 33:901 33:c01 18:101"
        board = b"pdr=1 sensor=expired audio=expired error=0/0 closed=1/1 window_ms=0"
        meta = b"sensors=offline sent=0 err=0 window_ms=0"
        def snapshot(items=entries, header=status, domain=board, client=meta):
            group = header + (b"\nqrtr-svc: " + items if items else b"")
            return b"\n".join((group, domain, client, group))
        report = lambda data: live["hardware_report"](data, "sensor-link")
        query = live["HARDWARE_QUERIES"]["sensor-link"]
        self.assertNotIn("-w", query)
        self.assertNotIn("_query", query)
        self.check_cache("sensor-link", query, snapshot(), "qrtr=3 services=11 ssc400=not-listed "
                         "sensor_pd=expired audio_pd=expired sensors=offline")
        up = board.replace(b"expired", b"up")
        self.assertIn("ssc400=not-listed sensor_pd=up audio_pd=up", report(snapshot(domain=up)))
        idle = b"sensors=idle sent=0 err=0 window_ms=4120"
        ssc = entries.replace(b"301:1", b"190:201")
        self.assertIn("ssc400=advertised-v1", report(snapshot(ssc, client=idle)))
        self.assertIn("ssc400=other-version", report(snapshot(ssc.replace(b"190:201", b"190:2"))))
        self.assertIn("ssc400=ambiguous", report(snapshot(ssc.replace(b"18:101", b"190:1"))))
        self.assertIn("ssc400=incomplete", report(snapshot(header=status.replace(b"svc=11", b"svc=12"))))
        clipped = (entries + b" 12345678:12345678")[:95]
        self.assertEqual(len(clipped), 95)
        self.assertIn("ssc400=incomplete", report(snapshot(clipped, status.replace(b"svc=11", b"svc=12"))))
        off = status.replace(b"st=3", b"st=1").replace(b"svc=11", b"svc=0").replace(b"node=5", b"node=-1")
        self.assertIn("ssc400=offline", report(snapshot(b"", off)))
        self.assertIn("ssc400=not-listed", report(snapshot().replace(b"rx=22", b"rx=21", 1)))
        for bad in (snapshot().replace(entries, ssc, 1), snapshot().replace(b"rx=22", b"rx=23", 1),
                    snapshot().replace(b"dn=0", b"dn=1", 1), snapshot().replace(b"node=5", b"node=4", 1),
                    snapshot(entries + b" private"), snapshot(entries.replace(b"f:2001", b"f:")),
                    snapshot(header=status.replace(b"svc=11", b"svc=10")),
                    snapshot(domain=up.replace(b"closed=1", b"closed=0")),
                    snapshot(client=meta.replace(b"sent=0", b"sent=1")), snapshot()+b"\nprivate",
                    snapshot().replace(b"st=3", b"st=4"), snapshot()[:15]):
            with self.assertRaisesRegex(ValueError, "Raw output withheld"):
                report(bad)

    def test_sensor_inherited_routes(self):
        row = (b"rpc=early passes=4 active=0007 inactive=0038 bypass=01c0 fault=0e00 multiple=7000 "
               b"staged=0001 wide=0040 peer=0008 same_cb=01 partial=1 applied=0")
        self.check_cache("sensor-routes", "/usr/sbin/sysctl -n kern.nxrpc", row)
        self.assertEqual(live["hardware_report"](b"rpc=uncertain applied=0\n", "sensor-routes"),
                         "rpc=uncertain applied=0")
        for old,new in ((b"passes=4",b"passes=3"), (b"active=0007",b"active=0003"),
                        (b"active=0007",b"active=8007"), (b"active=0007",b"active=000f"),
                        (b"bypass=01c0",b"bypass=0180"), (b"partial=1",b"partial=0"),
                        (b"peer=0008",b"peer=0040"), (b"same_cb=01",b"same_cb=02"),
                        (b"fault=0e00",b"fault=1e00"), (b"applied=0",b"applied=1"),
                        (b"partial=1",b"partial=1\nextra")):
            with self.subTest(old=old), self.assertRaisesRegex(ValueError, "Raw output withheld"):
                live["hardware_report"](row.replace(old,new), "sensor-routes")

    def test_sensor_metadata(self):
        query = "/usr/sbin/sysctl -n kern.nxsensors"
        row = (b"sensors=ready sent=11 err=0 window_ms=0 done=3f present=1f available=1d"
               b" physical=1f primary=1f stream=1c change=03 hlos_bad=02 dri_known=03 dri=02"
               b" eligible=1d models=stk3,stk3,icm4,icm4,ak09,unknown age_ms=29999")
        self.check_cache("sensors", query, row)
        self.check_cache("sensors", query, row+b" round=16")
        for bad in (b" round=0", b" round=01", b" round=17", b" round=16 extra"):
            with self.assertRaises(ValueError):
                live["hardware_report"](row+bad, "sensors")
        for state, sent, code, window in (("offline", 0, 0, 0), ("idle", 0, 0, 5000), ("pending", 0, 0, 0),
                                          ("running", 1, 0, 0), ("expired", 12, 0, 0), ("failed", 2, 7, 0),
                                          ("domain", 0, 0, 0), ("failed", 0, 8, 0),
                                          ("registry", 0, 0, 0), ("missing", 0, 0, 0), ("missing", 0, 0, 4000),
                                          ("renew", 6, 0, 0), ("renew", 12, 0, 5000)):
            data = f"sensors={state} sent={sent} err={code} window_ms={window}".encode()
            self.assertEqual(live["hardware_report"](data, "sensors"), data.decode())
        bad = [row + b"\nextra", row[:row.index(b" done")], b"sensors=idle sent=0 err=0 window_ms=5001",
               b"sensors=failed sent=1 err=0 window_ms=0", b"sensors=pending sent=1 err=0 window_ms=0",
               b"sensors=renew sent=5 err=0 window_ms=1", b"sensors=renew sent=6 err=1 window_ms=5000",
               b"sensors=expired sent=6 err=0 window_ms=5000",
               b"sensors=registry sent=1 err=0 window_ms=0", b"sensors=registry sent=0 err=0 window_ms=10",
               b"sensors=missing sent=1 err=0 window_ms=5000", b"sensors=missing sent=0 err=3 window_ms=0",
               b"sensors=domain sent=1 err=0 window_ms=0", b"sensors=domain sent=0 err=0 window_ms=5000"]
        for key, values in ((b"ready", [b"running", b"expired"]), (b"sent=11", [b"sent=12", b"sent=13"]),
                            (b"done=3f", [b"done=3e"]), (b"available=1d", [b"available=3d"]),
                            (b"primary=1f", [b"primary=3f"]),
                            (b"hlos_bad=02", [b"hlos_bad=01", b"hlos_bad=20"]),
                            (b"dri_known=03", [b"dri_known=01", b"dri_known=23"]),
                            (b"dri=02", [b"dri=03", b"dri=06"]),
                            (b"eligible=1d", [b"eligible=1f", b"eligible=2d"]),
                            (b"icm4,icm4", [b"icm4,lsm6", b"stk3,stk3"]),
                            (b"stream=1c", [b"stream=3c", b"stream=1d"]), (b"err=0", [b"err=5"]),
                            (b"unknown", [b"lps2", b"uuid", b"unknown,unknown"]), (b"29999", [b"30000"])):
            bad.extend(row.replace(key, v) for v in values)
        for data in bad:
            with self.subTest(data=data), self.assertRaisesRegex(ValueError, "Raw output withheld"):
                live["hardware_report"](data, "sensors")

    def test_manual_sensor_sample(self):
        row = (b"sample=ready kind=3 tried=04 options=3b window_ms=2822 err=0 stopped=1 closed=1 uncertain=0"
               b" count=3 accuracy=3 data=-9810,0,0 axis=-x age_ms=80")
        self.check_cache("sample", "/usr/sbin/sysctl -n kern.nxsample", row)
        current = row.replace(b" err=", b" round=1 err=")
        self.check_cache("sample", "/usr/sbin/sysctl -n kern.nxsample", current)
        lost = b"sample=failed kind=3 tried=04 options=00 window_ms=0 round=1 err=9 stopped=1 closed=0 uncertain=0"
        self.check_cache("sample", "/usr/sbin/sysctl -n kern.nxsample", lost)
        for bad in (lost.replace(b"closed=0",b"closed=1"),lost.replace(b"stopped=1",b"stopped=0"),
                    lost.replace(b"options=00",b"options=01"),
                    current.replace(b"options=3b window_ms=2822",b"options=00 window_ms=0").replace(b"closed=1",b"closed=0")):
            with self.assertRaises(ValueError):
                live["hardware_report"](bad, "sample")
        for bad in (current.replace(b"round=1", b"round=0"), current.replace(b"round=1", b"round=17"),
                    current.replace(b"closed=1", b"closed=0"), current.replace(b"-9810", b"-09810")):
            with self.assertRaises(ValueError):
                live["hardware_report"](bad, "sample")
        for data in (b"sample=offline kind=0 tried=00 options=00 window_ms=0 err=0 stopped=0 closed=0 uncertain=0",
                     b"sample=pending kind=1 tried=00 options=00 window_ms=0 err=0 stopped=0 closed=0 uncertain=0",
                     b"sample=failed kind=2 tried=03 options=00 window_ms=0 err=8 stopped=0 closed=1 uncertain=1",
                     b"sample=arming kind=1 tried=01 options=00 window_ms=0 err=0 stopped=0 closed=0 uncertain=1",
                     row.replace(b"kind=3 tried=04 options=3b", b"kind=2 tried=02 options=3d")
                        .replace(b"-9810", b"1").replace(b"-x", b"na")):
            self.assertEqual(live["hardware_report"](data, "sample"), data.decode())
        bad = [row + b"\nsecret", row[:row.index(b" count")]]
        for old, values in ((b"ready", (b"expired", b"stopping")), (b"-x", (b"+x", b"-z")),
                            (b"options=3b", (b"options=3f", b"options=ff")), (b"err=0", (b"err=1",)),
                            (b"stopped=1", (b"stopped=0",)), (b"uncertain=0", (b"uncertain=1",)),
                            (b"count=3", (b"count=2", b"count=65")), (b"accuracy=3", (b"accuracy=1",)),
                            (b"-9810", (b"-1", b"-400000", b"-10000000")), (b"age_ms=80", (b"age_ms=10000",))):
            bad.extend(row.replace(old,new) for new in values)
        for data in bad:
            with self.subTest(row=data), self.assertRaisesRegex(ValueError, "Raw output withheld"):
                live["hardware_report"](data, "sample")

    def check_cache(self, mode, query, sample, expected=None):
        if expected is None:
            expected = sample.decode()
        with patch("subprocess.run") as run, patch("sys.stdout", io.StringIO()) as out:
            run.return_value.stdout = sample + b"\n"
            live["main"](["--ssh", TARGET, "--hardware", mode])
            run.assert_called_once()
            self.assertEqual(run.call_args.kwargs["input"], query.encode() + b"\n")
            self.assertEqual(run.call_args.kwargs["stderr"], subprocess.DEVNULL)
            self.assertEqual(out.getvalue(), expected + "\n")
        with patch("subprocess.run") as run, patch("sys.stdout", io.StringIO()) as out:
            run.side_effect = [subprocess.CompletedProcess([], 0, r) for r in (ROW, KEYGEN, sample)]
            args = ["--connect", TARGET, "--fingerprint", PRINT, "--hardware", mode]
            self.assertEqual(live["main"](args), 0)
            self.assertEqual(run.call_args.args[0][-3:], ["-n", TARGET, query])
            self.assertEqual(run.call_args.kwargs["stderr"], subprocess.DEVNULL)
            self.assertEqual(out.getvalue(), expected + "\n")

    def test_no_local_or_mixed_queries_or_unfiltered_output(self):
        with patch("subprocess.run") as run, patch("sys.platform", "darwin"), patch("sys.stderr", io.StringIO()):
            with self.assertRaises(ValueError):
                live["collect"](hardware="adsp")
            with self.assertRaises(SystemExit):
                live["main"](["--hardware", "adsp"])
            for kwargs in (dict(hardware="nxprobe"), dict(hardware="adsp", temperature=True),
                           dict(hardware="adsp", battery="plan"), dict(hardware="adsp", wifi=True)):
                with self.assertRaises(ValueError):
                    live["collect"](TARGET, **kwargs)
                with self.assertRaises(ValueError):
                    live["connect"](TARGET, PRINT, **kwargs)
            run.assert_not_called()
        with patch("subprocess.run") as run, patch("sys.stdout", io.StringIO()) as out:
            run.return_value.stdout = self.irq + self.drv2 + b"\nprivate"
            with self.assertRaises(SystemExit):
                live["main"](["--ssh", TARGET, "--hardware", "adsp"])
            run.assert_called_once()
            self.assertEqual(out.getvalue(), "")

    def test_adsp_gic_flags_and_drv2_priority(self):
        for irq in (self.irq, b"ADSP rsc=00 ipcc=10 wdog=40 conflict=0 unknown=7 pdc6=unchecked ",
                    b"ADSP rsc=01 ipcc=22 wdog=04 conflict=7 unknown=5 pdc6=unchecked ",
                    b"ADSP rsc=28 ipcc=00 wdog=7f conflict=5 unknown=2 pdc6=unchecked "):
            for drv2 in (self.drv2,
                         b"drv2=-6 issues=f77 irq=fffffffe/80000000 wait=a/fffffffe/1 commands=16 xo=unknown applied=0",
                         b"drv2=-6 issues=100 irq=3/1 wait=0/0/0 commands=4 xo=unknown applied=0",
                         b"drv2=-7 issues=214 irq=9/0 wait=0/0/2 commands=5 xo=unknown applied=0",
                         b"drv2=-8 issues=62 irq=3/0 wait=0/1/0 commands=6 xo=unknown applied=0",
                         b"drv2=-9 issues=c01 irq=4/0 wait=1/0/0 commands=7 xo=unknown applied=0",
                         b"drv2=-10 issues=c00 irq=4/0 wait=0/0/0 commands=9 xo=unknown applied=0",
                         b"drv2=-11 issues=800 irq=2/0 wait=0/0/0 commands=10 xo=unknown applied=0"):
                row = irq + drv2
                self.assertEqual(live["hardware_report"](row + b"\n", "adsp"), row.decode())

    def test_adsp_reject_inconsistent_irq_and_drv2_snapshots(self):
        data = self.irq + self.drv2
        bad = [b"", b"banner\n" + data, data + b"\n\n", data + b"\r\n", data + b"\xff", data + b"x" * 512]
        for key, values in (
                (b"rsc=60", [b"rsc=80", b"rsc=6", b"rsc=6A", b"rsc=61", b"rsc=40"]),
                (b"ipcc=30", [b"ipcc=34", b"ipcc=10"]), (b"wdog=20", [b"wdog=28", b"wdog=00"]),
                (b"conflict=0", [b"conflict=1", b"conflict=00"]), (b"unknown=0", [b"unknown=2"]),
                (b"pdc6=unchecked", [b"pdc6=ok"]), (b"xo=unknown", [b"xo=on"]), (b"applied=0", [b"applied=1"]),
                (b"commands=3", [b"commands=2", b"commands=17", b"commands=03"]),
                (b"drv2=2", [b"drv2=-3", b"drv2=-6", b"drv2=1", b"drv2=02"]),
                (b"issues=0", [b"issues=00", b"issues=8", b"issues=80", b"issues=100", b"issues=70"]),
                (b"irq=1/0", [b"irq=01/0", b"irq=1/1", b"irq=0/0", b"irq=5/0", b"irq=9/0"]),
                (b"wait=0/0/0", [b"wait=0/0/1", b"wait=00/0/0", b"wait=0/0/0/0"])):
            bad.extend(data.replace(key, value) for value in values)
        for fields in (b"drv2=-6 issues=300 irq=1/ffffffff wait=0/0/0",
                       b"drv2=-7 issues=600 irq=ffffffff/0 wait=0/0/0",
                       b"drv2=-9 issues=2 irq=1/0 wait=0/ffffffff/0",
                       b"drv2=-8 issues=110 irq=1/1 wait=0/0/0",
                       b"drv2=-9 issues=1 irq=1/0 wait=0/0/1",
                       b"drv2=-10 issues=400 irq=4/0 wait=0/0/0",
                       b"drv2=-6 issues=100 irq=1/8 wait=0/0/0"):
            bad.append(self.irq + fields + b" commands=3 xo=unknown applied=0")
        for row in bad:
            with self.subTest(row=row), self.assertRaisesRegex(ValueError, "Raw output withheld"):
                live["hardware_report"](row, "adsp")


class DesktopWindow(unittest.TestCase):
    sample = (
        b"nxrot v=1 service=1 open=1 ready=1 active=0 pitch=4464 format=1 offer=17 submit=17 "
        b"gpu=17 cpu=204 fail=0 close=0 expired=0 last=0x0 us=1004743 max_us=1031529\n"
        b"display off=1 validated=225 copy=221 blank=4 retired=225 transfers=225 err=0\n"
        b"uptime_us=6873311481\nllcc=1 rep=1266")
    later = sample.replace(b"6873311481", b"6875341612")
    cached = (b"\n[gpu zap] stage=6 init=0 setup=0 auth=-13 secure=0 irq=5 last=800000 seen=800000 "
              b"hangs=4 restarts=3 failed=1 board=3 step=7")

    def parse(self, second):
        return live["hardware_report"](self.sample+b"\n"+second, "desktop")

    def test_idle_is_not_a_fresh_gpu_completion(self):
        with patch("subprocess.run") as run:
            run.return_value.stdout = self.sample+b"\n"+self.later+b"\n"
            out = live["collect"](TARGET, hardware="desktop")
            command = run.call_args.kwargs["input"].decode()
        self.assertEqual(command.strip(), live["HARDWARE_QUERIES"]["desktop"])
        self.assertNotRegex(command, r"sudo|dmesg|caffeinate|sysctl -w|nxprobe|ioreg|screencapture")
        self.assertIn("window_us=2030131 panel=off", out)
        self.assertIn("latency=historical", out)
        self.assertIn("delta offer=0 submit=0 gpu=0 cpu=0", out)
        self.assertIn("visible=unknown", out)

    def test_transition_and_reprograms_are_separate(self):
        out = self.parse(self.later.replace(b"off=1", b"off=0").replace(b"gpu=17", b"gpu=18")
                         .replace(b"rep=1266", b"rep=1269").replace(b"us=1004743", b"us=2111"))
        self.assertIn("panel=transition", out)
        self.assertIn("last_us=2111 max_us=1031529 latency=updated", out)
        self.assertIn("reprograms=1269", out)
        self.assertIn("gpu=1 cpu=0", out)
        self.assertTrue(out.endswith("rep=3"))

    def test_malformed_or_nonmonotonic_read_is_withheld(self):
        for bad in (self.sample, self.later+b"\nprivate", self.later.replace(b"cpu=204", b"cpu=1"),
                    self.later.replace(b"close=0", b"close=00"), self.later.replace(b"llcc=1", b"llcc=0"),
                    self.later.replace(b"us=1004743", b"us=18446744073709551616"),
                    self.later.replace(b"off=1", b"off=2"), self.later.replace(b"err=0", b"err=-2147483649"),
                    self.later.replace(b"validated=225", b"validated=4294967296")):
            with self.assertRaisesRegex(ValueError, "^Unexpected desktop counters. Raw output withheld.$"):
                self.parse(bad)

    def test_direct_gpu_counts_are_independent_of_llcc_and_rotation(self):
        def stats(second):
            return live["hardware_report"](self.sample+self.cached+b"\n"+self.later+second, "desktop")
        out = stats(self.cached.replace(b"irq=5", b"irq=7").replace(b"board=3", b"board=4"))
        self.assertIn("visible=unknown", out)
        self.assertIn("gpu zap=6 init=0 setup=0 auth=-13 secure=0 irq=7 last=0x800000", out)
        self.assertIn("rep=0 irq=2 hangs=0 restarts=0 restart_fail=0 board=1", out)
        good = self.cached.replace(b"stage=6", b"stage=9").replace(b"auth=-13", b"auth=0")
        self.assertIn("zap=9", stats(good))
        self.assertNotIn("zap=", self.parse(self.later))
        for bad in (b"", self.cached+b" private", good.replace(b"stage=9", b"stage=10"),
                    self.cached.replace(b"stage=6", b"stage=9"), good.replace(b"secure=0", b"secure=1"),
                    self.cached.replace(b"auth=-13", b"auth=-2147483649"), self.cached.replace(b"irq=5", b"irq=3"),
                    self.cached.replace(b"last=800000", b"last=100000000"),
                    self.cached.replace(b"hangs=4", b"hangs=4294967296")):
            with self.subTest(bad=bad), self.assertRaisesRegex(ValueError, "Raw output withheld"):
                stats(bad)

    @unittest.skipUnless(SHELL, "shell required")
    def test_remote_filter_excludes_device_and_touch_details(self):
        import shlex
        fixture = self.sample.replace(b"display off", b"private contacts\nkeys private\ndisplay off")
        fixture = fixture.replace(b"uptime_us=6873311481", b"[disp clock] uptime_us=6873311481 mach_abs=12")
        fixture = fixture.replace(b"llcc=1 rep=1266", b"[gpu llcc] en=1 gpu=4 htw=3 rep=1266 private")
        query = live["HARDWARE_QUERIES"]["desktop"]
        cmd = query.replace("/usr/sbin/sysctl -n kern.nxrot kern.nxinput kern.unixnu_disp_diag",
                            "printf '%s\\n' " + shlex.quote(fixture.decode()))
        cmd = cmd.replace("/bin/sleep 2", ":").replace("/usr/bin/sed", "sed")
        actual = subprocess.check_output([SHELL, "-c", cmd])
        self.assertEqual(actual, (self.sample+b"\n")*2)
        cmd = cmd.replace(shlex.quote(fixture.decode()), shlex.quote((fixture+self.cached).decode()))
        self.assertEqual(subprocess.check_output([SHELL, "-c", cmd]), (self.sample+self.cached+b"\n")*2)


class PreviousDesktop(unittest.TestCase):
    first = b"seq=8 t=16 off=0 swap=94/93 waits=80 gpu=78/77 cpu=10 fail=0 touch=9/4 keys=17 host=0"
    second = b"seq=9 t=18 off=0 swap=94/93 waits=80 gpu=78/77 cpu=10 fail=0 touch=11/6 keys=17 host=2"
    last = b"seq=10 t=20 off=0 swap=98/98 waits=82 gpu=80/80 cpu=11 fail=0 touch=11/6 keys=20 host=5"

    def parse(self, *rows):
        return live["hardware_report"](b"\n".join(rows), "previous-desktop")

    def test_numeric_only(self):
        with patch("subprocess.run") as run:
            run.return_value.stdout = b"\n".join((self.first, self.second, self.last)) + b"\n"
            out = live["collect"](TARGET, hardware="previous-desktop")
            self.assertEqual(run.call_args.kwargs["input"], b"/usr/sbin/sysctl -n kern.nxprevdesk\n")
            self.assertEqual(run.call_count, 1)
        self.assertIn("slots=3 seq=8..10 seconds=16..20 missing=0 worker_seen=idle,running,enumerated", out)
        self.assertIn("retired=98 waits=82 offers=80 gpu=80 cpu=11 gpu_failed=0 contacts=11 sent=6 keys=20", out)
        self.assertIn("awake_intervals=2 input_intervals=2 input_without_retire=1", out)

    def test_gaps_sleep_and_rollover(self):
        self.assertIn("missing=1", self.parse(self.first, self.last))
        for b in (self.last, self.second.replace(b"off=0", b"off=1"),
                  self.second.replace(b"18", b"25"), self.second.replace(b"17", b"0")):
            self.assertIn("awake_intervals=0 input_intervals=0", self.parse(self.first, b))
        self.assertIn("awake_intervals=0", self.parse(self.first))
        all_rows = [self.first.replace(b"seq=8 t=16", f"seq={i} t={2*i}".encode()) for i in range(65)]
        self.assertIn("awake_intervals=63", self.parse(*all_rows[:64]))
        with self.assertRaises(ValueError):
            self.parse(*all_rows)

    def test_rejects_corrupt_or_reused_slots(self):
        for bad in (self.first, self.second.replace(b"seq=9", b"seq=72"), self.second.replace(b"t=18", b"t=15"),
                    self.second.replace(b"t=18", b"t=018"), self.second.replace(b"host=2", b"host=7"),
                    self.second.replace(b"keys=17", b"keys=4294967296"), self.second.replace(b"fail=0", b"fail=-1"),
                    self.second + b"\x00PRIVATE", b"[panic] PRIVATE", self.second + b"\n\n", b"PRIVATE"*3000):
            with self.assertRaisesRegex(ValueError, r"^Unexpected previous desktop counters\. Raw output withheld\.$"):
                self.parse(self.first, bad)


class EpssReports(unittest.TestCase):
    # Same layout as nx729j_tsens_host.cpp. A feedback value can differ
    # from every requested level, including after a change of voter.
    header = b"gen=4 age_ms=230 epss=complete cpu_dc=403/312/315 alarm=0/0/0 writes=0"
    d0 = b"d0=ok levels=4 top_khz=1152000 voters=1 req_khz=768000/768000 lmh_khz=960000/960000"
    d1 = b"d1=ok levels=4 top_khz=1152000 voters=4 req_khz=300000/1152000 lmh_khz=979200/979200"
    d2 = b"d2=ok levels=4 top_khz=1152000 voters=1 req_khz=768000/768000 lmh_khz=998400/998400"
    empty = b" levels=0 top_khz=0 voters=0 req_khz=0/0 lmh_khz=0/0"
    full = b" ".join((header, d0, d1, d2))

    def parse(self, data):
        return live["hardware_report"](data, "epss")

    def test_cached_only(self):
        with patch("subprocess.run") as run:
            run.return_value.stdout = self.full + b"\n"
            report = live["collect"](TARGET, hardware="epss")
            self.assertEqual(run.call_args.kwargs["input"], b"/usr/sbin/sysctl -n kern.nxepss\n")
            self.assertEqual(run.call_count, 1)
        self.assertEqual(report, self.parse(self.full))
        self.assertIn("epss=complete gen=4 cached_ms=230 alarm_zones=0 writes=0", report)
        self.assertIn("cpu=0-2 state=ok hottest=40.3C", report)
        self.assertIn("cpu=3-6 state=ok hottest=31.2C", report)
        self.assertIn("cpu=7 state=ok hottest=31.5C", report)
        self.assertIn("voters=4 req_khz=300000/1152000 lmh_khz=979200/979200", report)

    def test_partial_and_moving(self):
        moving = b"d2=moving levels=40 top_khz=3187200 voters=1 req_khz=0/0 lmh_khz=0/2956800"
        hdr = self.header.replace(b"complete", b"partial").replace(
            b"403/312/315 alarm=0/0/0", b"-400/1500/0 alarm=ffff/ffff/1ff")
        data = b" ".join((hdr, b"d0=off"+self.empty, b"d1=na"+self.empty, moving))
        out = self.parse(data)
        self.assertIn("alarm_zones=41", out)
        self.assertIn("state=off hottest=-40.0C levels=0 top_khz=na", out)
        self.assertIn("state=na hottest=150.0C", out)
        self.assertIn("state=moving hottest=0.0C", out)
        self.assertIn("req_khz=na/na lmh_khz=na/2956800", out)
        for bad in [data.replace(b"partial", b"complete"), data.replace(b"moving", b"ok"),
                    data.replace(moving, b"d2=na"+self.empty).replace(b"off", b"na"),
                    data.replace(b"req_khz=0/0", b"req_khz=0/300000"),
                    data.replace(b"d0=off levels=0", b"d0=off levels=1")]:
            with self.assertRaises(ValueError):
                self.parse(bad)

    def test_corrupt_reports_do_not_echo(self):
        for old, new in ((b"gen=4", b"gen=0"), (b"gen=4", b"gen=18446744073709551616"),
                         (b"age_ms=230", b"age_ms=18446744073709551616"), (b"403", b"1501"),
                         (b"403", b"-401"), (b"403", b"-0"), (b"complete", b"partial"),
                         (b"0/0/0", b"0/0/200"), (b"0/0/0", b"00/0/0"), (b"writes=0", b"writes=1"),
                         (b"d1=ok", b"d0=ok"), (b"d0=ok", b"d0=moving"), (b"levels=4", b"levels=41"),
                         (b"levels=4", b"levels=1"), (b"top_khz=1152000", b"top_khz=4032000"),
                         (b"voters=4", b"voters=3"), (b"voters=1", b"voters=2"),
                         (b"300000/1152000", b"1152000/300000"), (b"300000/1152000", b"300000/1160000"),
                         (b"768000/768000", b"768000/960000"), (b"300000/", b"299999/"),
                         (b"960000/960000", b"4032000/0"), (b"979200/979200", b"300000/0"),
                         (b"998400/998400", b"0/01"), (b"gen=4", b"gen=4 PRIVATE")):
            self.assertIn(old, self.full)
            with self.subTest(old=old, new=new), self.assertRaisesRegex(ValueError, "output withheld"):
                self.parse(self.full.replace(old, new, 1))
        for row in (b"", self.full + b"\n\n", self.full + b"\x00PRIVATE", self.full*3):
            with self.assertRaisesRegex(ValueError, r"^Unexpected EPSS snapshot\. Raw output withheld\.$"):
                self.parse(row)


class Temperatures(unittest.TestCase):
    full = (b"TSENS st=ok units=dC cpu=403 gpu=508 cpu0_2=403 cpu3_6=312 cpu7=315 ddr=409 "
            b"mapped=7 ready=7 valid=ffe0/20e/1fe enabled=ffe0/20e/1fe alarm=1000/0/0 v=20000000/20000000/20000000")
    partial = (b"TSENS st=partial units=dC cpu=402 gpu=na cpu0_2=402 cpu3_6=310 cpu7=na ddr=-10 "
               b"mapped=7 ready=3 valid=1fe0/206/0 enabled=ffe0/206/0 alarm=0/0/0 v=20000000/20000000/0")

    def test_snapshot_only(self):
        with patch("subprocess.run") as run:
            run.return_value.stdout = self.full
            self.assertEqual(live["collect"](TARGET, temperature=True),
                             "cached TSENS ok cpu=40.3C gpu=50.8C cpu0_2=40.3C cpu3_6=31.2C cpu7=31.5C ddr=40.9C alarm=1000/0/0")
            self.assertEqual(run.call_args.kwargs["input"], b"/usr/sbin/sysctl -n kern.nxtemp\n")
            with self.assertRaises(ValueError):
                live["collect"](TARGET, temperature=True, battery="resources")
            self.assertEqual(run.call_count, 1)
        with patch("subprocess.run") as run, patch("sys.stdout", io.StringIO()) as out:
            run.side_effect = [subprocess.CompletedProcess([], 0, reply) for reply in (ROW, KEYGEN, self.partial)]
            self.assertEqual(live["main"](["--connect", TARGET, "--fingerprint", PRINT, "--temperature"]), 0)
            self.assertEqual(run.call_args.args[0][-1], "/usr/sbin/sysctl -n kern.nxtemp")
            self.assertIn("gpu=na", out.getvalue())
            self.assertIn("ddr=-1.0C", out.getvalue())

    def test_cpu0_fan_hysteresis(self):
        parse = live["temperature_report"]
        for temp, band in [(449, "0/0"), (450, "0/1"), (479, "0/1"), (480, "1/1"),
                           (550, "1/2"), (680, "3/3"), (820, "4/5"), (850, "5/5")]:
            line = self.full.replace(b"403", b"860") + f" cpu0={temp} fan_curve={band} applied=0".encode()
            self.assertIn(f"cpu0={temp/10:.1f}C fan_curve={band} applied=0", parse(line))
        no0 = self.partial.replace(b"1fe0/206/0", b"1fe0/204/0") + b" cpu0=na fan_curve=na applied=0"
        self.assertIn("cpu0=na fan_curve=na applied=0", parse(no0))
        for bad in (no0.replace(b"cpu0=na", b"cpu0=301"), line.replace(b"applied=0", b"applied=1"),
                    line.replace(b"5/5", b"4/5"), line.replace(b"850", b"861"),
                    line.replace(b"850", b"na"), line.replace(b"5/5", b"na")):
            with self.assertRaisesRegex(ValueError, "Raw output withheld"):
                parse(bad)

    def test_reject_inconsistent_readings(self):
        for bad in [b"", self.full + b"\nprivate", self.full.replace(b"cpu=403", b"cpu=401"),
                    self.full.replace(b"gpu=508", b"gpu=1501"), self.full.replace(b"ready=7", b"ready=4"),
                    self.full.replace(b"alarm=1000", b"alarm=1001"), self.partial.replace(b"partial", b"ok"),
                    self.partial.replace(b"gpu=na", b"gpu=0"), self.partial.replace(b"ddr=-10", b"ddr=na")]:
            with self.assertRaisesRegex(ValueError, "Raw output withheld"):
                live["temperature_report"](bad)


class BatteryReports(unittest.TestCase):
    bandwidth = (b"bandwidth=preview slots=4 baseline=unknown applied=0\n"
                 b"lpass rc=0 count=4 domains=3 batches=1 max=2 commit=0d end=08\n"
                 b"scm rc=0 count=7 domains=3 batches=2 max=3 commit=64 end=44\n"
                 b"both rc=0 count=8 domains=3 batches=3 max=3 commit=a4 end=a4")
    plan = (b"cmd_db=plan xo=3 lcx=-1/1 lmx=3/4 applied=0\n"
            b"LP0=16383@0 SH0=1@0 MC0=9@2 ACV=8@9 CE0=-1@-1 SN3=-2@-1 SN0=17@0 SH1=1@1")
    inventory = (b"cmd_db=inventory xo.lvl=present lcx.lvl=present lmx.lvl=invalid "
                 b"LP0=missing SH0=present MC0=present ACV=present power=unknown pdc6=unchecked")
    sample = b"phase=6 percent=83 usb=1 details=1 status=2 uv=7829200 ua=-300500 decic=293"
    usb_input = b"usb_input=ready gen=1 uv=5000000 ua=-300500 age_ms=100 window_ms=5000"
    row = b"[adsp nxbat] boot=0000000000abcdef seq=1 t=2 st=10 err=-22 qrtr=3 " + sample

    def test_read_only_commands_in_both_login_modes(self):
        for mode, query, data, expected in (
            ("current", "/usr/sbin/sysctl -n kern.nxbat_start kern.nxbat",
             b"3\n" + self.sample, b"start=3 " + self.sample),
            ("service", "/usr/sbin/sysctl -n kern.nxbat_start kern.nxbat_publish kern.nxbat",
             b"3\n2\n" + self.sample, b"start=3 publish=2 " + self.sample),
            ("input", "/usr/sbin/sysctl -n kern.nxusbinput", self.usb_input, self.usb_input),
            ("resources", "/usr/sbin/sysctl -n kern.nxbat_db", self.inventory, self.inventory),
            ("plan", "/usr/sbin/sysctl -n kern.nxbat_plan", self.plan, self.plan),
            ("bandwidth", "/usr/sbin/sysctl -n kern.nxbat_bw", self.bandwidth, self.bandwidth),
            ("previous", "/usr/sbin/sysctl -n kern.nxprevbat", self.row,
             self.row[self.row.index(b"seq="):]),
        ):
            with patch("subprocess.run") as run:
                run.return_value.stdout = data + b"\n"
                self.assertEqual(live["collect"](TARGET, battery=mode), expected.decode())
                self.assertEqual(run.call_args.kwargs["input"], query.encode() + b"\n")
                self.assertEqual(run.call_count, 1)
            with patch("subprocess.run") as run, patch("sys.stdout", io.StringIO()) as captured:
                run.side_effect = [subprocess.CompletedProcess([], 0, reply) for reply in (ROW, KEYGEN, data)]
                args = ["--connect", TARGET, "--fingerprint", PRINT, "--battery", mode]
                self.assertEqual(live["main"](args), 0)
                self.assertEqual(run.call_args.args[0][-3:], ["-n", TARGET, query])
                self.assertEqual(captured.getvalue(), expected.decode() + "\n")

    def test_bandwidth_vcd_and_batch_layouts(self):
        report = live["battery_report"]
        for data in (
                self.bandwidth,
                self.bandwidth.split(b"\n")[0] + b"\n"
                b"lpass rc=0 count=4 domains=2 batches=1 max=3 commit=0c end=08\n"
                b"scm rc=0 count=7 domains=2 batches=2 max=4 commit=44 end=44\n"
                b"both rc=0 count=8 domains=2 batches=2 max=4 commit=88 end=88",
                self.bandwidth.split(b"\n")[0] + b"\n"
                b"lpass rc=0 count=4 domains=4 batches=1 max=1 commit=0f end=08\n"
                b"scm rc=0 count=7 domains=7 batches=2 max=1 commit=7f end=48\n"
                b"both rc=0 count=8 domains=8 batches=2 max=1 commit=ff end=88"):
            for suffix in (b"", b"\n"):
                self.assertEqual(report(data + suffix, "bandwidth"), data.decode())

    def test_bandwidth_preview_error_consistency(self):
        header, lpass, scm, both = self.bandwidth.split(b"\n")
        full = b"scm rc=0 count=7 domains=3 batches=2 max=4 commit=68 end=48"
        all_split = b"lpass rc=0 count=4 domains=4 batches=1 max=1 commit=0f end=08"

        def create(*rows):
            parts = [header]
            for name, row in zip((b"lpass", b"scm", b"both"), rows):
                parts.append(row if isinstance(row, bytes) else
                             name + b" rc=%d count=0 domains=0 batches=0 max=0 commit=00 end=00" % row)
            return b"\n".join(parts) + b"\n"

        report = live["battery_report"]
        for rows in ((-1, -1, -1), (-1, scm, -1), (-1, -2, -1), (lpass, -1, -1),
                     (lpass, -1, -2), (lpass, -2, -2), (lpass, full, -2)):
            data = create(*rows)
            self.assertEqual(report(data, "bandwidth"), data.decode().rstrip())
        for rows in ((-2, -2, -2), (-1, -1, -2), (-1, scm, both), (lpass, -2, -1),
                     (lpass, scm, -1), (lpass, scm, -2), (lpass, -1, both),
                     (all_split, -1, -2), (lpass, full, both), (all_split, scm, both),
                     (-3, -1, -1)):
            with self.subTest(rows=rows), self.assertRaisesRegex(ValueError, "Raw output withheld"):
                report(create(*rows), "bandwidth")
        for field in (b"count", b"domains", b"batches", b"max", b"commit", b"end"):
            data = create(-1, -1, -1).replace(field + b"=0", field + b"=1", 1)
            with self.assertRaisesRegex(ValueError, "Raw output withheld"):
                report(data, "bandwidth")

    def test_reject_malformed_bandwidth(self):
        data = self.bandwidth
        bad = [b"", b"banner\n" + data, data + b"\n\n", data + b"\r\n", data + b"\nprivate",
               data + b"\xff", data.rsplit(b"\n", 1)[0], data + b"x" * 16384]
        for before, after in ((b"preview", b"applied"), (b"slots=4", b"slots=8"),
                              (b"unknown", b"known"), (b"applied=0", b"applied=1"),
                              (b"scm", b"lpass"), (b"lpass", b"both"), (b"rc=0", b"rc=-1"),
                              (b"count=4", b"count=04"), (b"count=7", b"count=8"),
                              (b"domains=3", b"domains=4"), (b"batches=3", b"batches=2"),
                              (b"max=2", b"max=3"), (b"0d", b"0D"), (b"0d", b"1d"),
                              (b"0d", b"05"), (b"0d", b"d"), (b"end=44", b"end=64"),
                              (b"commit=a4", b"commit=c1"), (b"end=a4", b"end=84")):
            bad.append(data.replace(before, after, 1))
        for malformed in bad:
            with self.subTest(data=malformed[:239]), self.assertRaisesRegex(ValueError, "Raw output withheld"):
                live["battery_report"](malformed, "bandwidth")

    def test_bandwidth_remote_only_and_no_fallback(self):
        with patch("subprocess.run") as run, patch("sys.platform", "darwin"), patch("sys.stderr", io.StringIO()):
            with self.assertRaises(ValueError):
                live["collect"](battery="bandwidth")
            with self.assertRaises(SystemExit):
                live["main"](["--battery", "bandwidth"])
            run.assert_not_called()
        with patch("subprocess.run") as run, patch("sys.stdout", io.StringIO()) as out:
            run.return_value.stdout = self.bandwidth + b"\nprivate"
            with self.assertRaises(SystemExit):
                live["main"](["--ssh", TARGET, "--battery", "bandwidth"])
            run.assert_called_once()
            self.assertEqual(run.call_args.kwargs["input"], b"/usr/sbin/sysctl -n kern.nxbat_bw\n")
            self.assertEqual(run.call_args.kwargs["stderr"], subprocess.DEVNULL)
            self.assertEqual(out.getvalue(), "")

    def test_bcm_reason_and_clock_domain_labels(self):
        plan = self.plan.replace(b"applied=0", b"applied=0 bcm=70071200").replace(
            b"16383@0", b"16383@255").replace(b"8@9", b"8@10")
        report = live["battery_report"]
        self.assertEqual(report(plan, "plan"), plan.decode())
        for before, after in ((b"255", b"256"), (b"255", b"09"), (b"10", b"9"),
                              (b"70071200", b"70072100"), (b"70071200", b"00071200"),
                              (b"70071200", b"7007120"), (b"70071200", b"70070200")):
            with self.assertRaises(ValueError):
                report(plan.replace(before, after), "plan")

    def test_nx729j_sparse_adsp_domains(self):
        report = live["battery_report"]
        plan = (b"cmd_db=plan xo=3 lcx=7/7 lmx=4/4 applied=0 bcm=00000000\n"
                b"LP0=16383@10 SH0=16383@1 MC0=16383@0 ACV=8@12 CE0=16383@6 SN3=16383@3 SN0=16383@3 SH1=1@1")
        for reasons in (b"00000000", b"70070000"):
            row = plan.replace(b"00000000", reasons)
            self.assertEqual(report(row, "plan"), row.decode())
        for i in range(8):
            cells = plan.split(b"\n")[1].split()
            cells[i] = cells[i].partition(b"@")[0] + b"@11"
            with self.assertRaises(ValueError):
                report(plan.split(b"\n")[0] + b"\n" + b" ".join(cells), "plan")
        for bad in (b"70000000", b"00070000"):
            with self.assertRaises(ValueError):
                report(plan.replace(b"00000000", bad), "plan")

    def test_reject_bad_vote_plan(self):
        for before, after in ((b"xo=3", b"xo=4"), (b"3/4", b"5/4"), (b"3/4", b"3/-1"),
                              (b"3/4", b"4/16"), (b"applied=0", b"applied=1"), (b"16383", b"16384"),
                              (b"-1@-1", b"-1@0"), (b"8@9", b"8@10"), (b"8@9", b"1@9"),
                              (b"SH1=1", b"SH1=8"), (b"CE0", b"LP0"), (b"@1", b"@1\nprivate")):
            with self.assertRaisesRegex(ValueError, "Raw output withheld"):
                live["battery_report"](self.plan.replace(before, after), "plan")

    def test_usb_input_cache_limits_and_states(self):
        reports = [
            b"usb_input=ready gen=4294967295 uv=2147483646 ua=-2147483647 age_ms=3999 window_ms=0",
            b"usb_input=ready gen=1 uv=0 ua=2147483646 age_ms=0 window_ms=5000",
            b"usb_input=ready gen=1 uv=0 ua=0 age_ms=0 window_ms=0",
        ]
        for phase in ("offline", "idle", "pending", "running", "expired", "failed"):
            for gen in (0, 1, 4294967295):
                if not gen and phase in ("running", "expired"):
                    continue
                for error in (range(1, 5) if phase == "failed" else (0,)):
                    reports.append(f"usb_input={phase} gen={gen} err={error} window_ms=5000".encode())
        for row in reports:
            for suffix in (b"", b"\n"):
                self.assertEqual(live["battery_report"](row + suffix, "input"), row.decode())

    def test_reject_corrupt_or_stale_usb_input(self):
        bad = [b"", self.usb_input + b"\n\n", self.usb_input + b"\r\n", b"banner\n" + self.usb_input,
               self.usb_input + b"\nprivate", self.usb_input + b" gen=2", self.usb_input + b"\xff",
               self.usb_input.replace(b"ready", b"expired")]
        for key, variants in (
            (b"gen=1", ("0", "-1", "01", "4294967296")),
            (b"uv=5000000", ("-1", "01", "2147483647", "2147483648")),
            (b"ua=-300500", ("+1", "-0", "01", "-01", "-2147483648", "2147483647", "2147483648")),
            (b"age_ms=100", ("-1", "00", "4000", "9999")),
            (b"window_ms=5000", ("-1", "01", "5001", "10000")),
        ):
            bad.extend(self.usb_input.replace(key, key.partition(b"=")[0] + b"=" + v.encode()) for v in variants)
        for fields in ("failed gen=1 err=0", "failed gen=1 err=5", "failed gen=4294967296 err=2",
                       "idle gen=1 err=1", "running gen=0 err=0", "expired gen=0 err=0",
                       "pending gen=01 err=0", "unknown gen=1 err=0", "ready gen=1 err=0",
                       "expired gen=1 err=0 uv=1", "offline gen=0 err=0 err=0"):
            bad.append(f"usb_input={fields} window_ms=0".encode())
        bad.append(b"usb_input=idle gen=0 err=0 window_ms=5001")
        for data in bad:
            with self.subTest(data=data), self.assertRaisesRegex(ValueError, "Raw output withheld"):
                live["battery_report"](data, "input")

    def test_usb_input_requires_remote_cache_without_trigger(self):
        with patch("subprocess.run") as run, patch("sys.platform", "darwin"), patch("sys.stderr", io.StringIO()):
            with self.assertRaises(ValueError):
                live["collect"](battery="input")
            with self.assertRaises(SystemExit):
                live["main"](["--battery", "input"])
            run.assert_not_called()
        with patch("subprocess.run") as run, patch("sys.stdout", io.StringIO()) as out:
            run.return_value.stdout = self.usb_input + b"\nprivate"
            with self.assertRaises(SystemExit):
                live["main"](["--ssh", TARGET, "--battery", "input"])
            run.assert_called_once()
            self.assertEqual(run.call_args.kwargs["input"], b"/usr/sbin/sysctl -n kern.nxusbinput\n")
            self.assertEqual(run.call_args.kwargs["stderr"], subprocess.DEVNULL)
            self.assertEqual(out.getvalue(), "")

    def test_reject_unexpected_output_or_mixed_boot_ids(self):
        read = live["battery_report"]
        self.assertEqual(read(b"1\nphase=0 percent=-1 usb=-1 details=0\n", "current"),
                         "start=1 phase=0 percent=-1 usb=-1 details=0")
        rows = [self.row.replace(b"seq=1 ", f"seq={i} ".encode()) for i in range(65)]
        self.assertEqual(len(read(b"\n".join(rows[:64]), "previous").splitlines()), 64)
        for data in (b"", self.row + b"\nprivate", self.row + b"\n" + self.row,
                     rows[0] + b"\n" + rows[1].replace(b"abcdef", b"123456"), b"\n".join(rows)):
            with self.assertRaisesRegex(ValueError, "Raw output withheld"):
                read(data, "previous")
        for data in (b"4\nprivate", b"5\n" + self.sample, b"1\n" + self.sample.replace(b"83", b"101")):
            with self.assertRaisesRegex(ValueError, "Raw output withheld"):
                read(data, "current")
        for prefix in (b"1\n", b"3\n6\n", b"5\n0\n", b"3\nprivate\n", b"3\n0\n0\n"):
            with self.assertRaisesRegex(ValueError, "Raw output withheld"):
                read(prefix + self.sample, "service")
        for data in (self.inventory.replace(b"xo.lvl", b"xo-lvl"), self.inventory.replace(b"ACV", b"MC0"),
                     self.inventory.replace(b"unknown", b"ready"), self.inventory + b"\nprivate"):
            with self.assertRaisesRegex(ValueError, "Raw output withheld"):
                read(data, "resources")

    def test_only_fixed_read_queries_are_allowed(self):
        with patch("subprocess.run") as run:
            for args in (dict(battery="start"), dict(battery="current", wifi=True),
                         dict(battery="previous", wifi_link=True)):
                with self.assertRaises(ValueError):
                    live["collect"](TARGET, **args)
                with self.assertRaises(ValueError):
                    live["connect"](TARGET, PRINT, **args)
            run.assert_not_called()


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
