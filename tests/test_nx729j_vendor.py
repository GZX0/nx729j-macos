"""Validate the read-only sensor audit independently of the kernel build."""
import io
import json
import os
from pathlib import Path
import runpy
import struct
import unittest

D = runpy.run_path(str(Path(__file__).resolve().parents[1] / "scripts/nx729j_vendor.py"))
IMAGE = Path(os.environ.get("NX729J_ADSP_MODEM", "missing")).with_name("super.img")


class SparseTests(unittest.TestCase):
    @staticmethod
    def data():
        def chunk(kind, count, payload):
            return struct.pack("<2H2I", kind, 0, count, len(payload)+12) + payload
        return (struct.pack("<I4H4I", 0xed26ff3a, 1, 0, 28, 12, 4096, 3, 4, 0)
                + chunk(0xcac1, 1, b"A"*4096) + chunk(0xcac2, 1, b"abcd")
                + chunk(0xcac3, 1, b"") + chunk(0xcac4, 0, b"0000"))

    def test_unaligned(self):
        s = D["Sparse"](io.BytesIO(self.data()))
        self.assertEqual(s.read(4093, 9), b"AAAabcdab")
        self.assertEqual(s.read(8191, 3), b"d\0\0")
        for args in [(-1, 1), (2, -1), (1, 12288), (12288, 1), (4096, 1 << 28)]:
            with self.assertRaises(ValueError):
                s.read(*args)

    def test_reject_damage(self):
        data = self.data()
        for payload in (data[:10], data[:-1], data + b" ", b"\0" + data[1:],
                        data[:28] + b"\0" + data[29:], data[:36] + bytes(4) + data[40:]):
            with self.assertRaises(ValueError):
                D["Sparse"](io.BytesIO(payload))
        with self.assertRaises(ValueError):
            D["Vendor"](D["Sparse"](io.BytesIO(data)))

    def test_ambiguous_profile(self):
        with self.assertRaises(ValueError):
            json.loads('{"config":0,"config":{}}', object_pairs_hook=D["unique"])
        with self.assertRaises(ValueError):
            D["parse_profiles"]({})


@unittest.skipUnless(IMAGE.is_file(), "requires local HyperOS4 super.img")
class RetailSensors(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        try:
            import lz4.block  # noqa: F401
        except ImportError:
            raise unittest.SkipTest("lz4 is required for vendor_a sensor files")
        cls.files = D["read_sensor_files"](IMAGE, D["REQUIRED"])

    def test_profile_conclusions(self):
        p = D["parse_profiles"](self.files)
        self.assertEqual(p["checked_files"], 11)
        self.assertFalse(p["detected"] or p["calibration_imported"] or p["selected_motion_chip"])
        candidates = p["candidates"]
        self.assertEqual(len(candidates), 7)
        self.assertEqual(candidates["stk3a7x_0"]["slave_config"], "0x48")
        for name in ("icm4x6xx_0", "lsm6dso_0"):
            self.assertEqual(candidates[name]["axes"], ["-x", "-y", "+z"])
            self.assertEqual(candidates[name]["irq"], 84)
            self.assertEqual((candidates[name]["hardware_id"], candidates[name]["rigid_body"]), (0, 0))
        self.assertEqual(candidates["ak0991x_0"]["axes"], ["+x", "+y", "+z"])

    def test_selector_bus_and_orientation_must_match(self):
        def wrong(file, path, new):
            name = "kailua_" + file + ".json"
            obj = json.loads(self.files[name])
            target = obj
            for key in path[:-1]:
                target = target[key]
            target[path[-1]] = new
            with self.assertRaises(ValueError):
                D["parse_profiles"]({**self.files, name: json.dumps(obj).encode()})
        wrong("mtp_icm4x6xx", ("icm4x6xx_0_platform", ".orient", "x", "data"), "+x")
        wrong("mtp_ak991x_0", ("config", "hw_platform"), ["Surf"])
        wrong("icm4x6xx", ("config", "soc_id"), ["519"])
        wrong("icm4x6xx", ("icm4x6xx_0_platform", ".config", "rigid_body_type", "data"), "1")
        wrong("lps22df_0", ("lps22df_0", ".pressure", ".config", "hw_id", "data"), "1")
        wrong("aw9610x_1", ("aw9610x_1_platform", ".config", "dri_irq_num", "data"), "19")
        wrong("lsm6dso_0", ("lsm6dso_0_platform", ".config", "i3c_address", "data"), "11")
        wrong("stk3a7x_0", ("stk3a7x_0", ".proximity", ".config", "is_dri", "type"), "str")
        wrong("stk3a7x_0", ("stk3a7x_0_platform", ".config", "bus_instance", "data"), "4")
        wrong("ak991x_0", ("ak0991x_0_platform", ".config", "slave_config", "data"), "72")

    def test_metadata_integrity(self):
        with IMAGE.open("rb") as f:
            image = D["Sparse"](f)
            class Broken:
                size = image.size
                def read(self, pos, count):
                    data = bytearray(image.read(pos, count))
                    if pos == offset:
                        data[42] ^= 1
                    return bytes(data)
            for offset in (4096, 12288):
                with self.assertRaises(ValueError):
                    D["Vendor"](Broken())
