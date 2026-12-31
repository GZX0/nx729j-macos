"""Check the two added files and verify all other NGPUADD2 records remain intact."""
from pathlib import Path
import plistlib
import runpy
import struct
import unittest
from unittest.mock import patch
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
