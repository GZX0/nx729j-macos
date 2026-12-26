"""Offline kern.rm8 decoding. Never query the system under test."""
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile
import unittest


SCRIPT = Path(__file__).resolve().parents[1] / "scripts/nx729j-status.py"
decode = runpy.run_path(str(SCRIPT))["decode"]
DATA = (b"NX729J data writes=123 errors=45 read_errors=67\n"
        b"adsp st=2 err=0 slave=-1 items=31d aoss=1f00 rsc=1234\n")
FRAME = (DATA + b"wcn st=2 gdsc=80000000 off=13c\n"
         b"bt76-79 5 5 7 7\n"
         b"wcn80-83 302c1 201c0 1 4  pcie94-96 201 10007 3\n")
EMPTY = b"wcn st=0 gdsc=0 off=0\nbt76-79 0 0 0 0\nwcn80-83 0 0 0 0  pcie94-96 0 0 0\n"
# Fixture based on the pre-update NX729J hardware sample. Synthetic counters.
CAPTURE = (b"kern.rm8: NX729J data writes=123 errors=0 read_errors=0\n"
           b"adsp st=0 err=0 slave=-1 items=0 aoss=0 rsc=0 tcs=-1\n"
           b"wcn st=2 gdsc=22f801 off=1ff\n"
           b"bt76-79 10001 1 10003 1\n"
           b"wcn80-83 1 1 1 1  pcie94-96 1 10003 10001\n"
           b"fw st=0 err=0 dtb_kib=-1 dsp_kib=-1 lcx=-1 lmx=-1\n"
           b"rails st=2 err=0 wcn=3f guard=3f pcie=7 tcs0=1\n"
           b"gcc pcie=1/1 usb=2/2 reset=0 off=0 amss=6008896\n"
           b"spmi st=-4 ok=12d fail=d2 en=28 reg=28 sel=354/0/354/3c4/0/740/0/0 clk=800000/4\n")
# Synthetic reports for the extended format.
BASE = CAPTURE.split(b"spmi st=")[0]
SUCCESS = (BASE + b"spmi st=2 ok=1ff fail=0 en=3 reg=1 sel=354/708/0/0/0/0/0/0 clk=800001/205\n"
           b"pages err=0 own=102 type=301/407/1c03/2204/302/303/210a/401/1010\n")
USB = (b"usb st=2 off=a00 reset=0 pipe=7 ref=3 id=33310000 ctl=2000 hw=408002 "
       b"dev=0 status=400000 cap=20e000\n")


