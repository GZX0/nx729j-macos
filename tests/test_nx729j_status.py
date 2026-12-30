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
BASE = CAPTURE.split(b"spmi st=")[0]
# Link hardware fields, with the same synthetic counters and no terminal prompt.
LINK = (BASE + b"spmi st=-4 ok=1ef fail=10 en=ea reg=ea sel=354/708/354/3c4/0/740/380/4b0 clk=800000/4\n"
        b"pages err=6000 own=100 type=1c11/4ae/1c11/1c11/1c11/1c11/4ad/4ad/1012\n"
        b"usb st=2 off=a00 reset=0 pipe=7 ref=3 id=33313130 ctl=102001 hw=4020400a "
        b"dev=f00000 status=d2b8b4 cap=10420086\n")
# Redacted terminal sample. No serial numbers, prompts, credentials or
# account information. The counters in BASE are synthetic.
WIRE_HW = (LINK.replace(b"d2b8b4", b"d24a74") +
           b"s4g first=87800518 second=8f800518 checks=1 err=0 last=87800518\n"
           b"wire st=2 aux=10001 gsts=7e800000 hw=1092486/1834003f/8a00d86 evt=0 q=4/10000000/0\n"
           b"fifo tx=43/43030d/3500083 rx=313\n"
           b"sid st=-3 cr=2c0406 id=4c017e69/60000046/5111 pick=0/0/0 match=0/0\n")
# Synthetic reports for the extended format.
SUCCESS = (BASE + b"spmi st=2 ok=1ff fail=0 en=3 reg=1 sel=354/708/0/0/0/0/0/0 clk=800001/205\n"
           b"pages err=0 own=102 type=301/407/1c03/2204/302/303/210a/401/1010\n")
USB = (b"usb st=2 off=a00 reset=0 pipe=7 ref=3 id=33310000 ctl=2000 hw=408002 "
       b"dev=0 status=400000 cap=20e000\n")
WIRE = b"wire st=2 aux=1a503 gsts=0 hw=0/1000000/400 evt=0 q=1/2/3\n"
FIFO = b"fifo tx=8040/400020/600080 rx=140\n"
SID = b"sid st=2 cr=400 id=48000040/20020020/1033 pick=0/2/3 match=0/20000\n"
EXTRA = WIRE + FIFO + SID
SKIPPED = (b"wire st=-5 aux=10000 gsts=0 hw=0/0/0 evt=0 q=0/0/0\n"
           b"fifo tx=0/0/0 rx=0\nsid st=0 cr=0 id=0/0/0 pick=0/0/0 match=0/0\n")


