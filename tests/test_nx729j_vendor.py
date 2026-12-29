"""Validate the read-only sensor audit independently of the kernel build."""
import io
import json
import os
from pathlib import Path
import runpy
import shutil
import struct
import subprocess
import tempfile
import unittest
import zlib

D = runpy.run_path(str(Path(__file__).resolve().parents[1] / "scripts/nx729j_vendor.py"))
IMAGE = Path(os.environ.get("NX729J_ADSP_MODEM", "missing")).with_name("super.img")
MODEM = IMAGE.with_name("modem.img")
CC = os.environ.get("CC") or shutil.which("clang") or shutil.which("gcc") or shutil.which("zig")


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

    def test_ssc_elves_reject_wrong_map_and_bytes(self):
        read = D["_ssc_elf"]
        with IMAGE.open("rb") as f:
            fs = D["Vendor"](D["Sparse"](f))
            for bad in ("", "sscrpcd", "../bin/sscrpcd", "lib64/libcdsprpc.so", "bin/sscrpcd\x00"):
                with self.assertRaises(ValueError):
                    read(fs, bad)
            self.assertEqual(len(D["SSC_ELFS"]), 9)
            for path,(size, blocks, _, _, _) in D["SSC_ELFS"].items():
                folder, file = path.encode().split(b"/")
                nid = fs.entries(fs.entries(fs.root)[folder][0])[file][0]
                # The original data- and directory-reader bounds remain unchanged.
                with self.assertRaises(ValueError):
                    fs.inode(nid, False)
                raw = fs.raw
                trace = []
                fault = None
                def observe(off,n):
                    trace.append((off,n))
                    block = raw(off,n)
                    if len(trace) == fault:
                        return block[:-1]+bytes([block[-1]^0x01]) if n != 4096 else bytes(n)
                    return block
                fs.raw = observe
                data = read(fs,path)
                self.assertEqual(len(data), size)
                self.assertTrue(D["_ssc_needed"](data))
                for damaged in (data[:64],data[:54]+bytes(4)+data[58:]):
                    with self.assertRaises(ValueError):
                        D["_ssc_needed"](damaged)
                count = len(trace)
                self.assertEqual([n for _,n in trace[-blocks:]], [4096]*blocks)
                for fault in (count-blocks, count-blocks+1, count):
                    trace.clear()
                    with self.subTest(path=path, fault=fault), self.assertRaises(ValueError):
                        read(fs,path)
                    if fault == count-blocks:
                        self.assertEqual(len(trace),fault)  # never follow a changed map
                fs.raw = raw

    def test_ssc_protocol_reject_unreviewed_offsets(self):
        with IMAGE.open("rb") as f:
            fs = D["Vendor"](D["Sparse"](f))
            api, client = (D["_ssc_elf"](fs,"lib64/"+p) for p in ("libsnsapi.so","libssc.so"))
        audit = D["_ssc_qmi"]
        self.assertEqual(audit(api,client)["service"],400)
        for offset in (0x1740bc,0x670f8,0x67140,0x16a030,0x16b2d0):
            changed = bytearray(api)
            changed[offset] ^= 1
            with self.subTest(offset=offset), self.assertRaises(ValueError):
                audit(changed,client)
        for bad in (client[:64], api, bytes(len(client))):
            with self.assertRaises(ValueError):
                audit(api,bad)

    def test_accessory_headers_and_damage(self):
        files = D["accessory_files"](IMAGE)
        out = D["parse_accessories"](files)
        self.assertEqual(out["checked_files"], 9)
        self.assertEqual(out["trigger"]["expected_id"], "0x20226205")
        self.assertEqual(out["tfa"]["profile_count"], 20)
        self.assertFalse(out["tfa"]["chip_read"] or out["programmed"])
        self.assertEqual(out["haptic"]["waveforms_per_table"], 4)
        for name, content in files.items():
            for bad in (content[:-1], content+bytes(1), content[:19], bytes(8)+content[8:]):
                with self.subTest(name=name, size=len(bad)), self.assertRaises(ValueError):
                    D["parse_accessories"]({**files, name: bad})
            with self.assertRaises(ValueError):
                D["parse_accessories"]({k:v for k,v in files.items() if k != name})
        # Internal damage must not pass even with a valid outer checksum.
        for role, offsets in (("reg", (8, 20, 24, 32, 36, 40, 60, 64, 66)),
                              ("bt", (24, 30, 60, 64, 68)), ("fw", (24, 60, 64, 68, 72))):
            for off in offsets:
                data = bytearray(files[f"aw9620x_{role}_0.bin"])
                data[off] ^= 1
                struct.pack_into("<I", data, 0, sum(data[4:]))
                with self.subTest(role=role, off=off), self.assertRaises(ValueError):
                    D["check_shoulder"](bytes(data), role)
        for key in ("haptic_ram.bin", "haptic_rtp.bin"):
            for off in range(2, 21):
                data = bytearray(files[key])
                data[off] ^= 1
                struct.pack_into(">H", data, 0, sum(data[2:]) & 65535)
                with self.subTest(image=key, off=off), self.assertRaises(ValueError):
                    D["check_haptics"](bytes(data))
        for off in (16,32,40,42,44,46,50,54,58,59,60,66,370,372,378,678,680,682,1578,1674,
                    1903,1907,1919,1947,3204,3254):
            data = bytearray(files["tfa98xx.cnt"])
            data[off] ^= 1
            struct.pack_into("<I", data, 10, zlib.crc32(data[14:]))
            with self.subTest(amp=off), self.assertRaises(ValueError):
                D["check_tfa"](bytes(data))

    def test_catalog(self):
        with IMAGE.open("rb") as stream:
            files = D["Vendor"](D["Sparse"](stream)).sensors()
        self.assertEqual(len(files), 67)
        packs = D["sensor_packs"](dict(reversed(list(files.items()))))
        self.assertEqual({soc:len(data) for soc, data in packs.items()}, {519:131415, 536:128209})
        for soc, pack in packs.items():
            selected, offset = {}, 0
            while offset < len(pack):
                end = pack.index(b"\0", offset)
                name = pack[offset:end].decode("ascii")
                size, = struct.unpack_from("<I", pack, end+1)
                self.assertNotIn(name, selected)
                offset = end+5+size
                selected[name] = pack[end+5:offset]
                self.assertEqual(selected[name], files[name])
            self.assertEqual(offset, len(pack))
            self.assertEqual("kailua_akmlib.json" in selected, soc == 519)
            self.assertNotIn("kailua_dynamic_sensors_template.json", selected)
            self.assertEqual(len(selected), 52 if soc == 519 else 51)
            self.assertTrue(set(D["REQUIRED"]) <= selected.keys())
        for name, data in files.items():
            with self.subTest(name=name), self.assertRaises(ValueError):
                D["sensor_packs"]({**files, name: data[:-1]+bytes([data[-1]^1])})
        for name in ("../soc.json", "backup.json", "sns_reg_config\x00"):
            with self.assertRaises(ValueError):
                D["sensor_packs"]({name if k=="sns_reg_config" else k:v for k,v in files.items()})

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

    @unittest.skipUnless(MODEM.is_file(), "requires local HyperOS4 modem.img")
    def test_protection_domains(self):
        p = D["audit_images"](IMAGE, MODEM)
        self.assertEqual(p["catalog"], {"verified_json":66, "version":31,
                                         "mtp_json_by_soc":{"519":51,"536":50}, "applied":False})
        self.assertEqual(p["listeners"], ["sscrpcd sensorspd", "sensors.qti"])
        self.assertEqual(p["ssc_clients"], {
            "verified_elf": 9, "boot_slpi_present": "sdsp", "boot_slpi_absent": "adsp",
            "data_client": "libssc.so", "selected": None, "executed": False,
            "qmi": {"service":400, "major":1, "minor":3, "max_payload":1000,
                    "response_body":25, "report_body":1016, "report_client_required":True,
                    "apss":1, "no_wakeup":1}})
        self.assertEqual(p["domains"]["msm/adsp/sensor_pd"], {"instance":74, "services":["tms/servreg"]})
        files = D["read_domains"](MODEM)
        self.assertEqual(len(files), 6)
        with self.assertRaises(ValueError):
            D["parse_domains"]({k:v for k,v in files.items() if k != "battmgr.jsn"})
        for path, value in ((("sr_domain","qmi_instance_id"), 400), (("sr_domain","qmi_instance_id"), 74.0),
                            (("sr_domain","subdomain"), "audio_pd"), (("sr_service",0,"service"), "sensors"),
                            (("sr_service",0,"service_data_valid"), 1), (("sr_service",0,"provider"), "sns"),
                            (("sr_service",0,"service_data"), False), (("sr_version","major"), 2)):
            doc = json.loads(files["adsps.jsn"])
            field = doc
            for key in path[:-1]:
                field = field[key]
            field[path[-1]] = value
            with self.subTest(path=path), self.assertRaises(ValueError):
                D["parse_domains"]({**files, "adsps.jsn":json.dumps(doc).encode()})

    @unittest.skipUnless(CC and MODEM.is_file(), "requires C11 compiler and modem.img")
    def test_real_locator_answers_match_modem(self):
        kit = Path(__file__).resolve().parents[1] / "package"
        domains = D["parse_domains"](D["read_domains"](MODEM))
        expected = sorted(f"{s} {domain} {d['instance']}" for domain,d in domains.items() for s in d["services"])
        services = ("tms/servreg", "avs/audio", "gps/gps_service", "sns/sensors", "qsh/sensors", "sensors/registry")
        compiler = [CC, "cc"] if Path(CC).stem == "zig" else [CC]
        with tempfile.TemporaryDirectory(dir=kit.parent if os.name == "nt" else None) as folder:
            exe = Path(folder) / ("locator.exe" if os.name == "nt" else "locator")
            subprocess.run([*compiler, "-std=c11", "-UNDEBUG", "-Wall", "-Wextra", "-Werror",
                            "-I", kit, kit / "QcomQrtr.c", kit.parent / "tests/nx729j_sensors_servloc.c", "-o", exe],
                           cwd=folder, env=dict(os.environ, TMP=folder, TEMP=folder), check=True)
            actual = subprocess.check_output([exe, *services], cwd=folder, timeout=10).decode("ascii").splitlines()
            self.assertEqual(sorted(actual), expected)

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