class BoardStatusReader(unittest.TestCase):
    def test_report(self):
        report = decode(FRAME)
        self.assertEqual(report, decode(b"kern.rm8: " + FRAME.replace(b"\n", b"\r\n")))
        self.assertEqual(report, decode(FRAME[:-1]))
        self.assertIn("Data writes=123 errors=45 UFS read_errors=67", report)
        self.assertIn("ADSP st=2 survey err=0", report)
        self.assertIn("SMEM adsp=1 global=1 items=443,478,479,480 slave=unknown", report)
        self.assertIn("GDSC_PWR_ON=1 clock_off_mask=0x13c", report)
        self.assertIn("legacy status bit cannot confirm power completion", report)
        self.assertNotIn("CFG_GDSCR", report)
        for i, name in enumerate(("CTS", "RTS", "TX", "RX"), 76):
            self.assertIn(f"{i} {name} mux=1/UART14", report)
        self.assertIn("80 WLAN_EN mux=0/GPIO pull=1 drive=8mA oe=1 in=1 out=1", report)
        self.assertIn("81 BT_EN mux=0/GPIO pull=0 drive=16mA oe=0 in=0 out=1", report)
        self.assertIn("82 BT_SW mux=0/GPIO", report)
        self.assertIn("83 WLAN_SW mux=1/QUP2_SE5", report)
        self.assertIn("94 PERST# mux=0/GPIO", report)
        self.assertIn("95 CLKREQ# mux=1/pcie0_clk_req_n", report)
        self.assertIn("96 WAKE# mux=0/GPIO", report)
        self.assertIn("unverified", report)

    def test_missing_and_failed(self):
        for st in (-7, -1, 0, 1, 3):
            data = DATA.replace(b"st=2", b"st=-2") + EMPTY.replace(b"st=0", f"st={st}".encode())
            report = decode(data)
            self.assertIn("survey failed", report)
            self.assertIn(f"WCN st={st}", report)
            self.assertNotIn("mux=", report)
            self.assertNotIn("GDSC_PWR_ON", report)
        self.assertNotIn("SMEM", decode(DATA.replace(b"st=2", b"st=0") + EMPTY))
        self.assertIn("writes=18446744073709551615", decode(FRAME.replace(b"writes=123", b"writes=18446744073709551615")))

    def test_optional_tcs_snapshot(self):
        self.assertNotIn("TCS1", decode(FRAME))
        for flags in range(8):
            row = FRAME.replace(b"rsc=1234", f"rsc=30000 tcs={flags}".encode())
            self.assertIn(f"TCS1 idle={flags & 1} enabled={flags >> 1 & 1} pending={flags >> 2}", decode(row))
        self.assertNotIn("TCS1", decode(FRAME.replace(b"rsc=1234", b"rsc=1234 tcs=-1")))
        for bad in (b"rsc=30000 tcs=8", b"rsc=20000 tcs=1", b"rsc=30000 tcs=-2"):
            with self.assertRaises(ValueError):
                decode(FRAME.replace(b"rsc=1234", bad))

    def test_reject_bad_frames(self):
        for changed in (b"", FRAME[:-5], FRAME + b"\n", b"prompt\n" + FRAME, FRAME + FRAME,
                        FRAME.replace(b"errors=45", b"errors=-1"), FRAME.replace(b"st=2", b"st=2147483648"),
                        FRAME.replace(b"writes=123", b"writes=18446744073709551616"),
                        FRAME.replace(b"off=13c", b"off=400"), FRAME.replace(b"wcn st=2", b"wcn st=1"),
                        FRAME.replace(b"302c1", b"30400"), FRAME.replace(b"201c0", b"401c0"),
                        FRAME.replace(b"gdsc=8", b"gdsc=18"), FRAME.replace(b"\n", b"\r"),
                        FRAME + b"\0", FRAME + b"\xff", b"x" * 513):
            with self.assertRaises(ValueError):
                decode(changed)

    def test_firmware(self):
        frame = FRAME.replace(b"rsc=1234", b"rsc=30000 tcs=1")

        def sample(st=2, err=0, dtb=12, dsp=66048, lcx=6, lmx=7):
            row = f"fw st={st} err={err} dtb_kib={dtb} dsp_kib={dsp} lcx={lcx} lmx={lmx}\n"
            return decode(frame + row.encode())

        self.assertIn("Firmware checked DTB=12KiB DSP=66048KiB LCX=6 LMX=7", sample())
        self.assertIn("not sampled", sample(0, 0, -1, -1, -1, -1))
        self.assertIn("running", sample(1, 0, -1, -1, -1, -1))
        for name, params in (("DTB", (-1, -1, -1)), ("DSP", (-2, 60, 12, -1)),
                             ("cmd-db copy", (-3, 12, 12, 66048, -1, -1)),
                             ("LCX", (-4, -1, 12, 66048, -1)), ("LMX", (-5, -2, 12, 66048, 5, -1)),
                             ("LMX", (-5, -2, 12, 66048, -1, -1))):
            self.assertIn("first failure=" + name, sample(*params))
        for args in ((3,), (-6, 12), (2, -1), (1,), (2, 0, 0), (2, 0, 513),
                     (2, 0, 12, 66049), (2, 0, 12, 1, 16), (-1, -2147483649, -1), (-2, 0, 1, -1),
                     (-3, 7), (-4, -1), (-5, -1), (-5, 2, 12, -1, 5, -1)):
            with self.subTest(args=args), self.assertRaises(ValueError):
                sample(*args)
        with self.assertRaises(ValueError):
            decode(frame + b"fw st=2 err=0 dtb_kib=12 dsp_kib=1 lcx=6 lmx=7 private\n")

    def test_rail_samples(self):
        base = FRAME + b"fw st=2 err=0 dtb_kib=12 dsp_kib=66048 lcx=7 lmx=4\n"
        active = b"rails st=2 err=0 wcn=3f guard=3f pcie=7 tcs0=1\n"
        report = decode(base + active)
        self.assertIn("Unconfirmed resources: none", report)
        self.assertIn("TCS0 idle=1 enabled=0 pending=0", report)
        self.assertIn("LCX=7 LMX=4", report)
        failed = b"rails st=-2 err=-3 wcn=2f guard=3d pcie=3 tcs0=1\n"
        self.assertIn("Unconfirmed resources: smpg4, ldoe3, SN7", decode(base + failed))
        self.assertIn("running", decode(base + b"rails st=1 err=0 wcn=0 guard=0 pcie=0 tcs0=-1"))
        self.assertIn("pending=1", decode(base + b"rails st=-3 err=-16 wcn=3f guard=3f pcie=7 tcs0=5"))
        for old, new in ((b"st=2", b"st=-1"), (b"st=2", b"st=1"), (b"st=2", b"st=3"),
                         (b"err=0", b"err=-12"), (b"wcn=3f", b"wcn=ff"),
                         (b"guard=3f", b"guard=0"), (b"pcie=7", b"pcie=8"), (b"tcs0=1", b"tcs0=3")):
            with self.subTest(bad=new), self.assertRaises(ValueError):
                decode(base + active.replace(old, new))
        for bad in (FRAME + active, base + active + active, base + active + b"private"):
            with self.assertRaises(ValueError):
                decode(bad)

    def test_gcc_snapshot(self):
        fw = b"fw st=2 err=0 dtb_kib=12 dsp_kib=66048 lcx=7 lmx=4\n"
        rails = b"rails st=2 err=0 wcn=3f guard=3f pcie=7 tcs0=1\n"
        base = FRAME + fw + rails
        row = b"gcc pcie=1/2 usb=0/3 reset=1 off=29\n"
        absent = b"gcc pcie=-1/-1 usb=-1/-1 reset=-1 off=-1\n"
        self.assertNotIn("CFG_GDSCR", decode(base))
        report = decode(base + row)
        self.assertIn("Kiwi AMSS verified", decode(base + row.rstrip() + b" amss=6008896"))
        self.assertIn("errno=5", decode(base + row.rstrip() + b" amss=-5"))
        for bad in (b"6090816", b"-0", b"6008896 extra", b""):
            with self.assertRaises(ValueError):
                decode(base + row.rstrip() + b" amss=" + bad)
        self.assertEqual(report, decode(b"kern.rm8: " + (base + row).replace(b"\n", b"\r\n")))
        self.assertIn("TCS0 idle=1 enabled=0 pending=0", report)
        self.assertIn("GDSC_PWR_ON=1", report)  # Can disagree with CFG_GDSCR.
        self.assertIn("CFG_GDSCR PCIe0=down PCIe0_PHY=up USB30=unknown USB3_PHY=conflicting", report)
        self.assertIn("reset=1 clock_off_mask=0x1d stopped=master, aggre, mock_utmi, sleep", report)
        self.assertIn("cannot confirm a PCIe link or USB enumeration", report)
        for prefix in (FRAME, DATA + EMPTY):
            self.assertIn("USB clocks not sampled", decode(prefix + fw + rails + absent))
        pending = b"rails st=1 err=0 wcn=0 guard=0 pcie=0 tcs0=-1\n"
        sample = decode(FRAME + fw + pending + b"gcc pcie=0/1 usb=2/2 reset=0 off=0")
        self.assertIn("USB30=up USB3_PHY=up", sample)
        self.assertIn("reset=0 clock_off_mask=0x0 stopped=none", sample)
        for old, new in ((b"1/2", b"4/2"), (b"0/3", b"0/-1"), (b"reset=1", b"reset=2"),
                         (b"off=29", b"off=32"), (b"off=29", b"off=1d"), (b"off=29", b"off=-1")):
            with self.subTest(bad=new), self.assertRaises(ValueError):
                decode(base + row.replace(old, new))
        for bad in (DATA + EMPTY + fw + rails + row, FRAME + fw + row, base + row + row,
                    base + row + b"private", base + absent.replace(b"reset=-1", b"reset=0")):
            with self.assertRaises(ValueError):
                decode(bad)

    def test_spmi(self):
        head = (FRAME + b"fw st=0 err=0 dtb_kib=-1 dsp_kib=-1 lcx=-1 lmx=-1\n"
                b"rails st=2 err=0 wcn=3f guard=3f pcie=7 tcs0=1\n"
                b"gcc pcie=1/1 usb=1/1 reset=1 off=31 amss=6008896\n")
        row = b"spmi st=2 ok=1ff fail=0 en=3 reg=1 sel=354/708/0/0/0/0/0/0 clk=800001/205"
        text = decode(head + row)
        self.assertIn("page=6a7 en7=1 status7=1 selector=852", text)
        self.assertIn("page=14e en7=1 status7=0 selector=1800", text)
        self.assertIn("GPIO3 config=0x800001 mux=0x0205 (clock unconfirmed)", text)
        failure = b"spmi st=-3 ok=3 fail=4 en=1 reg=0 sel=354/708/0/0/0/0/0/0 clk=0/0"
        self.assertIn("observer timeout", decode(head + failure))
        partial = failure.replace(b"st=-3 ok=3", b"st=-4 ok=1fb")
        self.assertIn("page=69e unavailable", decode(head + partial))
        for bad in (row + b" extra", row.replace(b"1ff", b"ff"), row.replace(b"en=3", b"en=100"),
                    row.replace(b"708", b"10000"), row.replace(b"205", b"10000"),
                    failure.replace(b"fail=4", b"fail=5"), failure.replace(b"fail=4", b"fail=8"),
                    partial.replace(b"/708/0", b"/708/1"), partial.replace(b"st=-4", b"st=1")):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                decode(head + bad)
        with self.assertRaises(ValueError):
            decode(head.replace(b" amss=6008896", b"") + row)

    def test_captured_nine_lines(self):
        text = decode(CAPTURE)
        self.assertIn("Data writes=123 errors=0 UFS read_errors=0", text)
        self.assertIn("CFG_GDSCR PCIe0=down PCIe0_PHY=down USB30=up USB3_PHY=up", text)
        self.assertIn("SPMI partial", text)
        self.assertIn("page=4a4 en7=1 status7=1 selector=964", text)
        self.assertIn("GPIO3 config=0x800000 mux=0x0004 (clock unconfirmed)", text)
        self.assertIn("route=mismatch enable=1 direction=0 vin=0 source=0 invert=0 pull=4", text)
        for page in ("14e", "6a4", "440", "442"):
            self.assertIn(f"page={page} unavailable\n", text)
        for detail in ("EE0_APID", "page=1cf", "page=4c1", "page=4c3", "USB handoff"):
            self.assertNotIn(detail, text)

    def test_pages(self):
        text = decode(SUCCESS)
        self.assertIn("page=1cf en7=1 status7=0 selector=1800 type=0x0407 EE0_APID=1", text)
        self.assertIn("page=4c1 en7=0 status7=0 selector=0 type=0x210a EE0_APID=0", text)
        self.assertIn("page=4c3 en7=0 status7=0 selector=0 type=0x0401 EE0_APID=0", text)
        self.assertIn("(clock unconfirmed) type=0x1010 EE0_APID=1", text)
        self.assertNotIn("USB handoff", text)
        mixed = CAPTURE + b"pages err=b02008 own=cd type=301/0/303/310/0/303/401/305/1013\n"
        text = decode(mixed)
        for page, why in (("1cf", "missing APID"), ("6a4", "ambiguous APID"),
                          ("4c1", "observer channel error"), ("4c3", "wrong peripheral type")):
            self.assertIn(f"page={page} unavailable ({why})", text)
        stopped = (BASE + b"spmi st=-3 ok=1 fail=6 en=0 reg=0 sel=354/0/0/0/0/0/0/0 clk=0/0\n"
                   b"pages err=f0 own=4 type=302/405/0/0/0/0/0/0/0\n")
        text = decode(stopped)
        self.assertIn("page=1cf unavailable (changed sample)", text)
        self.assertIn("page=69e unavailable (observer timeout)", text)
        self.assertNotIn("page=4a4", text)
        empty = BASE + b"spmi st=-1 ok=0 fail=0 en=0 reg=0 sel=0/0/0/0/0/0/0/0 clk=0/0\n"
        blank = b"pages err=0 own=0 type=0/0/0/0/0/0/0/0/0\n"
        self.assertIn("map failure", decode(empty + blank))
        self.assertIn("unsupported arbiter", decode(empty.replace(b"spmi st=-1", b"spmi st=-2") + blank + USB))
        for bad in (mixed.replace(b"own=cd", b"own=cf"), mixed.replace(b"b02008", b"b02000"),
                    mixed.replace(b"b02008", b"b02038"), mixed.replace(b"b02008", b"b02018"),
                    mixed.replace(b"/305/", b"/407/"), mixed.replace(b"/0/303", b"/402/303"),
                    stopped.replace(b"err=f0", b"err=130"), stopped.replace(b"own=4", b"own=8"),
                    stopped.replace(b"/405/", b"/0/"), empty.replace(b"spmi st=-1", b"spmi st=1") + blank,
                    SUCCESS.replace(b"own=102", b"own=200"), SUCCESS.replace(b"err=0 own", b"err=8000000 own"),
                    SUCCESS.replace(b"/407/", b"/307/"), SUCCESS.replace(b"/1010", b"/1014"),
                    SUCCESS.replace(b"/1010", b"/11010"), SUCCESS.replace(b"/1010", b""),
                    SUCCESS.replace(b" amss=6008896", b""), SUCCESS + blank, CAPTURE + USB):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                decode(bad)

    def test_pmk_sleep_clock_route(self):
        self.assertIn("route=matches", decode(SUCCESS))
        for changed in (b"1/205", b"800101/205", b"800003/205", b"800001/5", b"800001/8205", b"800001/204"):
            self.assertIn("route=mismatch", decode(SUCCESS.replace(b"800001/205", changed)))

    def test_usb_handoff(self):
        text = decode(SUCCESS + USB)
        self.assertEqual(text, decode((SUCCESS + USB).replace(b"\n", b"\r\n")))
        self.assertIn("USB handoff halted", text)
        self.assertIn("AUX=1 COM_AUX=1 PIPE=1 mux=0", text)
        self.assertIn("Device mode RUN_STOP=0 DEVCTRLHLT=1", text)
        self.assertIn("endpoints IN=8 OUT=6 (includes EP0)", text)
        self.assertIn("USB ownership, DMA safety and enumeration are unverified", text)
        for cap in (b"1", b"80400", b"441000", b"402000"):
            self.assertIn("endpoint counts unconfirmed", decode(SUCCESS + USB.replace(b"20e000", cap)))
        active = USB.replace(b"st=2", b"st=1")
        for row in (active.replace(b"dev=0", b"dev=80000000"), active.replace(b"status=400000", b"status=0")):
            self.assertIn("active (halt unconfirmed)", decode(SUCCESS + row))
        unavailable = b"usb st=-2 off=a80 reset=4 pipe=103 ref=0 id=0 ctl=0 hw=0 dev=0 status=0 cap=0\n"
        text = decode(SUCCESS + unavailable)
        self.assertIn("clocks unavailable", text)
        self.assertIn("stopped=pipe resets=QMP AUX=1 COM_AUX=1 PIPE=0 mux=1", text)
        wrong = USB.replace(b"st=2", b"st=-5").replace(b"status=400000", b"status=0")
        invalid = USB.replace(b"st=2", b"st=-4")
        bad_cap = invalid.replace(b"status=400000", b"status=0")
        unknown = unavailable.replace(b"st=-2 off=a80 reset=4 pipe=103 ref=0", b"st=-4 off=a00 reset=0 pipe=7 ref=3")
        for row, why in ((unavailable.replace(b"st=-2", b"st=-1"), "read failed"),
                         (USB.replace(b"st=2", b"st=-3"), "unstable"),
                         (unknown, "unknown core"), (invalid.replace(b"status=400000", b"status=ffffffff"), "DSTS"),
                         (bad_cap.replace(b"20e000", b"0"), "invalid GHWPARAMS3"),
                         (bad_cap.replace(b"20e000", b"ffffffff"), "invalid GHWPARAMS3"),
                         (wrong.replace(b"ctl=2000", b"ctl=1000").replace(b"20e000", b"0"), "wrong mode"),
                         (wrong.replace(b"dev=0", b"dev=40000000"), "wrong mode")):
            text = decode(SUCCESS + row)
            self.assertIn(why, text)
            self.assertNotIn("RUN_STOP", text)
            self.assertNotIn("endpoints IN", text)

    def test_reject_bad_usb_handoff(self):
        for old, new in ((b"st=2", b"st=0"), (b"st=2", b"st=-6"), (b"st=2", b"st=1"), (b"st=2", b"st=-2"),
                         (b"off=a00", b"off=1000"), (b"off=a00", b"off=a01"), (b"reset=0", b"reset=10"),
                         (b"pipe=7", b"pipe=8"), (b"pipe=7", b"pipe=107"), (b"ref=3", b"ref=4"),
                         (b"id=33310000", b"id=0"), (b"hw=408002", b"hw=408001"), (b"ctl=2000", b"ctl=2800"),
                         (b"dev=0", b"dev=40000000"), (b"dev=0", b"dev=80000000"), (b"status=400000", b"status=0"),
                         (b"status=400000", b"status=ffffffff"), (b" cap=20e000", b""), (b"20e000", b"100000000"),
                         (b"20e000", b"0"), (b"20e000", b"ffffffff")):
            with self.subTest(bad=new), self.assertRaises(ValueError):
                decode(SUCCESS + USB.replace(old, new))
        for bad in (SUCCESS + USB + USB, SUCCESS + USB + b"private", SUCCESS + USB.rstrip() + b" private"):
            with self.assertRaises(ValueError):
                decode(bad)

    def test_cli(self):
        def invoke(*args, data=b""):
            return subprocess.run([sys.executable, "-B", SCRIPT, *args], input=data, capture_output=True, timeout=10)

        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "private-marker.txt"
            path.write_bytes(FRAME)
            saved = invoke(path)
            piped = invoke(data=b"kern.rm8: " + FRAME)
            self.assertEqual(saved.returncode, 0)
            self.assertEqual(piped.returncode, 0)
            self.assertEqual(saved.stdout, piped.stdout)
            self.assertEqual(saved.stderr + piped.stderr, b"")
            self.assertNotIn(b"private-marker", saved.stdout)
            path.write_bytes(FRAME + b"private-marker")
            for failure in (invoke(path), invoke(path, path), invoke(data=b"private-marker\n" + FRAME),
                            invoke("--private-marker"), invoke(path.with_suffix(".missing"))):
                self.assertEqual(failure.returncode, 2)
                self.assertEqual(failure.stdout, b"")
                self.assertNotIn(b"private-marker", failure.stderr)