class BoardStatusReader(unittest.TestCase):
    def test_acm_boot_and_failure_codes(self):
        start = (FRAME + b"fw st=0 err=0 dtb_kib=-1 dsp_kib=-1 lcx=-1 lmx=-1\n"
                 b"rails st=0 err=0 wcn=0 guard=0 pcie=0 tcs0=-1\n"
                 b"gcc pcie=-1/-1 usb=-1/-1 reset=-1 off=-1 amss=0\n")
        good = b"acm st=2 sid=2 iso=2 active=0 vbus=2 map=3 phase=3\n"
        self.assertIn("worker entered", decode(start + good))
        port = b"port st=2 model=5147 kind=2ae own=1 sink=4 sm=20 misc=2b\n"
        self.assertIn("possible 5V sink", decode(start + port + good))
        self.assertIn("Type-C APID", decode(start +
            b"port st=-2 model=0 kind=0 own=0 sink=0 sm=0 misc=0\n"
            b"acm st=-3 sid=0 iso=0 active=0 vbus=0 map=0 phase=0\n"))
        self.assertIn("cannot confirm host", decode(start + good))
        stopped = good.replace(b"st=2", b"st=-113").replace(b"phase=3", b"phase=4")
        self.assertIn("worker stopped, errno=13", decode(start + stopped))
        self.assertIn("already covered", decode(start +
            b"acm st=-5 sid=-4 iso=-1 active=0 vbus=2 map=0 phase=0\n"))
        self.assertIn("5V sink", decode(start +
            b"acm st=-3 sid=0 iso=0 active=0 vbus=0 map=0 phase=0\n"))
        for bad in (good + good, good.replace(b"iso=2", b"iso=-6"),
                    good.replace(b"active=0", b"active=1"), good.replace(b"phase=3", b"phase=5"),
                    good.replace(b"st=2", b"st=-1"), good.replace(b"map=3", b"map=2")):
            with self.assertRaises(ValueError):
                decode(start + bad)
        for invalid in (WIRE_HW + good, good):
            with self.assertRaises(ValueError):
                decode(invalid)

    def test_first_online_handoff_snapshot(self):
        suffix = (b"fw st=0 err=0 dtb_kib=-1 dsp_kib=-1 lcx=-1 lmx=-1\n"
                  b"rails st=0 err=0 wcn=0 guard=0 pcie=0 tcs0=-1\n"
                  b"gcc pcie=-1/-1 usb=-1/-1 reset=-1 off=-1 amss=0\n"
                  b"drv2 st=-9 issues=5 off=ffffffff cfg=80008000 irq=1/0 wait=1/0/7 ver=30000\n")
        sample = DATA + EMPTY.replace(b"st=0", b"st=17") + suffix
        self.assertIn("First online battery handoff check. DRV2 WAIT set", decode(sample))
        with self.assertRaises(ValueError):
            decode(DATA + EMPTY + suffix)

    def test_online_tcs1_failure(self):
        # f66edbc with synthetic counters. The new tcs1 failure rows below
        # are simulated, since the deployed kernel has no vote detail.
        board = (b"NX729J data writes=123 errors=0 read_errors=0\n"
                 b"adsp st=-7 err=-5 slave=-1 items=30c aoss=1704 rsc=30000 tcs=1\n"
                 + EMPTY.replace(b"st=0", b"st=17") +
                 b"fw st=2 err=0 dtb_kib=12 dsp_kib=66048 lcx=7 lmx=4\n"
                 b"rails st=0 err=0 wcn=0 guard=0 pcie=0 tcs0=-1\n"
                 b"gcc pcie=-1/-1 usb=-1/-1 reset=-1 off=-1 amss=0\n")
        drv = b"drv2 st=-9 issues=5 off=ffffffff cfg=800c8104 irq=1/0 wait=1/0/7 ver=30000\n"
        sample = board + drv
        report = decode(sample)
        self.assertIn("ADSP st=-7 rails failed err=-5", report)
        self.assertIn("WCN st=17 PCIe configuration read", report)
        self.assertIn("WAIT=1/0/7", report)
        self.assertNotIn("TCS1 first failure", report)
        row = b"tcs1 step=7 votes=18407 irq=3/2 status=1 cmd=10101/ffffffff off=fc4 value=1010000\n"
        text = decode(sample + row)
        self.assertIn("TCS1 first failure step=7 (completion check)", text)
        self.assertIn("LCX=7 LMX=4 in_flight=1 IRQ count=1", text)
        self.assertIn("IRQ enable=0x3 pending=0x2 status=0x1 cmd=0x10101/0xffffffff", text)
        self.assertIn("last write offset=0xfc4 readback=0x1010000", text)
        self.assertIn("WAIT=1/0/7", text)
        self.assertEqual(text, decode(b"kern.rm8: " + (sample + row).replace(b"\n", b"\r\n")))
        steps = ("inherited CMD status", "program", "prepared", "arm", "trigger", "wait",
                 "completion check", "retire", "ack", "restore", "GIC rearm")
        for i, step in enumerate(steps, 1):
            result = decode(board + row.replace(b"step=7", f"step={i}".encode()))
            self.assertIn(f"step={i} ({step})", result)
        missing = (b"tcs1 step=1 votes=ffffffff irq=ffffffff/ffffffff status=ffffffff "
                   b"cmd=ffffffff/ffffffff off=ffffffff value=ffffffff")
        self.assertIn("vote fields unavailable", decode(sample + missing))
        for old, new in ((b"step=7", b"step=0"), (b"step=7", b"step=12"), (b"step=7", b"step=07"),
                         (b"18407", b"100000000"), (b"3/2", b"3/-1"), (b"10101/", b"abcdeghi/"),
                         (b"fc4", b"d08"), (b"fc4", b"fcc0"), (b" value=1010000", b"")):
            with self.subTest(bad=new), self.assertRaises(ValueError):
                decode(sample + row.replace(old, new))
        for bad in (row, FRAME + row, sample + row + row, sample + row + b"private", board + row + drv,
                    sample.replace(b" amss=0", b"") + row, sample.replace(b"amss=0", b"amss=6008896") + row):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                decode(bad)

    def test_wire_vset_and_drv2(self):
        v = b"vset st=-10 kind=1c11 req=1304 applied=1304 status=87878f87 en=80\n"
        d = b"drv2 st=-6 issues=104 off=ffffffff cfg=80008000 irq=1/6 wait=0/0/7 ver=30000\n"
        port = b"port st=2 model=5147 kind=2ae own=1 sink=4 sm=20 misc=2b\n"
        text = decode(WIRE_HW + port + v + d)
        for item in ("pending interrupt", "applied selector=1304", "WAIT=0/0/7", "Page remains unavailable"):
            self.assertIn(item, text)
        stable = v.replace(b"st=-10", b"st=2").replace(b"8f87", b"8787")
        self.assertIn("VSET stable", decode(WIRE_HW + stable))
        mismatch = v.replace(b"st=-10", b"st=-9").replace(b"applied=1304", b"applied=1352")
        self.assertIn("request differs", decode(WIRE_HW + mismatch))
        idle = b"drv2 st=2 issues=0 off=ffffffff cfg=80008000 irq=1/0 wait=0/0/0 ver=30000\n"
        self.assertIn("DRV2 idle", decode(WIRE_HW + idle))
        error = b"drv2 st=-3 issues=0 off=1260 cfg=0 irq=0/0 wait=0/0/0 ver=0\n"
        self.assertIn("changed offset=0x1260", decode(WIRE_HW + error))
        for bad in (d + v, d + d, v + v, d.replace(b"104", b"4"), d.replace(b"st=-6", b"st=2"),
                    error.replace(b"1260", b"d08"), error.replace(b"cfg=0", b"cfg=8"),
                    v.replace(b"8f87", b"8787"), v.replace(b"8f87", b"af87"),
                    stable.replace(b"1304", b"1301"), mismatch.replace(b"1352", b"1304")):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                decode(WIRE_HW + bad)
        for bad in (d, v, LINK + v, SUCCESS + USB + EXTRA + v):
            with self.assertRaises(ValueError):
                decode(bad)

    def test_port_sample(self):
        port = b"port st=2 model=5147 kind=2ae own=1 sink=4 sm=20 misc=2b\n"
        self.assertIn("possible 5V sink", decode(WIRE_HW + port))
        self.assertIn("No live VBUS", decode(WIRE_HW + port))
        self.assertIn("possible disconnect", decode(WIRE_HW + port.replace(b"4 sm=20 misc=2b", b"0 sm=c0 misc=0")))
        blocked = port.replace(b"sink=4 sm=20 misc=2b", b"sink=2 sm=19 misc=a9")
        blocked_text = decode(WIRE_HW + blocked)
        self.assertIn("VBUS detected, VSAFE5V not asserted", blocked_text)
        self.assertIn("water-status bit set", blocked_text)
        self.assertIn("signal=unknown", decode(WIRE_HW + port.replace(b"misc=2b", b"misc=6b")))
        self.assertIn("VBUS detected, VSAFE5V not asserted", decode(WIRE_HW + port.replace(b"sm=20", b"sm=40")))
        self.assertIn("signal=unknown", decode(WIRE_HW + port.replace(b"sink=4", b"sink=c")))
        for err in range(1, 8):
            model = b"5147" if err == 6 else b"0"
            row = b"port st=-%d model=%s kind=0 own=0 sink=0 sm=0 misc=0\n" % (err, model)
            self.assertIn("signal=unknown", decode(WIRE_HW + row))
        for bad in (port + port, port.replace(b"kind=2ae", b"kind=2af"), port.replace(b"own=1", b"own=4"),
                    port.replace(b"st=2", b"st=-3"), port.replace(b"sm=20", b"sm=100"),
                    port.replace(b"5147", b"5146"), port.rstrip() + b" unrelated"):
            with self.assertRaises(ValueError):
                decode(WIRE_HW + bad)
        with self.assertRaises(ValueError):
            decode(LINK + EXTRA + port)  # failed S4G with no successful recheck

    def test_wire_device_report(self):
        text = decode(WIRE_HW)
        self.assertIn("Request=1304 mV", text)
        self.assertIn("effective VSET unknown", text)
        for data in (WIRE_HW.replace(b"8f800518", b"0f800518"),
                     WIRE_HW.replace(b"87800518", b"87800519"),
                     WIRE_HW.replace(b"1c11", b"1c10")):
            self.assertNotIn("FTS525 STATUS", decode(data))
        for fragment in ("status bit 3 changed, enable=0x80 selector=1304 unchanged", "Page remains unavailable",
                         "GPIO3 DTEST off and drive match Wire", "sleep clock route=mismatch",
                         "TX FIFO depths=67/781/131 words RAM=3462 words", "ACM FIFO fits only the pre-reset",
                         "session bits incomplete", "USB SID 0x40 not scanned", "ATOSNS=1"):
            self.assertIn(fragment, text)
        self.assertNotIn("candidate found", text)
        # Post-Wire scans on the very same implementation, synthetic result.
        scanned = WIRE_HW.replace(b"sid st=-3", b"sid st=2").replace(b"pick=0/0/0", b"pick=1/2/3")
        self.assertIn("candidate found", decode(scanned))
        self.assertIn("already matched", decode(WIRE_HW.replace(b"sid st=-3", b"sid st=-4")
                                                .replace(b"match=0/0", b"match=80000040/10000")))
        for key in (b"2c0406", b"4c017e69", b"60000046", b"5111"):
            with self.assertRaises(ValueError):
                decode(scanned.replace(key, key[:-1] + b"0"))

    def test_device_fifo_replay(self):
        # Same split RAM fixture as nx729j_usb_fifo.cpp, with a mocked
        # candidate SID. The photo did not contain this extension.
        split = (LINK + b"wire st=2 aux=10003 gsts=0 hw=8000/0/c50053 evt=0 q=0/10100000/1000000\n"
                 b"fifo tx=b/b0005/100043 rx=c5\n" + SID)
        text = decode(split)
        self.assertIn("ACM FIFO fits only the pre-reset check", text)
        self.assertIn("session bits set. Physical VBUS unverified", text)
        self.assertIn("session bits incomplete", decode(split.replace(b"/10100000/", b"/100000/")))
        for before, after, message in (
                (b"hw=8000", b"hw=0", "unsupported bus width"),
                (b"evt=0", b"evt=4", "pending event"),
                (b"gsts=0", b"gsts=80", "core not idle"),
                (b"c50053", b"53", "unknown RAM layout"),
                (b"100043", b"100042", "TX2 too small"),
                (b"100043", b"110043", "TX2 outside RAM"),
                (b"b0005", b"a0005", "TX1 overlaps"),
                (b"rx=c5", b"rx=c4", "RX too small"),
                (b"8000/0/c50053", b"808000/1180000/0", "RX overlaps")):
            with self.subTest(message):
                self.assertIn(message, decode(split.replace(before, after)))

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

    def test_link_hardware(self):
        text = decode(LINK)
        self.assertIn("SPMI partial", text)
        self.assertIn("page=1cf en7=1 status7=1 selector=1800 type=0x04ae EE0_APID=0", text)
        self.assertIn("page=6a4 unavailable (changed sample) type=0x1c11 EE0_APID=0", text)
        self.assertIn("page=4c1 en7=1 status7=1 selector=896 type=0x04ad", text)
        self.assertIn("page=4c3 en7=1 status7=1 selector=1200 type=0x04ad", text)
        self.assertIn("route=mismatch enable=1 direction=0 vin=0 source=0 invert=0 pull=4", text)
        self.assertIn("GHWPARAMS0 mode=2 dual-role (DRD)", text)
        self.assertIn("Device mode RUN_STOP=0 DEVCTRLHLT=1", text)
        self.assertIn("st=2 confirms controller halt only", text)
        self.assertIn("endpoints IN=16 OUT=16 (includes EP0)", text)
        self.assertIn("Single-port ACM endpoint counts sufficient", text)
        self.assertNotIn("S4G first", text)

    def test_s4g_changed_pair(self):
        for second, change in ((b"81800354", "status"), (b"80000354", "enable"),
                               (b"80800355", "selector"), (b"80800754", "selector"),
                               (b"0", "status,enable,selector")):
            row = b"s4g first=80800354 second=" + second + b" checks=2 err=0 last=80800355\n"
            text = decode(LINK + row + EXTRA)
            self.assertEqual(text, decode((LINK + row + EXTRA).replace(b"\n", b"\r\n")))
            self.assertIn("page=6a4 unavailable (changed sample)", text)
            self.assertIn(f"changed={change}\n", text)
            self.assertEqual("status bit 7 unchanged" in text, change == "status")
            self.assertIn("checks=2 err=0 matching pair last=0x80800355", text)
            self.assertIn("Page remains unavailable. No voltage measurement", text)
            self.assertNotIn("page=6a4 en7=", text)
        raw = b"s4g first=1 second=0 checks=1 err=0 last=0\n"
        self.assertIn("matching pair last=0x00000000", decode(LINK + raw + EXTRA))
        self.assertIn("no recheck", decode(LINK + raw.replace(b"checks=1", b"checks=0") + EXTRA))
        self.assertIn("err=6 changed sample", decode(LINK + raw.replace(b"err=0", b"err=6") + EXTRA))
        denied = LINK.replace(b"pages err=6000", b"pages err=4000")
        wrong = LINK.replace(b"pages err=6000", b"pages err=5000").replace(b"/1c11/1c11/4ad", b"/401/1c11/4ad")
        timeout = (BASE + b"spmi st=-3 ok=f fail=10 en=a reg=a sel=354/708/354/3c4/0/0/0/0 clk=0/0\n"
                   b"pages err=3000 own=0 type=1c11/4ae/1c11/1c11/1c11/0/0/0/0\n" + USB)
        for frame, code, reason in ((timeout, 3, "observer timeout"), (denied, 4, "observer channel error"),
                                    (wrong, 5, "wrong peripheral type")):
            extension = SKIPPED.replace(b"aux=10000", b"aux=0") if code == 3 else EXTRA
            text = decode(frame + raw.replace(b"err=0", f"err={code}".encode()) + extension)
            self.assertIn(f"checks=1 err={code} {reason}", text)
            self.assertNotIn("matching pair", text)

    def test_bad_s4g(self):
        row = b"s4g first=0 second=1 checks=1 err=0 last=2\n"
        for old, new in ((b"first=0", b"first=1"), (b"second=1", b"second=100000000"),
                         (b"checks=1", b"checks=3"), (b"checks=1", b"checks=0"), (b"checks=1", b"checks=-1"),
                         (b"err=0", b"err=6"), (b"last=2", b"last=100000000"),
                         (b"err=0 last=2", b"err=1 last=0"), (b"err=0 last=2", b"err=3 last=0"),
                         (b"err=0 last=2", b"err=4 last=0"), (b"err=0 last=2", b"err=7 last=0")):
            with self.subTest(bad=new), self.assertRaises(ValueError):
                decode(LINK + row.replace(old, new) + EXTRA)
        for bad in (LINK + row + row + EXTRA, SUCCESS + USB + row + SKIPPED, LINK.split(b"usb st=")[0] + row + EXTRA,
                    LINK + b"s4g first=0 second=0 checks=0 err=0 last=0\n" + EXTRA, LINK + row + b"private",
                    LINK + row, LINK + row + WIRE, LINK + row + WIRE + FIFO, LINK + EXTRA + row):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                decode(bad)

    def test_wire_extension(self):
        text = decode(LINK + EXTRA)
        self.assertIn("USB wire stable samples", text)
        self.assertIn("GPIO3 DTEST=0xa5 drive=0x03", text)
        self.assertIn("QSCRATCH general=0x1 HS=0x2 SS=0x3", text)
        self.assertIn("TX FIFO depths=64/32/128 words RAM=1024 words MDWIDTH=64 bits", text)
        self.assertIn("USB SID 0x40 candidate found slot=0 bank=2 ASID=3. No reservation or DMA grant", text)
        self.assertIn("RAM=256 words", decode(LINK + EXTRA.replace(b"hw=0/", b"hw=800000/")))
        self.assertIn("unsupported core", decode(SUCCESS + USB + SKIPPED))
        self.assertIn("controller halt unconfirmed", decode(
            LINK.replace(b"usb st=2", b"usb st=1").replace(b"dev=f00000", b"dev=80000000")
            + SKIPPED.replace(b"st=-5", b"st=-2")))
        stopped = SKIPPED.replace(b"st=-5", b"st=-3")
        self.assertIn("device idle unconfirmed", decode(LINK.replace(b"d2b8b4", b"52b8b4") + stopped))
        self.assertIn("device idle unconfirmed", decode(LINK + stopped.replace(b"gsts=0", b"gsts=1")))
        for stage, cause in ((-1, "mapping or read error"), (-4, "samples changed")):
            text = decode(LINK + SKIPPED.replace(b"st=-5", f"st={stage}".encode()))
            self.assertIn(cause, text)
            self.assertIn("SID 0x40 not sampled", text)
            self.assertNotIn("TX FIFO depths", text)

    def test_sid_states(self):
        empty = b"sid st=-1 cr=0 id=0/0/0 pick=0/0/0 match=0/0\n"
        base = LINK + WIRE + FIFO
        for stage, label in ((-1, "lock or mapping failure"), (-2, "read error"), (-3, "unsupported geometry")):
            self.assertIn(label, decode(base + empty.replace(b"st=-1", f"st={stage}".encode())))
        geometry = SID.split(b"pick=")[0]
        for stage, label in ((-5, "no slot"), (-6, "no bank"), (-7, "no ASID")):
            row = geometry.replace(b"st=2", f"st={stage}".encode()) + b"pick=0/0/0 match=0/0"
            self.assertIn(label, decode(base + row))
        taken = geometry.replace(b"st=2", b"st=-4")
        self.assertIn("already matched slot=5", decode(base + taken + b"pick=5/4/0 match=80000040/4"))
        self.assertIn("already matched slot=6", decode(base + taken + b"pick=6/0/0 match=80400000/10000"))
        for bad in (b"pick=64/0/0 match=80000040/0", b"pick=5/3/0 match=80000040/4",
                    b"pick=5/0/0 match=80000041/0", b"pick=5/0/0 match=40/0", b"pick=5/0/4 match=80000040/0"):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                decode(base + taken + bad)

    def test_reject_bad_wire_extension(self):
        for extra in (WIRE, WIRE + FIFO, FIFO + WIRE + SID, EXTRA + b"private", EXTRA + SID, SKIPPED,
                      WIRE + FIFO + SKIPPED.split(b"rx=0\n")[1], SKIPPED.split(b"sid st=")[0] + SID):
            with self.subTest(extra=extra), self.assertRaises(ValueError):
                decode(LINK + extra)
        for old, new in ((b"wire st=2", b"wire st=0"), (b"aux=1a503", b"aux=0"), (b"aux=1a503", b"aux=20000"),
                         (b"gsts=0", b"gsts=1"), (b"evt=0", b"evt=ffffffff"), (b"q=1/2/3", b"q=1/2"),
                         (b"rx=140", b"rx=100000000"), (b"sid st=2", b"sid st=-8"), (b"cr=400", b"cr=0"),
                         (b"1033", b"1036"), (b"pick=0", b"pick=64"), (b"pick=0/2", b"pick=0/1"),
                         (b"pick=0/2", b"pick=0/31"), (b"0/2/3", b"0/2/256"), (b"match=0", b"match=1")):
            with self.subTest(new=new), self.assertRaises(ValueError):
                decode(LINK + EXTRA.replace(old, new))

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
        self.assertIn("GHWPARAMS0 mode=0 device only", decode(SUCCESS + USB.replace(b"408002", b"408000")))
        for count_in, count_out, fit in ((3, 3, "sufficient"), (2, 3, "insufficient"), (3, 2, "insufficient")):
            cap = count_in << 18 | (count_in + count_out) << 12
            row = USB.replace(b"20e000", f"{cap:x}".encode())
            self.assertIn(f"Single-port ACM endpoint counts {fit}", decode(SUCCESS + row))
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
        for mode, label in ((1, "host only"), (3, "reserved")):
            row = wrong.replace(b"20e000", b"0").replace(b"408002", f"40800{mode}".encode())
            self.assertIn(f"GHWPARAMS0 mode={mode} {label}", decode(SUCCESS + row))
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
