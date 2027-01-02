"""USB reader protocol and the 256 GB device geometry. No device I/O."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import runpy
import struct
import tomllib
import unittest
from unittest.mock import Mock

ROOT = Path(__file__).resolve().parents[1]
reader = runpy.run_path(str(ROOT / "scripts/nx729j-pe.py"))
layout = tomllib.loads((ROOT / "board.toml").read_text())["userdata"]
CC = os.environ.get("CC") or shutil.which("clang") or shutil.which("gcc")
if not CC and Path(os.environ.get("CXX", "")).stem == "zig":
    CC = os.environ["CXX"]


def prefix(data, head=None):
    header = bytearray(4096)
    struct.pack_into("<8sIIQQ4I", header, 0, b"SHLOG001", 5, 168, 0x1234,
                     layout["last_lba"] + 1 - 8192, 8192, 1, 32, len(data))
    if head is not None:
        struct.pack_into("<IIQ", header, 148, 1, 0, head)
    return header + data.ljust(131072, b"\0")


def slot_header(written=1, uptime=4):
    data = prefix(b"messages")
    struct.pack_into("<10I", data, 48, 33, 16, 509, written, uptime, written, 0, 0, 0, 2)
    data[88:91] = b"tag"
    return data


def sample():
    frame = bytearray(reader["REPORT_SIZE"])
    struct.pack_into("<QII", frame, 0, 0x1234, 1, 4)
    struct.pack_into("<4I", frame, 16, 0, 4, 1, 12)
    return frame


def touch_sample():
    frame = bytearray(reader["TOUCH_SIZE"])
    struct.pack_into("<QII", frame, 0, 0x1234, 1, 4)
    struct.pack_into("<4I2i5I", frame, 16, 0, 4, 1, 6, -12, -3, 143, 1, 3, 2, 5)
    return frame


TOUCH_ROW = b"[nx touch] step=6 error=-12 hid=-3 frames=143 bad=1 contacts=3 sent=2 io=5"
WCN_ROW = (b"[wifi] st=3 v8=1a v0=2 gdsc=80000001 off=3f0 gpio=030201 "
           b"ltssm=100 id=123417cb lnk=00000042 phy=3")
WCN_ZERO = (b"[wifi] st=-1 v8=0 v0=0 gdsc=0 off=0 gpio=000000 "
            b"ltssm=0 id=00000000 lnk=00000000 phy=0")
WCN_TAIL = (b" pins=000000 pwr=0 pcs=0 dbg0=0 dbg1=0 ep=00000000 ms=0 wlan=00000000"
            b" perst=00000000 clkreq=00000000 rails=0 rsc=00000000 tcs=0/0/0/0 rsctest=0/0/0")


def wcn_sample():
    frame = bytearray(640)
    struct.pack_into("<QII", frame, 0, 0x1234, 1, 4)
    struct.pack_into("<3Ii9I", frame, 16, 0, 4, 1, 3, 0x1a, 2, 0x80000001, 0x3f0, 0x030201,
                     0x100, 0x123417cb, 0x42, 3)
    return frame


class Reader(unittest.TestCase):
    def test_geometry(self):
        size = (layout["last_lba"] + 1 - layout["first_lba"]) * layout["lba_bytes"]
        source = (ROOT / "package/nx729j-pe/init.c").read_text()
        self.assertIn(f"#define SIZE_BYTES {size:#x}ULL", source)
        self.assertIn(f'logbuf[6] != {layout["last_lba"] + 1 - 8192:#x}', source)

    def test_message_formats(self):
        decode = reader["decode"]
        self.assertEqual(decode(prefix(b"panic"))[1], b"panic")
        self.assertEqual(decode(prefix(b"short", 5))[1], b"short")
        ring = b"new" + b"." * 131069
        self.assertEqual(decode(prefix(ring, (1 << 32) + 3))[1], ring[3:] + b"new")

    def test_reject_untrusted_header_and_short_read(self):
        decode = reader["decode"]
        for offset in (0, 8, 12, 24, 32, 36, 40, 44, 148, 156):
            data = prefix(b"a", 1)
            struct.pack_into("<I", data, offset, 0xffffffff)
            with self.assertRaises(ValueError):
                decode(data)
        with self.assertRaises(ValueError):
            decode(prefix(b"short")[:-1])

    def test_no_unknown_bytes_requested(self):
        for state in (b"zero", b"nonzero", b"unreadable"):
            link = Mock()
            link.read_until.return_value = b"NXPE window " + state + b"\n"
            reader["collect"](link, None)
            link.write.assert_called_once_with(b"window\n")
            link.read.assert_not_called()

    def test_read_only_after_matching_response(self):
        link = Mock()
        link.read_until.return_value = b"NXPE window shlog\n"
        header = b"NXPE messages 135168\n"
        link.read.return_value = header + prefix(b"OK")
        reader["collect"](link, None)
        link.read.assert_called_once_with(135168 + len(header))
        self.assertEqual([c.args[0] for c in link.write.call_args_list], [b"window\n", b"messages\n"])

    def test_short_transfer_restarts_entire_frame(self):
        link = Mock()
        header = b"NXPE messages 135168\n"
        link.read_until.side_effect = [b"NXPE window shlog\n", b"NXPE 1 Linux 6.18+ userdata=matched uptime=5 cpus=8\n"]
        link.read.side_effect = [header + prefix(b"stale")[:-1], header + prefix(b"complete")]
        with tempfile.TemporaryDirectory() as folder:
            output = Path(folder) / "log.txt"
            reader["collect"](link, output)
            self.assertEqual(output.read_bytes(), b"complete")
        self.assertEqual([c.args[0] for c in link.write.call_args_list],
                         [b"window\n", b"messages\n", b"status\n", b"messages\n"])

    def test_verified_capture_compares_the_header_and_ring(self):
        header = b"NXPE messages 135168\n"
        data = prefix(b"same")
        for pos in (16, 4096, len(data) - 1, None):
            link = Mock()
            link.read_until.return_value = b"NXPE window shlog\n"
            second = bytearray(data)
            if pos is not None:
                second[pos] ^= 1
            link.read.side_effect = [header + data, header + second]
            with tempfile.TemporaryDirectory() as folder:
                output = Path(folder) / "verified.txt"
                if pos is None:
                    reader["collect"](link, output, verify=True)
                    self.assertEqual(output.read_bytes(), b"same")
                else:
                    with self.assertRaises(ValueError):
                        reader["collect"](link, output, verify=True)
                    self.assertFalse(output.exists())
            self.assertEqual(link.read.call_count, 2)

    def test_verification_requires_a_log(self):
        link = Mock()
        link.read_until.return_value = b"NXPE window zero\n"
        with self.assertRaises(ValueError):
            reader["collect"](link, None, verify=True)
        link.read.assert_not_called()

    def test_refusal_never_retried_or_saved(self):
        link = Mock()
        link.read_until.return_value = b"NXPE window shlog\n"
        link.read.return_value = b"NXPE no-log\n"
        with tempfile.TemporaryDirectory() as folder:
            output = Path(folder) / "log.txt"
            with self.assertRaises(ValueError):
                reader["collect"](link, output)
            self.assertFalse(output.exists())
        self.assertEqual(link.read.call_count, 1)

    def test_optional_counters_are_part_of_verified_capture(self):
        header = b"NXPE slots 1696\n"
        data = b"NXPE messages 135168\n" + slot_header()
        for changed in (False, True):
            link = Mock()
            link.read_until.return_value = b"NXPE window shlog\n"
            second = sample()
            if changed:
                second[28] ^= 1
            link.read.side_effect = [data, header + sample(), data, header + second]
            with tempfile.TemporaryDirectory() as folder:
                out, slots = Path(folder) / "msg", Path(folder) / "slots"
                if changed:
                    with self.assertRaises(ValueError):
                        reader["collect"](link, out, verify=True, slots=slots)
                    self.assertFalse(out.exists() or slots.exists())
                else:
                    reader["collect"](link, out, verify=True, slots=slots)
                    self.assertEqual(out.read_bytes(), b"messages")
                    self.assertIn(b"#slot 0 t=4s\n[swap] valid=12", slots.read_bytes())
                    with self.assertRaises(FileExistsError):
                        reader["collect"](link, None, slots=slots)
            self.assertEqual([c.args[0] for c in link.write.call_args_list],
                             [b"window\n", b"messages\n", b"slots\n"] * 2)

    def test_slot_header_and_frame_checks(self):
        decode = reader["decode_slots"]
        for offset in (16, 48, 52, 56, 60, 64, 72, 76, 80, 84):
            data = slot_header()
            data[offset] ^= 1
            with self.assertRaises(ValueError):
                decode(sample(), data)
        for pos in (0, 8, 12, 16, 20, 25, 52, -1):
            frame = sample()
            frame[pos] ^= 128
            with self.assertRaises(ValueError):
                decode(frame, slot_header())
        with self.assertRaises(ValueError):
            decode(sample()[:-1], slot_header())

    def test_touch_is_optional_and_verified_before_any_output(self):
        data = b"NXPE messages 135168\n" + slot_header()
        slots = b"NXPE slots 1696\n" + sample()
        touch = b"NXPE touch 544\n" + touch_sample()
        for changed in (False, True):
            link = Mock()
            link.read_until.return_value = b"NXPE window shlog\n"
            second = bytearray(touch)
            if changed:
                second[len(b"NXPE touch 544\n") + 56] ^= 1
            link.read.side_effect = [data, slots, touch, data, slots, second]
            with tempfile.TemporaryDirectory() as folder:
                out, gpu, hid = [Path(folder) / name for name in ("msg", "slots", "touch")]
                with self.assertRaises(FileExistsError):
                    reader["collect"](link, out, verify=True, slots=gpu, touch=out)
                if changed:
                    with self.assertRaises(ValueError):
                        reader["collect"](link, out, verify=True, slots=gpu, touch=hid)
                    self.assertFalse(any(Path(folder).iterdir()))
                else:
                    reader["collect"](link, out, verify=True, slots=gpu, touch=hid)
                    self.assertEqual(out.read_bytes(), b"messages")
                    self.assertNotIn(b"[nx touch]", gpu.read_bytes())
                    self.assertEqual(hid.read_bytes().splitlines()[-1], TOUCH_ROW)
                    self.assertNotIn(b"[swap]", hid.read_bytes())
                self.assertEqual([c.args[0] for c in link.write.call_args_list],
                                 [b"window\n", b"messages\n", b"slots\n", b"touch\n"] * 2)

    def test_touch_matches_same_slot_and_rejects_bad_frames(self):
        for pos, value in ((0, 0), (16, 1), (20, 3), (24, 0), (24, 2), (-1, 1)):
            report = touch_sample()
            report[pos] = value
            with self.assertRaises(ValueError):
                reader["decode_slots"](report, slot_header(), touch=True, reference=sample())
        with self.assertRaises(ValueError):
            reader["decode_slots"](touch_sample()[:-1], slot_header(), touch=True)
        with tempfile.TemporaryDirectory() as folder:
            link = Mock()
            link.read_until.return_value = b"NXPE window shlog\n"
            link.read.side_effect = [b"NXPE messages 135168\n" + slot_header(), b"NXPE no-slots\n"]
            with self.assertRaises(ValueError):
                reader["collect"](link, None, touch=Path(folder) / "touch")
            self.assertFalse(any(Path(folder).iterdir()))
            self.assertEqual([c.args[0] for c in link.write.call_args_list], [b"window\n", b"messages\n", b"touch\n"])

    def test_wcn_alone_never_requests_window_or_messages(self):
        head = b"NXPE wcn 640\n"
        for changed in (False, True):
            with tempfile.TemporaryDirectory() as folder:
                path = Path(folder) / "wcn"
                link = Mock()
                second = wcn_sample()
                if changed:
                    second[32] ^= 1
                link.read.side_effect = [head + wcn_sample(), head + second]
                if changed:
                    with self.assertRaises(ValueError):
                        reader["collect"](link, None, verify=True, wcn=path)
                    self.assertFalse(path.exists())
                else:
                    reader["collect"](link, None, verify=True, wcn=path)
                    self.assertIn(b"gpio80=1 gpio82=2 gpio94=3", path.read_bytes())
                    self.assertIn(b"root_id=0x123417cb", path.read_bytes())
                    self.assertIn(b"root port", path.read_bytes())
                    with self.assertRaises(FileExistsError):
                        reader["collect"](link, None, wcn=path)
                self.assertEqual([c.args[0] for c in link.write.call_args_list], [b"wcn\n", b"wcn\n"])

    def test_wcn_invalid_and_different_boot_samples(self):
        decode = reader["decode_wcn"]
        for pos, value in ((0, 0), (8, 0), (12, 2), (16, 1), (24, 0), (24, 2),
                           (28, 17), (28, 2), (40, 0), (44, 0x400), (44, 0xff), (48, 4), (636, 1)):
            frame = wcn_sample()
            struct.pack_into("<I", frame, pos, value)
            with self.assertRaises(ValueError):
                decode(frame)
        with self.assertRaises(ValueError):
            decode(wcn_sample()[:-1])
        with self.assertRaises(ValueError):
            decode(wcn_sample(), slot_header(written=2))
        for key, reference in (("slots", sample()), ("touch", touch_sample())):
            reference[20] = 3
            with self.assertRaises(ValueError):
                decode(wcn_sample(), slot_header(), **{key: reference})

    def test_wcn_combined_verification_covers_all_frames(self):
        full = [b"NXPE messages 135168\n" + slot_header(), b"NXPE slots 1696\n" + sample(),
                b"NXPE touch 544\n" + touch_sample(), b"NXPE wcn 640\n" + wcn_sample()]
        with tempfile.TemporaryDirectory() as folder:
            paths = [Path(folder) / name for name in ("msg", "slots", "touch", "wcn")]
            link = Mock()
            link.read_until.return_value = b"NXPE window shlog\n"
            link.read.side_effect = full * 2
            reader["collect"](link, paths[0], True, *paths[1:])
            self.assertEqual(paths[0].read_bytes(), b"messages")
            self.assertIn(b"valid=12", paths[1].read_bytes())
            self.assertIn(TOUCH_ROW, paths[2].read_bytes())
            self.assertEqual(paths[3].read_bytes(), reader["decode_wcn"](wcn_sample()))
            self.assertEqual([c.args[0] for c in link.write.call_args_list],
                             [b"window\n", b"messages\n", b"slots\n", b"touch\n", b"wcn\n"] * 2)


# The host test drives the real reader through a replacement for its sole
# pread. Neither Linux device files nor the USB gadget are compiled in.
HARNESS = r"""
#define NXPE_SLOT_TEST
#include "init.c"
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif
static int read_slot(int fd, uint32_t seq, char *buf) {
    (void)fd; (void)seq;
    return fread(buf, 1, SLOT_BYTES, stdin) != SLOT_BYTES;
}
int main(int argc, char **argv) {
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    enum sample_kind kind = argc == 1 ? SLOTS : !strcmp(argv[1], "touch") ? TOUCH : WCN;
    if (fread(logbuf, 1, PREFIX, stdin) != PREFIX || samples(0, kind)) return 1;
    if (kind == WCN) return fwrite(&wcn_report, 1, sizeof wcn_report, stdout) != sizeof wcn_report;
    if (kind == TOUCH) return fwrite(&touch_report, 1, sizeof touch_report, stdout) != sizeof touch_report;
    return fwrite(&report, 1, sizeof report, stdout) != sizeof report;
}
"""


@unittest.skipUnless(CC, "a C compiler is required to exercise the gadget's slot parser")
class SlotParser(unittest.TestCase):
    def test_filtered_ring_and_validation(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            source = root / "test.c"
            source.write_text(HARNESS)
            exe = root / ("slots.exe" if os.name == "nt" else "slots")
            compiler = [CC, "cc"] if Path(CC).stem == "zig" else [CC]
            subprocess.run([*compiler, "-std=c11", "-Wall", "-Wextra", "-Werror", "-I",
                            ROOT / "package/nx729j-pe", source, "-o", exe], check=True, cwd=root)

            def row(seq, seconds):
                return (f"#slot {seq} t={seconds}s tag=tag\n"
                        f"[timebase] frequency=19200000 physical={4660 + 19200000 * seconds} virtual=0\n"
                        "time=5s idle=1s IRQ=200 monitor=20 lost=0 root=1 procs=159 free=100\n"
                        "[swap stats] validated 12 kicks 24 refused(in flight 0 not ready 0 no head 0 latch 0) "
                        "fence waits 0 copy 12 blank 0 flips 0 latches 0 retires 11 slow 0\n"
                        "[gpu recovery] hangs 4 restarts 3 failed 1 fence 34 status 0 far deadbeef\n"
                        "[gpu tables] mode 1 aperture 0/0 check 0 | cp 0 cpu 2 made 4 freed 1 live 3\n"
                        "[gpu fault-irq] n=2 last=800000 seen=800000 gx=0\n"
                        "[gpu bring-up] stage ab rows 40\n"
                        "GB01 2 Z1/4 i0.0.0 m0.0.0 a0.0.0 s0 f0\n"
                        "GB09 2 Z6/4 i0.0.0 m0.0.0 a-13.0.0 s0 f0\n"
                        "[mem] max=8000MiB actual=8000MiB sane=7900MiB | wire=10(1MiB) "
                        "active=100(2MiB) inactive=4(0MiB) free=124(4MiB)\n"
                        "[gpu ibs] submissions=125 ibs=42\n"
                        "[bo memory] system 15 BOs 12 spans, refused 4 (last e00002bd), live 256 MiB (peak 512) | kernel 9 BOs\n"
                        "[gpu client text] private\n\0[gpu ibs] submissions=999\n").encode().ljust(65536, b"X")

            def run(blob, *args):
                return subprocess.run([exe, *args], input=blob, stdout=subprocess.PIPE, cwd=root)

            data = slot_header()
            blob = data + row(0, 4)
            result = run(blob)
            self.assertEqual(result.returncode, 0)
            text = reader["decode_slots"](result.stdout, data)
            for word in (b"procs=159", b"retires=11", b"hangs=4", b"cpu=2", b"seen=0x800000",
                         b"stage=0xab", b"stage=6", b"auth=-13", b"free=124", b"submissions=125",
                         b"[bo memory] live_mib=256 peak_mib=512 refused=4"):
                self.assertIn(word, text)
            for word in (b"private", b"deadbeef", b"999", b"e00002bd"):
                self.assertNotIn(word, text)

            battery = (b"[adsp nxbat] boot=0000000000001234 seq=0 t=4 st=10 err=-22 qrtr=3 phase=6 "
                       b"percent=83 usb=1 details=1 status=2 uv=7829200 ua=-300500 decic=293\n")
            empty = battery.split(b"percent=")[0]+b"percent=-1 usb=-1 details=0\n"
            desk = (b"[nx desk] boot=0000000000001234 seq=0 t=4 off=1 swap=94/93 waits=80 "
                    b"gpu=78/77 cpu=10 fail=0 touch=9/4 keys=17 host=2\n")

            def prefixed(lines):
                return blob.replace(b"[timebase]", lines+b"[timebase]", 1)[:len(blob)]

            for args in ((), ("touch",), ("wcn",)):
                original = run(blob, *args)
                for lines in (empty, battery, empty+desk, battery+desk):
                    current = run(prefixed(lines), *args)
                    self.assertEqual((current.returncode, current.stdout), (0, original.stdout))
                for bad in (desk, battery+battery, battery+desk+desk, battery+b"private\n",
                            battery.replace(b"1234", b"1235"), empty.replace(b"seq=0", b"seq=01"),
                            battery.replace(b"percent=83", b"percent=-1"), battery.replace(b"usb=1", b"usb=-1"),
                            battery+desk.replace(b"host=2", b"host=7"), empty+desk.replace(b"t=4", b"t=5"),
                            empty+desk.replace(b"94/93", b"4294967296/1")):
                    invalid = run(prefixed(bad), *args)
                    self.assertEqual((invalid.returncode, invalid.stdout), (1, b""))

            cached = (b"[gpu zap] stage=9 init=0 setup=0 auth=0 secure=0 irq=2 last=800000 seen=800000 "
                      b"hangs=4 restarts=3 failed=1 board=3 step=0")
            def with_zap(zap):
                return prefixed(empty+desk).replace(b"[mem]", zap+b"\n[mem]", 1)[:len(blob)]
            current = reader["decode_slots"](run(with_zap(cached)).stdout, data)
            self.assertIn(b"[zap] stage=9 init=0 setup=0 auth=0 secure=0", current)
            for invalid in (cached[:-1], cached+b" private", cached.replace(b"auth=0", b"auth=-13"),
                            cached.replace(b"irq=2", b"irq=4294967296"), cached.replace(b"stage=9", b"stage=10")):
                self.assertEqual(run(with_zap(invalid)).stdout, result.stdout)

            def touch_blob(line):
                return blob.replace(b"\ntime=", b"\n" + line + b"\ntime=", 1)[:len(blob)]

            with_wcn = touch_blob(TOUCH_ROW + b"\n[wifi-note] private\n" + WCN_ROW + b"\n[wifi] unrelated")
            self.assertEqual(run(with_wcn).stdout, result.stdout)
            self.assertEqual(run(with_wcn, "touch").stdout, touch_sample())
            self.assertEqual(run(with_wcn, "wcn").stdout, wcn_sample())
            for st in (-7, -1, 1, 2):
                line = WCN_ZERO.replace(b"st=-1", f"st={st}".encode())
                for variant in ((line, line + WCN_TAIL) if st < 0 else (line,)):
                    capture = run(touch_blob(variant), "wcn")
                    text = reader["decode_wcn"](capture.stdout)
                    self.assertIn(f"[wifi] st={st} ".encode(), text)
                    self.assertNotIn(b"pins=", text)
            for missing in (blob, touch_blob(b"unrelated " + WCN_ROW), touch_blob(b"\0" + WCN_ROW)):
                text = reader["decode_wcn"](run(missing, "wcn").stdout)
                self.assertNotIn(b"[wifi]", text)
            for malformed in (WCN_ROW + b" ssid=private", WCN_ROW[:-1], WCN_ROW.replace(b"st=3", b"st=03"),
                              WCN_ROW.replace(b"st=3", b"st=10"), WCN_ROW.replace(b"3f0", b"3ff"),
                              WCN_ROW.replace(b"3f0", b"400"), WCN_ROW.replace(b"030201", b"030204"),
                              WCN_ROW.replace(b"80000001", b"1"), WCN_ROW.replace(b"1a", b"1A"),
                              WCN_ROW.replace(b"1a", b"100000000"), WCN_ZERO.replace(b"v8=0", b"v8=1"),
                              WCN_ZERO + WCN_TAIL.replace(b"pwr=0", b"pwr=1"), WCN_ZERO.replace(b"-1", b"-9")):
                capture = run(touch_blob(malformed + b"\n" + WCN_ROW), "wcn")
                self.assertEqual((capture.returncode, capture.stdout), (1, b""))
            with_touch = touch_blob(TOUCH_ROW)
            self.assertEqual(run(with_touch).stdout, result.stdout)
            self.assertEqual(run(with_touch, "touch").stdout, touch_sample())
            for absent in (blob, touch_blob(b"unrelated\n" + TOUCH_ROW), touch_blob(b"\0" + TOUCH_ROW)):
                capture = run(absent, "touch")
                self.assertEqual(capture.returncode, 0)
                self.assertNotIn(b"[nx touch]", reader["decode_slots"](capture.stdout, data, touch=True))
            limit = TOUCH_ROW.replace(b"-12", b"-2147483648").replace(b"-3", b"2147483647").replace(b"143", b"4294967295")
            self.assertIn(limit, reader["decode_slots"](run(touch_blob(limit), "touch").stdout, data, touch=True))
            for malformed in (TOUCH_ROW + b" x=12", TOUCH_ROW[:-1], TOUCH_ROW.replace(b"143", b"-2"),
                              TOUCH_ROW.replace(b"143", b"4294967296"), TOUCH_ROW.replace(b"-12", b"-2147483649"),
                              TOUCH_ROW.replace(b"-3", b"2147483648")):
                capture = run(touch_blob(malformed), "touch")
                self.assertEqual((capture.returncode, capture.stdout), (1, b""))
            for bad in (row(1, 4), row(0, 5), row(0, 4).replace(b"tag=tag", b"tag=old"),
                        row(0, 4).replace(b"physical=", b"physical=0 "), row(0, 4).replace(b"\0", b"!"),
                        row(0, 4)[:-1]):
                for args in ((), ("touch",), ("wcn",)):
                    result = run(data + bad, *args)
                    self.assertEqual((result.returncode, result.stdout), (1, b""))
            for written in (3, 61, 98, 601):
                data = slot_header(written, written)
                indices = [i for i in (0, 8, 16, 24, 32, 40, 48, 52, 60) if written - 509 <= i < written - 3]
                indices.extend(range(written - 3, written))
                raw = data + b"".join(row(i, i) for i in indices)
                result = run(raw)
                self.assertEqual(result.returncode, 0)
                text = reader["decode_slots"](result.stdout, data)
                self.assertEqual(text.count(b"#slot "), len(indices))
                capture = run(raw, "touch")
                text = reader["decode_slots"](capture.stdout, data, touch=True, reference=result.stdout)
                self.assertEqual(text.count(b"#slot "), len(indices))
                wcn = run(raw, "wcn")
                text = reader["decode_wcn"](wcn.stdout, data, result.stdout, capture.stdout)
                self.assertEqual(text.count(b"#slot "), len(indices))
