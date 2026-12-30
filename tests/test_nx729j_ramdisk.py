"""Negative fixtures and the optional owner-provided NX729J ramdisk."""
import importlib.util
import io
import os
from pathlib import Path
import runpy
import struct
import unittest

ROOT = Path(__file__).resolve().parents[1]
ram = runpy.run_path(str(ROOT / "scripts/nx729j_ramdisk.py"))
names = tuple(ram["MODULES"])
LZ4 = importlib.util.find_spec("lz4") is not None


def entry(name, data=b"", mode=0o100644, links=1):
    fields = (1, mode, 0, 0, links, 0, len(data), 0, 0, 0, 0, len(name)+1, 0)
    head = b"070701" + b"".join(b"%08x" % n for n in fields) + name + b"\0"
    return head + bytes(-len(head) % 4) + data + bytes(-len(data) % 4)


def image(raw):
    header = bytearray(4096)
    struct.pack_into("<8sII", header, 0, b"VNDRBOOT", 4, 4096)
    struct.pack_into("<I", header, 2096, 2128)
    struct.pack_into("<I", header, 24, len(raw) + 4)
    return bytes(header) + b"\x02\x21\x4c\x18" + raw


class VendorModules(unittest.TestCase):
    def test_newc(self):
        paths = [b"lib/modules/" + n.encode() + b".ko" for n in names]
        data = bytearray(b"".join(entry(path, bytes([i])*65) for i, path in enumerate(paths)))
        trailer = entry(b"TRAILER!!!")
        files = ram["selected"](data + trailer)
        self.assertEqual(files, {n: bytes([i])*65 for i, n in enumerate(names)})
        with self.assertRaises(ValueError):
            ram["verify"](files)
        for bad in (data, data+trailer+b"\0", data+trailer[:-1], data+entry(paths[0])+trailer,
                    entry(b"../a")+data+trailer, entry(b"a//b")+data+trailer,
                    entry(b"a\0b")+data+trailer, b"070702"+data[6:]+trailer, trailer,
                    b"070701"+b"f"*104+trailer, bytes(200), data[1:]):
            with self.assertRaises(ValueError):
                ram["selected"](bad)
        tail = data[len(entry(paths[0], bytes(65))):]+trailer
        for head in (entry(paths[0], bytes(65), links=2), entry(paths[0], bytes(65), mode=0o120777),
                     entry(paths[0], bytes(63)), entry(paths[0], bytes(65))[:-1]+b"X"):
            with self.assertRaises(ValueError):
                ram["selected"](head+tail)

    @unittest.skipUnless(LZ4, "requires lz4")
    def test_legacy(self):
        import lz4.block
        raw = lz4.block.compress(b"test", store_size=False)
        block = struct.pack("<I", len(raw)) + raw
        packed = image(block * 2)
        self.assertEqual(ram["archive"](io.BytesIO(packed)), b"testtest")
        for bad in (packed[:4095], packed[:-1], packed[:4096]+b"oops"+packed[4100:],
                    image(block+b"1"), image(block*33), image(b"\0"*10), image(b"\xff"*10),
                    image(struct.pack("<I", 12)+b"\xff"*12)):
            with self.assertRaises(ValueError):
                ram["archive"](io.BytesIO(bad))

    @unittest.skipUnless(LZ4 and os.environ.get("NX729J_ADSP_MODEM"), "requires HyperOS4 images")
    def test_real(self):
        path = Path(os.environ["NX729J_ADSP_MODEM"]).with_name("vendor_boot.img")
        with path.open("rb") as f:
            files = ram["selected"](ram["archive"](f))
        report = ram["verify"](files)
        self.assertFalse(report["hardware_sampled"])
        self.assertEqual(report["scale_per_c"], 1024)
        self.assertEqual((report["decimation"], report["settle_us"]), (1360, 200))
        self.assertEqual(report["die_adc"], {
            "table_sha256":"2b86d2da4f00a553fff67b4de324927ff0da93a2baf51d5edd3a9e751112e10c",
            "reference_uv":1875000, "full_scale":28900, "settle_us":15, "points":12})
        self.assertEqual(report["voltage_adc"], {
            "reference_uv":1875000, "full_scale":28900, "prescale":[1, 3],
            "max_code":32767, "pack_voltage_verified":False})
        controller = files["qcom-spmi-adc5-gen3"]
        scale = files["qcom-vadc-common"]
        for where in (0xb88+8, 0xbc0+32*0x8e+8, 0xbc0+32*0x8f+24):
            bad = bytearray(controller)
            bad[where] ^= 1
            with self.assertRaises(ValueError):
                ram["voltage_profile"](bad, scale)
        for where in (0x654, 0x658, 0x5028, 0x4db8, 0x28c5, 0x28cc, 0x28ec, 0x28f4):
            bad = bytearray(scale)
            bad[where] ^= 1
            with self.assertRaises(ValueError):
                ram["voltage_profile"](controller, bad)
        self.assertEqual(len(report["matched_modules"]), 17)
        self.assertEqual(report["adsp_link"], {"ucsi_notice_bytes": 24, "cci_offset": 12,
                         "orientation_offset": 16, "resume_body": "destination",
                         "smem_host": 2, "smem_items": [606, 613, 634]})
        for name, offsets in (("ucsi_glink", (0x18bc, 0x18c4, 0x19b4, 0x19d8, 0x1b04,
                                              0x1b28, 0x1da4, 0x1dac)),
                              ("qrtr", (0x4e74, 0x4e78, 0x4ed8, 0x4ef8, 0x4f00, 0x4f04, 0x4f08)),
                              ("sysmon_subsystem_stats", (0x1614, 0x1618, 0x163c, 0x1640,
                                                          0x1668, 0x166c, 0x1c5c, 0x1ca8))):
            for offset in offsets:
                bad = bytearray(files[name])
                bad[offset] ^= 1
                with self.assertRaisesRegex(ValueError, name):
                    ram["link_profile"]({**files, name: bad})
        self.assertEqual(report["alarms"], {"gen2_stages":[0,1,1,2,2,3,3,3],
                                            "dac_max_mc":[119375,159375,159375], "lite_hw_trips":2})
        self.assertEqual(report["fan"], {"period_ns":40000,"duty_step_ns":8000,"gate_ns":500000000,
                                         "raw_multiplier":40, "display_offsets":[13000,16000,19000],
                                         "calibrated_ppr":None})
        self.assertIn("qti_battery_charger", report["matched_modules"])
        self.assertEqual(report["pmic_get"], {
            "capacity_rounding": "nearest", "temperature_scale": 100, "usb_temperature": [50, 10],
            "fields": {"cycles": [48, 15], "pmic_raw": [48, 32], "smb1_raw": [48, 33],
                       "smb2_raw": [48, 34], "series_delta_raw": [48, 35],
                       "usb_present": [50, 15], "usb_type_raw": [50, 11]}})
        self.assertIn("bcl_pmic5", report["matched_modules"])
        self.assertEqual(report["bcl"], {"ibat_ua_per_code": [78127, 93753],
                                          "vbat_uv_per_code": 49827, "threshold_major": 4})
        self.assertIn("qcom-pdc", report["matched_modules"])
        self.assertEqual(report["pdc_rising"], {"gic_type": 1, "pin_type": 6})
        self.assertEqual(report["pdc_spi"], {
            "resource": 1, "intid_bias": 32, "word_bits": 32, "edge_bit": 0, "level_bit": 1,
            "locked_rmw": True, "reset_value": None, "hardware_verified": False})
        # Exercise the profile itself so that digest checks do not hide
        # insufficient constraints on lock or MMIO call relocations.
        for offset in (0x1618, 0x1704, 0x1710, 0x1740, 0x20c4, 0x20ec, 0x20f0, 0x2104, 0x2110,
                       0x2118, 0x211c, 0x212c, 0x2154, 0x2160, 0x2164, 0x2168, 0x2174, 0x2178,
                       0x2194, 0x219c, 0x21d0, 0x21e0, 0x2248, 0x224c, 0x22d4, 0x22d8,
                       0x3c28 + 12, 0x50e0 + 16, 0x5110 + 12, 0x5158 + 16, 0x51a0 + 16,
                       0x5248 + 16, 0x5260 + 12, 0x7ccf, 0x7d67):
            bad = bytearray(files["qcom-pdc"])
            bad[offset] ^= 1
            with self.subTest(offset=offset), self.assertRaisesRegex(ValueError, "qcom-pdc"):
                ram["pdc_spi_profile"](bad)
        self.assertIn("socinfo", report["matched_modules"])
        self.assertEqual(report["rpc"], {"message_bytes":40, "metadata_tail":484, "sensor_pd":2,
                                         "arg_align":128, "reply_bytes":[16,24], "final_flags":[0,3]})
        for name in names:
            with self.assertRaisesRegex(ValueError, name):
                ram["verify"]({**files, name: files[name][:-1]})
