"""Offline negative controls for the installed-Data desktop checker."""
from pathlib import Path
import runpy
import struct
import unittest
from unittest.mock import Mock, patch

M = runpy.run_path(str(Path(__file__).resolve().parents[1] / "scripts/check-nx729j-desktop.py"))


class DesktopCheck(unittest.TestCase):
    def test_gmu_sqe_and_zap_must_belong_to_one_desktop_object(self):
        # Use the builder's page and size layout, with dummy, non-firmware
        # payloads. The first ends at a page edge so its .quad spills over.
        gmu, sqe = b"G" * 4093, b"S" * 5124
        zap = b"ZAP".ljust(M["ufs"]["ZAP_BYTES"], b"Z")
        digest = M["sha"]
        pins = (("GMU", len(gmu), digest(gmu)), ("SQE", len(sqe), digest(sqe)))
        slot = M["ufs"]["nx729j_zap_slot"]

        def record(blob):
            row = blob + bytes(-len(blob) % 8) + struct.pack("<Q", len(blob))
            return row + bytes(-len(row) % 4096)

        def fixture(at):
            header = bytearray(at)
            objects = record(gmu) + record(sqe) + record(zap)
            struct.pack_into("<II", header, 16, 1, 72)
            struct.pack_into("<II16s16xQQ", header, 32, 0x19, 72, b"__DATA_CONST", at, len(objects))
            return bytes(header) + objects

        def verify(image):
            return slot(image, zap, installed=True, desktop=True)

        with patch.dict(slot.__globals__, A740_DESKTOP=pins, NX729J_ZAP=digest(zap)):
            for at in (4096, 40960):
                image = fixture(at)
                self.assertEqual(verify(image), at + 16384)
                self.assertEqual(verify(bytearray(image)), at + 16384)
                for blob in (gmu, sqe):
                    for offset in (image.index(blob), image.index(blob) + len(blob) - 1,
                                   image.index(blob) + ((len(blob)+7) & ~7)):
                        corrupt = bytearray(image)
                        corrupt[offset] ^= 1
                        with self.assertRaises(ValueError):
                            verify(corrupt)
                    with self.assertRaisesRegex(ValueError, "ambiguous"):
                        verify(image + blob)
                # A segment enclosing only SQE and ZAP must be rejected.
                bad = bytearray(image)
                struct.pack_into("<QQ", bad, 72, at+8192, len(image)-at-8192)
                with self.assertRaisesRegex(ValueError, "outside constant data"):
                    verify(bad)
                self.assertEqual(slot(bad, zap, installed=True), at+16384)

    def test_android_v4_has_signature_space_and_no_v0_id(self):
        data = bytearray(8192)
        struct.pack_into("<I", data, 8, 3900)
        struct.pack_into("<I", data, 1580, 4096)
        with self.assertRaisesRegex(ValueError, "signature padding"):
            M["transport"](data)
        data += bytes(4096)
        data[-1] = 1
        with self.assertRaisesRegex(ValueError, "signature padding"):
            M["transport"](data)
        data[-1] = 0
        data[576] = 1
        with self.assertRaisesRegex(ValueError, "legacy identifier"):
            M["transport"](data)

    def test_no_firmware_selection_from_a_mislabeled_image(self):
        with self.assertRaisesRegex(ValueError, "Actions job"):
            M["board_kernel"](b"wrong", M["sha"](b"stage"), b"")
        with self.assertRaisesRegex(ValueError, "incorrect board ZAP"):
            M["board_kernel"](b"stage", M["sha"](b"stage"), bytes(M["ufs"]["ZAP_BYTES"]))

    def test_board_firmware_and_settings_are_separate_requirements(self):
        firmware = b"NxPhoneFixture"
        swap = Mock(return_value=b"stage" + firmware)
        policy = Mock()
        with patch.dict(M["ufs"], NX729J_ZAP=M["sha"](firmware), ZAP_BYTES=len(firmware),
                        with_nx729j_zap=swap), patch.dict(M["wifi"], check_simple_keystore_kernel=policy):
            def run(payload):
                return M["board_kernel"](payload, M["sha"](payload), firmware)
            self.assertEqual(run(b"stage"), b"stage" + firmware)
            policy.assert_called_once_with(b"stage", screen_settings=True)
            self.assertEqual(run(b"stage" + firmware), b"stage" + firmware)
            swap.assert_called_once_with(b"stage", firmware)
            with self.assertRaisesRegex(ValueError, "ambiguous board"):
                run(firmware + firmware)
            policy.side_effect = ValueError("settings disabled")
            with self.assertRaisesRegex(ValueError, "settings disabled"):
                run(b"stage" + firmware)


if __name__ == "__main__":
    unittest.main()
