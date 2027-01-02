"""Offline negative controls for the installed-Data desktop checker."""
from pathlib import Path
import runpy
import struct
import unittest
from unittest.mock import Mock, patch

M = runpy.run_path(str(Path(__file__).resolve().parents[1] / "scripts/check-nx729j-desktop.py"))


class DesktopCheck(unittest.TestCase):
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
