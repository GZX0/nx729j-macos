"""Check the two added files and verify all other NGPUADD2 records remain intact."""
from pathlib import Path
import gzip
import plistlib
import runpy
import struct
import unittest
from unittest.mock import MagicMock, Mock, patch
import zlib

ROOT = Path(__file__).resolve().parents[1]
R = runpy.run_path(str(ROOT / "scripts/nx729j-rotation-image.py"))


def addon(first="original"):
    out = bytearray(24)
    for i in range(374):
        key = ((first if not i else f"other/{i}").encode() + b"\0")
        content = zlib.compress(b"a")
        out += struct.pack("<IIQQ",len(key),0o644,1,len(content))
        out += key + bytes(-len(key)%8) + content + bytes(-len(content)%8)
    struct.pack_into("<8sIIQ",out,0,b"NGPUADD2",374,0,len(out))
    return out


class RotationImage(unittest.TestCase):
    def test_preferred_single_encode_single_output(self):
        # A small synthetic FAT uses the real R5 allocation, menu and addon logic.
        # Stub the device-specific kernel checks and the outer EFI compression.
        w = R["wifi"]
        original = addon()
        fixture = runpy.run_path(str(ROOT / "tests/test_nx729j_wifi_image.py"))["r5_source_menu"]
        menu = w["edit_menu"](fixture(), revision=5)
        links = [w["END"]] * 8 + [0] * 80
        raw = bytearray(w["offset"](len(links)))
        items = [(entry, b"immutable") for entry in w["FIXED_PAYLOADS"] if entry != w["ADDON"]]
        items += [(w["ADDON"], original), (w["KERNEL"], b"old"), (w["ADT"], b"tree"), (w["MENU"], menu)]
        for (pos, name), content in items:
            first = links.index(0, 2)
            links[first] = w["END"]
            raw[pos:pos+12] = name
            struct.pack_into("<H", raw, pos+26, first)
            w["replace_file"](raw, links, (pos, name), [first], content)

        def file(data):
            obj = Mock()
            obj.read_bytes.return_value = data
            obj.stat.return_value.st_size = len(data)
            return obj

        def tables(data):
            return list(struct.unpack_from(f"<{len(links)}I", data, w["FAT"][0]))

        def encode(header, prefix, dtb, data):
            body = gzip.compress(prefix + data, mtime=0) + dtb
            return header[:8] + struct.pack("<I", len(body)) + header[12:] + body

        source = file(b"R5")
        stage = (b"owner-staged-apps=1 owner-dataprotect=1 uefi-watchdog=1 gpu-pool=0\0"
                 b"nx-lfw\0" + b"".join(R["REQUIRED"]))
        target = MagicMock()
        target.exists.return_value = False
        write = target.open.return_value.__enter__.return_value.write
        target.read_bytes.side_effect = lambda: write.call_args.args[0]
        noop = lambda *a, **kw: None
        stubs = dict(R5_SHA=w["sha"](b"R5"), R5_ADDON_SHA=w["sha"](original),
                     WLAN_ADT_SHA=w["sha"](b"tree"), tables=tables,
                     repack=dict(PREFIX=32, read_image=lambda *a: (bytes(4096), bytes(32)+raw, b"dtb")),
                     unpack=bytearray, encode=Mock(side_effect=encode), wifi_revision=lambda _: 5,
                     check_r5_kernel=noop, check_ssh_kernel=noop, check_battery_kernel=noop,
                     check_control_kernel=noop, check_native_hidpi_kernel=noop,
                     check_simple_keystore_kernel=noop, prepare_kernel=lambda raw, old, data, *a, **kw: data)
        with patch.dict(w["build"].__globals__, **stubs), patch.dict(w, R5_ADDON_SHA=w["sha"](original)), \
                patch.dict(R["build_preferred"].__globals__, client_check=noop), patch("builtins.print"):
            digest = R["build_preferred"](source, file(stage), file(b"worker"), target,
                                          kernel_sha256=w["sha"](stage), worker_sha256=w["sha"](b"worker"))
        stubs["encode"].assert_called_once()
        target.open.assert_called_once_with("xb")
        write.assert_called_once()
        self.assertEqual(w["sha"](write.call_args.args[0]), digest)
        packed = stubs["encode"].call_args.args[3]
        fat = tables(packed)
        self.assertEqual(w["sha"](w["read_file"](packed, fat, w["MENU"])[1]), R["PREFERRED_MENU_SHA"])
        new = w["read_file"](packed, fat, w["ADDON"])[1]
        self.assertEqual(new[24:len(original)], original[24:])
        self.assertEqual(set(R["entries"](new)) - set(R["entries"](original)), {R["JOB"], R["BINARY"]})

    def test_preferred_rejects_invalid_worker_or_unpinned_profile(self):
        worker = Mock()
        worker.stat.return_value.st_size = 16384
        worker.read_bytes.return_value = bytes(16384)
        with self.assertRaisesRegex(ValueError, "worker digest"):
            R["build_preferred"](None, None, worker, kernel_sha256="1"*64, worker_sha256="2"*64)
        with self.assertRaisesRegex(ValueError, "online desktop"):
            R["wifi"]["build"](None, None, preferred_rotation=Mock())
        with self.assertRaisesRegex(ValueError, "output already exists"):
            R["build_preferred"](None, None, worker, Path(__file__), kernel_sha256="1"*64, worker_sha256="2"*64)

    def test_cli_keeps_legacy_and_direct_inputs_separate(self):
        main = R["main"]
        args = ["base", "worker", "out", "--worker-sha256", "w"]
        direct, legacy = Mock(), Mock()
        with patch.dict(main.__globals__, build_preferred=direct, pack=legacy), patch("sys.stderr"):
            main(args + ["--kernel", "stage", "--kernel-sha256", "k"])
            main(args + ["--cpu-sha256", "c"])
            for extra in ([], ["--kernel", "stage"], ["--cpu-sha256", "c", "--kernel-sha256", "k"],
                          ["--kernel", "stage", "--kernel-sha256", "k", "--cpu-sha256", "c"]):
                with self.assertRaises(SystemExit):
                    main(args + extra)
        direct.assert_called_once_with(Path("base"), Path("stage"), Path("worker"), Path("out"),
                                       kernel_sha256="k", worker_sha256="w")
        legacy.assert_called_once_with(Path("base"), "c", Path("worker"), "w", Path("out"))

    def test_records(self):
        base=addon()
        original=bytes(base)
        with self.assertRaises(ValueError):
            R["append_files"](base,b"unused")
        with patch.dict(R["wifi"], R5_ADDON_SHA=R["sha"](base)):
            output=R["append_files"](base,b"worker-test")
        self.assertEqual(base,original)
        self.assertEqual(output[24:len(base)],original[24:])
        files=R["entries"](output)
        self.assertEqual(len(files),376)
        self.assertEqual(files[R["BINARY"]][0],0o755)
        self.assertEqual(files[R["JOB"]][0],0o644)
        daemon=plistlib.loads(R["service"]())
        self.assertEqual(daemon["Label"],R["LABEL"])
        self.assertEqual(daemon["ProgramArguments"],["/private/var/ngpu/"+R["BINARY"]])
        self.assertTrue(daemon["RunAtLoad"])
        self.assertFalse(daemon["KeepAlive"])
        self.assertEqual(daemon["UserName"],"root")

    def test_reject(self):
        for name in (R["JOB"], R["BINARY"], "other/42", "../bin/other", "/Library/other"):
            base=addon(name)
            with patch.dict(R["wifi"], R5_ADDON_SHA=R["sha"](base)), self.assertRaises(ValueError):
                R["append_files"](base,b"unused")
        with self.assertRaises(ValueError):
            R["entries"](addon()[:-1])
        with self.assertRaises(ValueError):
            R["enable"](b"modified profile",b"old")
        with self.assertRaises(ValueError):
            R["client_check"](bytes(32768),R["sha"](bytes(32768)))

    def test_source_is_pinned(self):
        builder=runpy.run_path(str(ROOT / "scripts/build-nx729j-rotation.py"))
        self.assertEqual(builder["LABEL"],R["LABEL"])
        self.assertIn("NX729JRotationABI", (ROOT / "package/nx729j-rotation/DesktopRotation.mm").read_text())
        self.assertIn('PE_parse_boot_argn("-nxr"', (ROOT / "package/LegacyDisplayProbe.cpp").read_text())
        self.assertIn("nxrot, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED", (ROOT / "package/BootDiagExport.c").read_text())
        wf=(ROOT / ".github/workflows/package.yml").read_text()
        self.assertIn("name: nx729j-rotation",wf)
        self.assertIn("age -r \"$AGE_RECIPIENT\" -o nx729j-rotate.zst.age",wf)


if __name__ == "__main__":
    unittest.main()
