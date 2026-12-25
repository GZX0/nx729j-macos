"""USB reader protocol and the 256 GB device geometry. No device I/O."""
from pathlib import Path
import tempfile
import runpy
import struct
import tomllib
import unittest
from unittest.mock import Mock

ROOT = Path(__file__).resolve().parents[1]
reader = runpy.run_path(str(ROOT / "scripts/nx729j-pe.py"))
layout = tomllib.loads((ROOT / "board.toml").read_text())["userdata"]


def prefix(data, head=None):
    header = bytearray(4096)
    struct.pack_into("<8sIIQQ4I", header, 0, b"SHLOG001", 5, 168, 0x1234,
                     layout["last_lba"] + 1 - 8192, 8192, 1, 32, len(data))
    if head is not None:
        struct.pack_into("<IIQ", header, 148, 1, 0, head)
    return header + data.ljust(131072, b"\0")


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
