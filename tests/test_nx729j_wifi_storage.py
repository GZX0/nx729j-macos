"""Read-only Wi-Fi UFS tests. NX729J_WIFI_IMAGE optionally selects an A17 modem.img."""
import ctypes as c
import errno
import hashlib
import io
import os
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
FW = runpy.run_path(str(ROOT / "tests/test_nx729j_wifi_firmware.py"))
CC, Caps, SHA256 = (FW[k] for k in ("CC", "Caps", "SHA256"))
PCI, TCSR = FW["PCI"], FW["TCSR"]
AMSS, REGDB, BDF, PHY = (FW[k] for k in ("AMSS", "REGDB", "BDF", "PHY"))
DISK = c.CFUNCTYPE(c.c_int, c.c_uint64, c.c_void_p, c.c_size_t)
MASK = (1 << 64) - 1


@unittest.skipUnless(CC, "requires a C11 compiler")
class WifiStorage(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory(dir=ROOT if os.name == "nt" else None)
        cls.addClassCleanup(tmp.cleanup)
        folder = Path(tmp.name)
        pkg = ROOT / "package"
        source = (pkg / "AdspFirmware.c").read_text(encoding="utf-8")
        (folder / "WifiStorage.inc").write_text(
            source[source.index("struct partition {"):source.index("static int mountPartition(")], encoding="utf-8")
        compiler = [CC, "cc"] if Path(CC).stem == "zig" else [CC]
        lib = folder / ("storage.dll" if os.name == "nt" else "storage.so")
        flags = ["-dynamiclib"] if sys.platform == "darwin" else ["-shared"]
        flags += ["-Wl,--export-all-symbols"] if os.name == "nt" else ["-fPIC"]
        subprocess.run([*compiler, "-std=c11", "-O2", "-UNDEBUG", "-Wall", "-Wextra", "-Werror",
                        *flags, "-DNX729J_WCN=1", "-I", folder, "-I", pkg, pkg / "FatVolume.c",
                        pkg / "NxWifiFirmware.c", ROOT / "tests/nx729j_wifi_storage_host.c", "-o", lib],
                       cwd=folder, check=True, env=dict(os.environ, TMP=str(folder), TEMP=str(folder)))
        cls.api = api = c.CDLL(str(lib))
        if os.name == "nt":
            import _ctypes
            cls.addClassCleanup(_ctypes.FreeLibrary, api._handle)
        api.storage_configure.argtypes = [c.c_uint64, c.c_uint64, c.c_uint, DISK, SHA256]
        api.storage_configure.restype = None
        api.storage_finish.argtypes = [c.c_void_p, c.c_size_t]
        outputs = [c.POINTER(c.c_void_p), c.POINTER(c.c_size_t)]
        api.nx_wifi_amss_stage.argtypes = outputs
        api.nx_wifi_storage_read.argtypes = [c.c_uint32, c.c_uint32, c.POINTER(Caps), c.c_int, *outputs]

    def check(self, stream, expected, part=None, caps=None, *, pci=PCI, tcsr=TCSR, fault=0,
              first=0x100000077, blocks=None, fail_at=None, flip=None, lookups=1, expected_hash=None):
        reads = []
        hashed = []

        @DISK
        def read(at, out, size):
            reads.append(at)
            if len(reads) == fail_at:
                return 0
            stream.seek(at)
            block = bytearray(stream.read(size))
            if len(block) != size:
                return 0
            if flip is not None and at <= flip < at + size:
                block[flip - at] ^= 1
            c.memmove(out, bytes(block), size)
            return 1

        @SHA256
        def sha(data, size, out):
            digest = hashlib.sha256(c.string_at(data, size)).digest()
            hashed.append((size, digest.hex()))
            c.memmove(out, digest, len(digest))
            return 0

        if blocks is None:
            blocks = stream.seek(0, 2) // 4096
        self.api.storage_configure(first, blocks, fault, read, sha)
        data, size = c.c_void_p(1), c.c_size_t(123)
        if part is None:
            result = self.api.nx_wifi_amss_stage(data, size)
        else:
            result = self.api.nx_wifi_storage_read(pci, tcsr, caps, part, data, size)
        self.assertEqual(result, expected)
        if result:
            self.assertEqual((data.value, size.value), (None, 0))
        else:
            self.assertTrue(data.value and size.value)
            self.assertEqual(hashed, [expected_hash])
            self.assertEqual(hashlib.sha256(c.string_at(data, size.value)).hexdigest(), expected_hash[1])
        self.assertEqual(self.api.storage_finish(data, size), lookups)
        if not lookups:
            self.assertFalse(reads)
        return len(reads)

    def test_before_io(self):
        stream = io.BytesIO(bytes(4096))
        self.check(stream, errno.EINVAL, AMSS, Caps(), lookups=0)
        self.check(stream, errno.ENODEV, AMSS, pci=0, lookups=0)
        self.check(stream, errno.ENODEV, AMSS, tcsr=0, lookups=0)
        for bid in (5, 0x1ff, 0xffffffff):
            self.check(stream, errno.ENOENT, BDF, Caps(2, 4, bid, TCSR), lookups=0)
        self.check(stream, errno.EINVAL, REGDB, lookups=0)
        for failure in (3, 4, 5):
            self.check(stream, errno.ENXIO, fault=failure, lookups=int(failure == 3))
        for first, count in ((0, 0), (0, MASK // 4096 + 1), (MASK, 2)):
            self.assertEqual(self.check(stream, self.api.storage_type_error(), first=first, blocks=count), 0)
        data, size = c.c_void_p(1), c.c_size_t(123)
        self.assertEqual(self.api.nx_wifi_amss_stage(None, size), errno.EINVAL)
        self.assertEqual(self.api.nx_wifi_storage_read(PCI, TCSR, None, AMSS, data, None), errno.EINVAL)
        self.assertEqual((data.value, size.value), (None, 0))

    def test_fail_closed(self):
        malformed = self.api.storage_type_error()
        self.check(io.BytesIO(bytes(4096)), malformed)
        tiny = FW["synthetic"]("amss20.bin", b"truncated")
        for fail in (1, 2):
            self.check(tiny, errno.ENOMEM, fault=fail)
        self.check(tiny, errno.EIO, fail_at=1)
        self.check(tiny, errno.EIO, fail_at=2)
        self.check(tiny, malformed)
        self.check(FW["synthetic"]("amss.bin", b"other"), errno.EIO)
        self.check(FW["synthetic"]("regdb.bin", bytes(24278)), self.api.storage_auth_error(),
                   REGDB, Caps(2, 4, 1, TCSR))

    @unittest.skipUnless(os.environ.get("NX729J_WIFI_IMAGE"), "optional local A17 image")
    def test_local_a17(self):
        with Path(os.environ["NX729J_WIFI_IMAGE"]).open("rb") as stream:
            volume = FW["INV"]["FirmwareVolume"](stream)
            files = {name: (cluster, size) for name, directory, cluster, size in volume.directory("image", "kiwi")
                     if not directory}
            cluster, size = files["bdwlan.elf"]
            default = Caps(2, 4, 0xff, TCSR)
            start = volume.data_start + (cluster - 2) * volume.cluster_size
            self.check(stream, self.api.storage_type_error(), BDF, default, flip=start)
            self.check(stream, self.api.storage_auth_error(), BDF, default, flip=start + 1024)
            self.check(stream, 0, BDF, default, expected_hash=(size, volume.digest(cluster, size, None)))
            for part, name in ((AMSS, "amss20.bin"), (REGDB, "regdb.bin"), (BDF, "bdwlan.e01"),
                               (PHY, "phy_ucode20.elf")):
                cluster, size = files[name]
                expected = size, volume.digest(cluster, size, None)
                caps = None if part == AMSS else Caps(2, 4, 1, TCSR)
                self.check(stream, 0, part, caps, expected_hash=expected)
                if part != AMSS:
                    continue
                reads = self.check(stream, 0, expected_hash=expected)
                self.assertEqual(size, 6008896)
                self.check(stream, errno.EIO, fail_at=reads)
                start = volume.data_start + (cluster - 2) * volume.cluster_size
                self.check(stream, self.api.storage_type_error(), flip=start)
                self.check(stream, self.api.storage_auth_error(), flip=start + 1024)
                self.check(stream, self.api.storage_auth_error(), AMSS, flip=start + 1024)
                # No stale failed request or shared ADSP cache survives.
                self.check(stream, 0, expected_hash=expected)


if __name__ == "__main__":
    unittest.main()
