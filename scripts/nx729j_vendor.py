"""Read a bounded set of vendor_a files from the owner's NX729J HyperOS4 super.img.

Supports the observed 4 KiB sparse/LP/EROFS layouts only. No mounting, external
commands, image modifications or extraction onto disk. Unknown formats fail.
"""
import bisect
import hashlib
import json
from pathlib import Path
import re
import stat
import struct
import zlib


def check(condition, message):
    if not condition:
        raise ValueError(message)


def span(offset, size, limit):
    check(0 <= offset <= limit and 0 <= size <= min(1 << 20, limit - offset), "range outside image")


def exact(f, off, n):
    f.seek(off)
    data = f.read(n)
    check(len(data) == n, "truncated image")
    return data


class Sparse:
    def __init__(self, stream):
        self.f = stream
        end = stream.seek(0, 2)
        magic, major, _, header, desc, bs, blocks, chunks, _ = struct.unpack("<I4H4I", exact(stream, 0, 28))
        check(magic == 0xed26ff3a and major == 1 and bs == 4096 and 28 <= header <= 4096 and
              12 <= desc <= 4096 and 0 < chunks <= 65536 and 0 < blocks <= 1 << 27, "unknown sparse image")
        self.size = bs * blocks
        self.ranges, self.keys = [], []
        off, base = header, 0
        for _ in range(chunks):
            kind, _, count, stored = struct.unpack("<2H2I", exact(stream, off, 12))
            size = count * bs
            expect = {0xcac1: size, 0xcac2: 4, 0xcac3: 0, 0xcac4: 4}
            check(kind in expect and stored == desc + expect[kind] and off + stored <= end
                  and (size == 0) == (kind == 0xcac4), "invalid sparse chunk")
            if size:
                self.ranges.append((base, size, kind, off + desc))
                self.keys.append(base)
                base += size
            off += stored
        check(base == self.size and off == end, "inconsistent sparse size")

    def read(self, off, n):
        span(off, n, self.size)
        out = bytearray()
        while n:
            start, size, kind, file_off = self.ranges[bisect.bisect_right(self.keys, off) - 1]
            delta = off - start
            take = min(n, size - delta)
            if kind == 0xcac1:
                out.extend(exact(self.f, file_off + delta, take))
            elif kind == 0xcac2:
                pattern = exact(self.f, file_off, 4)
                out.extend((pattern * (take // 4 + 2))[delta % 4:delta % 4 + take])
            else:
                out.extend(bytes(take))
            off += take
            n -= take
        return bytes(out)


def digest(data, pos):
    return hashlib.sha256(data[:pos] + bytes(32) + data[pos + 32:]).digest()


class Vendor:
    def __init__(self, image):
        self.image = image
        geometry = image.read(4096, 52)
        magic, size, sha, capacity, slots, block = struct.unpack("<II32sIII", geometry)
        check(magic == 0x616c4467 and size == 52 and digest(geometry, 8) == sha and block == 4096
              and 0 < slots <= 4 and 128 <= capacity <= 1 << 20, "invalid LP geometry")
        meta = image.read(12288, capacity)
        magic, major, minor, hs, sha, tables, table_sha = struct.unpack_from("<IHHI32sI32s", meta)
        check(magic == 0x414c5030 and major == 10 and minor <= 2 and hs in (128, 256)
              and hs + tables <= capacity and digest(meta[:hs], 12) == sha and
              hashlib.sha256(meta[hs:hs + tables]).digest() == table_sha, "invalid LP metadata")

        def table(i, fmt):
            offset, count, width = struct.unpack_from("<III", meta, 80 + 12 * i)
            check(width == struct.calcsize(fmt) and offset + count * width <= tables, "invalid LP table")
            return list(struct.iter_unpack(fmt, meta[hs + offset:hs + offset + count * width]))

        parts = table(0, "<36sIIII")
        extents = table(1, "<QIQI")
        devices = table(3, "<QIIQ36sI")
        check(len(devices) == 1 and devices[0][3] == image.size, "expected one super device")
        selected = [p for p in parts if p[0].rstrip(b"\0") == b"vendor_a"]
        check(len(selected) == 1, "missing or ambiguous vendor_a")
        _, _, first, count, _ = selected[0]
        check(0 < count <= 256 and first + count <= len(extents), "invalid vendor_a extents")
        self.extents, self.size = [], 0
        for n, kind, sector, dev in extents[first:first + count]:
            check(n and not kind and not dev and sector >= devices[0][0] and
                  (sector + n) * 512 <= image.size, "invalid linear extent")
            check(not any(sector * 512 < start + length and start < (sector + n) * 512
                          for _, length, start in self.extents), "overlapping vendor_a extents")
            self.extents.append((self.size, n * 512, sector * 512))
            self.size += n * 512
        sb = self.raw(1024, 128)
        check(sb[:4] == b"\xe2\xe1\xf5\xe0" and sb[12] == 12, "expected 4 KiB EROFS")
        self.root = struct.unpack_from("<H", sb, 14)[0]
        self.meta = struct.unpack_from("<I", sb, 40)[0] * 4096
        check(0 < struct.unpack_from("<I", sb, 36)[0] * 4096 <= self.size, "invalid EROFS size")

    def raw(self, off, n):
        span(off, n, self.size)
        out = bytearray()
        for start, length, base in self.extents:
            if not n:
                break
            if off >= start + length:
                continue
            take = min(n, length - (off - start))
            out.extend(self.image.read(base + off - start, take))
            off += take
            n -= take
        check(not n, "short vendor_a read")
        return bytes(out)

    def inode(self, nid, directory):
        off = self.meta + 32 * nid
        inode = self.raw(off, 64)
        fmt, xattrs, mode, _, size, _, base = struct.unpack_from("<HHHHIII", inode)
        if fmt & 1:
            size = struct.unpack_from("<Q", inode, 8)[0]
        check(stat.S_IFMT(mode) == (stat.S_IFDIR if directory else stat.S_IFREG), "unexpected EROFS object")
        check(0 < size <= 65536, "unsupported sensor file size")
        inline = off + (64 if fmt & 1 else 32) + (12 + (xattrs - 1) * 4 if xattrs else 0)
        layout = fmt >> 1
        if not layout:
            return self.raw(4096 * base, size)
        if layout == 2:
            tail = size % 4096
            check(inline % 4096 + tail <= 4096, "invalid EROFS tail")
            prefix = self.raw(base * 4096, size - tail) if size > tail else b""
            return prefix + self.raw(inline, tail)
        # Only the compact, single physical LZ4 cluster form present on NX.
        check(layout == 3 and not directory and base == 1 and size <= 12288, "unsupported compressed inode")
        start = (inline + 7) & ~7
        head = self.raw(start, 16)
        check(head[:10] == bytes.fromhex("00000000010000000010"), "unsupported LZ4 map")
        block = 1 + struct.unpack_from("<I", head, 12)[0]
        blob = self.raw(block * 4096, 4096).lstrip(b"\0")
        try:
            import lz4.block
        except ImportError as exc:
            raise ValueError("lz4 is needed for this image, or supply an extracted etc/sensors directory") from exc
        try:
            decoded = lz4.block.decompress(blob, uncompressed_size=size)
        except lz4.block.LZ4BlockError as exc:
            raise ValueError("invalid LZ4 sensor file") from exc
        check(len(decoded) == size, "inconsistent EROFS file length")
        return decoded

    def entries(self, nid):
        contents = self.inode(nid, True)
        out = {}
        for offset in range(0, len(contents), 4096):
            block = contents[offset:offset + 4096]
            check(len(block) >= 12, "short EROFS directory")
            names = struct.unpack_from("<H", block, 8)[0]
            check(names % 12 == 0 and 12 <= names < len(block), "invalid EROFS directory")
            for pos in range(0, names, 12):
                child, begin, kind, _ = struct.unpack_from("<QHBB", block, pos)
                end = len(block) if pos + 12 == names else struct.unpack_from("<H", block, pos + 20)[0]
                check(names <= begin < end <= len(block), "invalid directory name")
                name = block[begin:end].rstrip(b"\0")
                check(name and len(name) <= 255 and b"\0" not in name and b"/" not in name
                      and name not in out, "invalid or repeated name")
                out[name] = (child, kind)
        return out

    def sensors(self, names=None):
        nid = self.root
        for part in (b"etc", b"sensors"):
            nid, kind = self.entries(nid).get(part, (0, 0))
            check(kind == 2, "missing vendor sensor directory")
        base = self.entries(nid)
        config, kind = base.get(b"config", (0, 0))
        check(kind == 2, "missing sensor configuration")
        files = self.entries(config)
        if names is None:
            entries = sorted(k for k in files if k not in (b".", b".."))
            check(len(entries) == 66 and all(re.fullmatch(rb"[a-z0-9_]{1,43}\.json", k) for k in entries),
                  "review sensor configuration directory")
            names = [k.decode("ascii") for k in entries] + ["sns_reg_config"]
        out = {}
        for name in names:
            folder = base if name == "sns_reg_config" else files
            target, kind = folder.get(name.encode("ascii"), (0, 0))
            check(kind == 1, "missing sensor file " + name)
            out[name] = self.inode(target, False)
        return out


ACCESSORY_FILES = ("tfa98xx.cnt", "haptic_ram.bin", "haptic_rtp.bin",
                   *(f"aw9620x_{kind}_{side}.bin" for kind in ("reg", "fw", "bt") for side in (0, 1)))


def accessory_files(image):
    """Only the nine reviewed global files, no device-specific persist data."""
    with Path(image).open("rb") as stream:
        fs = Vendor(Sparse(stream))
        directory, kind = fs.entries(fs.root).get(b"firmware", (0, 0))
        check(kind == 2, "missing vendor firmware directory")
        items = fs.entries(directory)
        files = {}
        for name in ACCESSORY_FILES:
            nid, kind = items.get(name.encode("ascii"), (0, 0))
            check(kind == 1, "missing accessory file " + name)
            files[name] = fs.inode(nid, False)
        return files


def check_shoulder(blob, role):
    """Review only. Never use header address 0x12 to choose the right bus."""
    check(role in ("reg", "fw", "bt") and 72 <= len(blob) <= 8192, "unknown AW9620x file")
    crc, header, kind, version, size, revision, model, reg, val, addr, *reserved = struct.unpack_from(
        "<6I8s7I", blob)
    check(crc == sum(blob[4:]) and header == 0x1000000 and version == 1 and size == len(blob)-60
          and addr == 0x12 and not any(reserved), "invalid AW9620x header or checksum")
    check((model, revision) == ((b"AW96208\0", 0x500) if role == "bt" else (b"AW96205\0", 0x60000)),
          "review AW9620x chip tag")
    if role == "reg":
        count = struct.unpack_from("<I", blob, 60)[0]
        check((kind, reg, val, count, size) == (0, 2, 4, 123, 4+6*123), "invalid AW96205 table size")
        words = dict(struct.iter_unpack("<HI", blob[64:]))
        check(len(words) == count and words.get(0x1a00) == 0x101 and words.get(0x4414) == 6
              and not ({0xff00, 0xff10, 0x4408, 0x4410, 0x1a18, 0x1a80, 0x1a84} & words.keys()),
              "review AW96205 scan, interrupt or command register")
    else:
        fields = struct.unpack_from("<3I", blob, 60)
        check((kind, reg, val) == (0x21, 0, 0) and fields[2] == size-12 and
              fields == ((0x1000100, 0x3800, 1968) if role == "bt" else (0x10001, 0, 6428)),
              "review AW9620x image layout")
        if role == "fw":
            check(struct.unpack_from("<I", blob, 72)[0] == 0x20001f00, "review AW96205 firmware prefix")


def check_haptics(blob):
    """Two A17 RAM tables use inclusive big-endian waveform boundaries."""
    check(21 <= len(blob) <= 8192, "invalid haptic RAM length")
    checksum, base, tag = struct.unpack_from(">HHB", blob)
    check(checksum == sum(blob[2:]) & 0xffff and base == 0x800 and tag in (1, 0x85),
          "invalid haptic RAM header or checksum")
    end = base+len(blob)-5
    start = base+17
    for first, last in struct.iter_unpack(">HH", blob[5:21]):
        check(start == first <= last <= end, "invalid haptic waveform extent")
        start = last+1
    check(start == end+1, "incomplete haptic waveform table")
    return tag


def check_tfa(blob):
    """Validate the A17 PM3 container indexes. No patch or calibration import."""
    check(58 <= len(blob) <= 65536 and blob[:6] == b"PM3_01", "unrecognized TFA container")
    size, crc = struct.unpack_from("<II", blob, 6)
    check(size == len(blob) and zlib.crc32(blob[14:]) == crc, "invalid TFA length or CRC")
    check(blob[16:24].rstrip(b"\0") == b"Nubia" and blob[32:40].rstrip(b"\0") == b"9874",
          "review TFA container target")
    ndev, nprof, live, p, q, marker = struct.unpack_from("<HHH3I", blob, 40)
    check((ndev, nprof, live, marker) == (2, 20, 0, 0x06a5a5a5), "invalid TFA index counts")

    def offset(ref, tag, length):
        pos = ref & 0xffffff
        check(ref >> 24 == tag and pos >= 58, "wrong TFA descriptor type or offset")
        span(pos, length, size)
        return pos

    def name(ref):
        pos = offset(ref, 3, 1)
        end = blob.find(b"\0", pos, pos+64)
        check(end > pos, "invalid TFA descriptor name")
        return blob[pos:end]

    common = None
    cursor = 58
    for dev, addr in zip((p, q), (0x35, 0x34)):
        start = offset(dev, 0, 12)
        count, bus, address, func, ident, label = struct.unpack_from("<BBBBII", blob, start)
        check(start == cursor and bus == func == ident == 0 and address == addr and
              name(label) == (b"P" if addr == 0x35 else b"Q"),
              "unexpected TFA device or bus")
        span(start+12, count*4, size)
        entries = struct.unpack_from(f"<{count}I", blob, start+12)
        cursor = start+12+4*count
        check(all(x >> 24 in (1, 2, 5, 16) for x in entries), "unknown TFA device entry")
        for ref in entries:
            if ref >> 24 in (2, 16):
                offset(ref, ref >> 24, 5 if ref >> 24 == 2 else 4)
        patches = [x for x in entries if x >> 24 == 5]
        check(len(patches) == 1, "review TFA patch count")
        pos = offset(patches[0], 5, 50)
        title, length = struct.unpack_from("<II", blob, pos)
        data = blob[pos+8:pos+50]
        check(name(title) == b"9874_dummy.patch" and length == 42 and data[:6] == b"PA1_00"
              and struct.unpack_from("<HI", data, 6) == (42, zlib.crc32(data[12:]))
              and data[20:28] == b"tfa9874\0" and data[36] == 0x74, "review TFA patch target")
        profiles = [x for x in entries if x >> 24 == 1]
        check(len(profiles) == nprof and (common is None or profiles == common),
              "inconsistent TFA profile lists")
        common = profiles
    labels = [b"receiver", b"speaker", *(f"speaker_{i}dB".encode() for i in range(16, -1, -1)), b"calibrate.cal"]
    messages = 0
    for ref, label in zip(common, labels):
        pos = offset(ref, 1, 8)
        length, group, magic, text = struct.unpack_from("<BBHI", blob, pos)
        check(cursor == pos and length and group == 0 and magic == 0x1234 and name(text) == label,
              "unexpected TFA profile index")
        cursor = pos+4*(length+1)
        check(cursor <= size, "truncated TFA profile")
        for (item,) in struct.iter_unpack("<I", blob[pos+8:cursor]):
            if item == 0x11000085:
                continue
            if item >> 24 == 16:
                offset(item, 16, 4)
                continue
            check(label == b"calibrate.cal", "review non-calibration TFA profile")
            base = offset(item, 4, 8)
            filename, size_msg = struct.unpack_from("<II", blob, base)
            span(base+8, size_msg, size)
            message = blob[base+8:base+8+size_msg]
            check(name(filename).endswith(b".msg") and size_msg >= 12 and message[:6] == b"MG3_01" and
                  struct.unpack_from("<HI", message, 6) == (size_msg, zlib.crc32(message[12:])),
                  "invalid TFA calibration descriptor")
            messages += 1
    check(messages == 7 and blob[cursor:cursor+8] == struct.pack("<II", 0x06555555, 0),
          "review TFA profile terminator")
    # These are firmware container targets, not measured chip revisions.
    return {"container": "Nubia 9874", "profile_count": nprof, "devices": ["0x35", "0x34"],
            "revision_register": "0x03", "target_low_byte": "0x74", "chip_read": False}


def parse_accessories(files):
    check(set(files) == set(ACCESSORY_FILES), "incomplete accessory set")
    for role in ("reg", "fw", "bt"):
        pair = [files[f"aw9620x_{role}_{i}.bin"] for i in range(2)]
        check(pair[0] == pair[1], "review unequal shoulder file pair")
        check_shoulder(pair[0], role)
    check(check_haptics(files["haptic_ram.bin"]) == 1 and check_haptics(files["haptic_rtp.bin"]) == 0x85,
          "unexpected haptic image tag")
    return {"checked_files": len(files), "tfa": check_tfa(files["tfa98xx.cnt"]),
            "trigger": {"application": "AW96205", "boot_tag": "AW96208", "register_count": 123,
                        "expected_id": "0x20226205", "channel_mask": 1},
            "haptic": {"waveforms_per_table": 4, "base": "0x800"}, "programmed": False}


def read_sensor_files(path, names):
    path = Path(path)
    if path.is_dir() and (path / "images" / "super.img").is_file():
        path = path / "images"
    if path.is_dir() and (path / "super.img").is_file():
        path = path / "super.img"
    if path.is_file():
        with path.open("rb") as f:
            return Vendor(Sparse(f)).sensors(names)
    result = {}
    for name in names:
        check(Path(name).name == name, "unexpected file path")
        source = path / name if name == "sns_reg_config" else path / "config" / name
        check(source.is_file() and source.stat().st_size <= 65536, "missing or large sensor file " + name)
        result[name] = source.read_bytes()
    return result

# Only a profile audit. Registry bus and IRQ numbers belong to the sensor
# subsystem, not to the AP TLMM/GENI namespaces. They cannot prove population.
PROFILES = {
    # file -> group, owner, bus type / instance, slave config, I3C field, IRQ
    "stk3a7x_0": ("stk3a7x_0", "sns_stk3a7x", 0, 2, 0x48, None, 16),
    "icm4x6xx": ("icm4x6xx_0", "icm4x6xx", 3, 1, 0x68, 30, 84),
    "lsm6dso_0": ("lsm6dso_0", "lsm6dso", 3, 1, 0x6a, 10, 84),
    "ak991x_0": ("ak0991x_0", "sns_ak0991x", 0, 2, 0x0e, None, 14),
    "lps22df_0": ("lps22df_0", "lps22df", 0, 4, 0x5c, 40, 18),
    "aw9610x_0": ("aw9610x_0", "sns_aw9610x", 0, 4, 0x12, None, 19),
    "aw9610x_1": ("aw9610x_1", "sns_aw9610x", 0, 4, 0x13, None, 18),
}
REQUIRED = ("sns_reg_config",) + tuple("kailua_" + key + ".json" for key in
                                      (*PROFILES, "mtp_icm4x6xx", "mtp_ak991x_0", "default_sensors"))


def unique(pairs):
    result = {}
    for key, value in pairs:
        check(key not in result, "ambiguous sensor property")
        result[key] = value
    return result


def expect(group, key, value):
    prop = group[key]
    kind = "int" if isinstance(value, int) else "str"
    check(prop["type"] == kind and prop["data"] == str(value)
          and prop["ver"].isascii() and prop["ver"].isdigit(), "changed sensor field " + key)


def parse_profiles(files):
    try:
        return _parse_profiles(files)
    except (KeyError, TypeError, IndexError, AttributeError, RecursionError) as exc:
        raise ValueError("malformed sensor configuration") from exc


def _parse_profiles(files):
    check(set(files) == set(REQUIRED), "incomplete sensor inputs")
    info = files["sns_reg_config"].decode("ascii").splitlines()
    check(info[0] == "version=31" and sum(line.startswith("version=") for line in info) == 1 and
          "file=hw_platform=/sys/devices/soc0/hw_platform" in info and
          "file=soc_id=/sys/devices/soc0/soc_id" in info, "unexpected registry selectors")
    docs = {}
    for name in REQUIRED[1:]:
        doc = json.loads(files[name], object_pairs_hook=unique)
        selector = doc["config"]
        check(set(selector) == {"hw_platform", "soc_id"} and isinstance(selector["hw_platform"], list)
              and "MTP" in selector["hw_platform"] and isinstance(selector["soc_id"], list)
              and {"519", "536"} <= set(selector["soc_id"]), "profile does not cover MTP 519/536")
        docs[name[7:-5]] = doc
    defaults = docs["default_sensors"]["default_sensors"]
    check(defaults["owner"] == "suid", "wrong default sensor selector")
    for key in ("accel", "gyro", "mag", "ambient_light", "proximity", "sar"):
        attr = defaults["." + key][".attr_0"]
        motion = key in ("accel", "gyro", "mag")
        expect(attr, "id", 19 if motion else 16)
        expect(attr, "val", 0 if motion else 1)
    result = {}
    for key, (group, owner, kind, bus, addr, i3c, irq) in PROFILES.items():
        profile = docs[key][group + "_platform"]
        check(profile["owner"] == owner, "unexpected sensor driver")
        config = profile[".config"]
        for name, value in (("bus_type", kind), ("bus_instance", bus),
                            ("slave_config", addr), ("dri_irq_num", irq),
                            ("vddio_rail", "/pmic/client/sensor_vddio")):
            expect(config, name, value)
        if i3c is not None:
            expect(config, "i3c_address", i3c)
        else:
            check("i3c_address" not in config, "unexpected I3C setting")
        record = {"bus_type": kind, "bus": bus, "slave_config": hex(addr), "irq": irq}
        if i3c is not None:
            record["i3c_field"] = hex(i3c)
        motion = key in ("icm4x6xx", "lsm6dso_0")
        if motion or key == "ak991x_0":
            if key == "lsm6dso_0":
                orientation = profile[".orient"]
            else:
                override = docs["mtp_" + key]
                change = override[group + "_platform"]
                check(override["config"]["hw_platform"] == ["MTP"] and change["owner"] == owner
                      and ".orient" not in profile and ".config" not in change, "ambiguous MTP override")
                orientation = change[".orient"]
            axes = ["-x", "-y", "+z"] if motion else ["+x", "+y", "+z"]
            for axis, expected in zip("xyz", axes):
                expect(orientation, axis, expected)
            record["axes"] = axes
        if motion:
            for unit in (".accel", ".gyro"):
                expect(docs[key][group][unit][".config"], "hw_id", 0)
        if not key.startswith("aw9610x"):
            expect(config, "rigid_body_type", 0)
            record["rigid_body"] = 0
            for unit in {"ak991x_0": (".mag",), "stk3a7x_0": (".ambient_light", ".proximity"),
                         "lps22df_0": (".pressure",)}.get(key, ()):
                expect(docs[key][group][unit][".config"], "hw_id", 0)
            record["hardware_id"] = 0
        if key == "stk3a7x_0":
            for unit, flag in ((".ambient_light", 0), (".proximity", 1)):
                expect(docs[key][group][unit][".config"], "is_dri", flag)
        if key.startswith("aw9610x"):
            expect(docs[key][group + "_sar"][".config"], "hw_id", int(key[-1]))
        result[group] = record
    return {"registry_version": 31, "checked_files": len(files), "platform": "MTP",
            "candidates": result, "detected": [], "calibration_imported": False,
            "selected_motion_chip": None, "shared_irq_numbers": [18, 84]}


# The reviewed ELFs use a different EROFS layout from registry JSON.
# Pin decoded size, physical clusters, lead-in, index map and decoded bytes.
# The mapping is checked BEFORE following even the first physical block.
SSC_ELFS = {
    "lib64/libsnsapi.so": (1548712, 185, 2,
        "7244a3fc2af7174e56fd9651f929f619c7562575fddb615044af70b3f0293594",
        "6af85076261c2709b58bc018f5bc67e09905c09ea26faaec76e4f64781d9e51a"),
    "bin/sscrpcd": (15240, 1, 0,
        "871454e93ac91af6c664c084d198c6426b90749d187f860fba256ade165a19f9",
        "0b28f0fdcc5d0a55cb51e4dac9ac8ed12c89d21a801ffc730c8fcb4d693840b3"),
    "bin/sensors.qti": (84440, 11, 6,
        "c480c38c9aaed8c9081093d75010c0d3c1682436726a595a42115e43f9129571",
        "a10b5e6995ffe9d12ba5fae79cdbb5c903d3b61ce93e24435bd9c35af48b7bbc"),
    "lib64/libadsp_default_listener.so": (19512, 2, 2,
        "430044918f879f31d0b258ef066404ac32cb7d46962ee87e450c45071a61a25e",
        "75a9e9029c290ed16fc8e30b71140228da109a1b0c985436b8e205e3d4e6ca19"),
    "lib64/libssc_default_listener.so": (19512, 2, 2,
        "7e06d447f8ee34fbc3e44a8d9432d54ee348844b70ca91857c2b2ed94c37fa3c",
        "953972c9150fa6764963eab208d3500969ca63fe568d96f3a69563740928b267"),
    "lib64/libadsprpc.so": (442520, 64, 6,
        "983503126c523763f14b50c32e9469e6efd221fb4e443c9d576154668d3f92d5",
        "25bf6938ba91653ed0d5e341d6060ac8186a04397dfb0bdcbe5ec97fd05cd37c"),
    "lib64/sensors.ssc.so": (622048, 86, 2,
        "b800ca0bd3b4cd6e974c2aa9c455be010b08ae4f45d92d47a698e18009eff667",
        "1f1979fc2201a69ec57f73fbc110d75db165743bbe20e3f362402c9b2e01dd84"),
    "lib64/libsdsprpc.so": (442536, 64, 6,
        "fd606558ec3c210146754f0ae0cb24e7f75e271befd993c82426b451d04d153d",
        "c2c996532f391d115528f2358609c454ce9c4b72e6c2d39c46c9d8c13af6ed83"),
    "lib64/libssc.so": (113392, 15, 2,
        "4bef36dc655796c90c26d91ebbcb26f8c927643c072354e5eb5073173a220b8b",
        "c4c39be0e5657b385199364f74af4c02fe8257b650986d439fdc07655466e6b4"),
}


def _ssc_elf(fs, path):
    check(path in SSC_ELFS, "unreviewed sensor executable")
    expected, count, lead, map_sha, elf_sha = SSC_ELFS[path]
    folder, name = path.encode("ascii").split(b"/")
    root, kind = fs.entries(fs.root).get(folder, (0, 0))
    check(kind == 2, "missing sensor client directory")
    nid, kind = fs.entries(root).get(name, (0, 0))
    check(kind == 1, "missing sensor client")
    off = fs.meta + 32 * nid
    header = fs.raw(off, 64)
    fmt, xattrs, mode, _, size, high, blocks = struct.unpack_from("<HHHHIII", header)
    check(fmt in (6, 7) and stat.S_ISREG(mode) and size == expected and
          (fmt == 6 or high == 0) and blocks == count, "changed sensor client inode")
    inline = off + (64 if fmt & 1 else 32) + (12 + (xattrs - 1) * 4 if xattrs else 0)
    head = (inline + 7) & ~7
    total = (size + 4095) // 4096
    packed = max(0, (total - lead) // 16 * 16)
    check((-(head + 8) % 32) // 4 == lead, "unexpected sensor index alignment")
    index = fs.raw(head, 8 + ((4*total - 2*packed + 7) & ~7))
    check(index[:8] == b"\0\0\0\0\1\0\0\0" and hashlib.sha256(index).hexdigest() == map_sha,
          "review changed sensor index map")
    start = 1 + struct.unpack_from("<I", index, 12)[0]
    span(start * 4096, blocks * 4096, fs.size)
    heads = []
    for i in range(total):
        # 16 compact 14-bit records per group. The ends are two 16-bit
        # records per group. The last four bytes of each group are a base.
        if lead <= i < lead + packed:
            pos = 8 + 4*lead + 2*(i - lead)
            group, step, width = 32, 2, 14
        else:
            pos = 8 + 4*i - (2*packed if i >= lead + packed else 0)
            group, step, width = 8, 4, 16
        inner = (head + pos) % group
        first = pos - inner
        check(first >= 8 and first + group <= len(index), "invalid sensor index")
        word = int.from_bytes(index[first:first+group-4], "little") >> (width * (inner // step))
        tag = (word >> 12) & 3
        check(tag != 3, "invalid sensor cluster")
        logical = 4096*i + (word & 4095)
        if tag != 2 and logical < size:
            heads.append((logical, tag))
    check(len(heads) == blocks and heads[0][0] == 0, "invalid sensor block count")
    try:
        import lz4.block
    except ImportError as exc:
        raise ValueError("lz4 is needed for the sensor client audit") from exc
    out = bytearray()
    for i, (logical, compressed) in enumerate(heads):
        length = (heads[i+1][0] if i+1 < blocks else size) - logical
        # Only one cluster in the reviewed API library exceeds 32 KiB.
        # Its index was authenticated above. Keep all other bounds intact.
        large = path == "lib64/libsnsapi.so" and i == 178
        extent_ok = (compressed == 1 and length == 40993 if large else
                     0 < length <= (32768 if compressed else 4096))
        check(len(out) == logical and extent_ok, "invalid sensor extent")
        block = fs.raw((start+i)*4096, 4096)
        try:
            data = (lz4.block.decompress(block.lstrip(b"\0"), uncompressed_size=length)
                    if compressed else block[:length])
        except lz4.block.LZ4BlockError as exc:
            raise ValueError("invalid sensor client block") from exc
        check(len(data) == length, "short sensor block")
        out.extend(data)
    check(len(out) == expected and hashlib.sha256(out).hexdigest() == elf_sha and
          out[:7] == b"\x7fELF\x02\x01\x01" and struct.unpack_from("<HH", out, 16) == (3, 183),
          "review sensor client version")
    return bytes(out)


def _ssc_needed(elf):
    """DT_NEEDED only, after matching a pinned arm64 ELF. No dynamic loading."""
    offset = struct.unpack_from("<Q", elf, 32)[0]
    width, count = struct.unpack_from("<HH", elf, 54)
    check(width == 56 and 1 <= count <= 64, "unknown sensor program header")
    span(offset, width*count, len(elf))
    headers = list(struct.iter_unpack("<II6Q", elf[offset:offset+width*count]))
    tables = [h for h in headers if h[0] == 2]
    check(len(tables) == 1 and tables[0][5] % 16 == 0, "bad sensor dynamic table")
    off, size = tables[0][2], tables[0][5]
    span(off, size, len(elf))
    entries = list(struct.iter_unpack("<qQ", elf[off:off+size]))
    def one(tag):
        values = [v for k, v in entries if k == tag]
        check(len(values) == 1, "invalid sensor string table")
        return values[0]
    addr, size = one(5), one(10)
    loc = [h[2]+addr-h[3] for h in headers if h[0] == 1 and h[3] <= addr and addr+size <= h[3]+h[5]]
    check(len(loc) == 1, "invalid sensor table location")
    span(loc[0], size, len(elf))
    strings = elf[loc[0]:loc[0]+size]
    libs = set()
    for tag, pos in entries:
        if tag != 1:
            continue
        end = strings.find(b"\0", pos, pos+160)
        check(pos < end, "invalid sensor library name")
        libs.add(strings[pos:end])
    return libs


def _ssc_qmi(api, client):
    """Read the A17 IDL tables and enum values without loading either ELF."""
    for elf, name in ((api, "libsnsapi.so"), (client, "libssc.so")):
        size, _, _, _, digest = SSC_ELFS["lib64/"+name]
        check(len(elf) == size and hashlib.sha256(elf).hexdigest() == digest,
              "unreviewed SSC protocol library")
    # Service object VA 0x1750b8 is in .data, 4096 above its file offset.
    # The IDL tables in .rodata and .data.rel.ro use VA == file offset.
    obj = 0x1740b8
    major, service = struct.unpack_from("<II", api, obj+4)
    check((major, service) == (1, 400) and struct.unpack_from("<I", api, obj)[0] == 6 and
          struct.unpack_from("<I3H", api, obj+12) == (62016, 3, 3, 2), "unexpected SSC service")
    req, resp, ind, types, minor = struct.unpack_from("<4QI", api, obj+24)
    check((req,resp,ind,types,minor) == (0x670f8,0x6710a,0x6711c,0x16a008,3), "unexpected SSC messages")
    def entries(pos, count):
        return list(struct.iter_unpack("<HHH", api[pos:pos+6*count]))
    check(entries(req,3) == [(30,4096,0), (32,0,1009), (35,4,0)] and
          entries(resp,3) == [(30,4097,8204), (32,1,25), (35,5,25)] and
          entries(ind,2) == [(33,2,1016), (34,3,62016)], "unexpected SSC size table")
    check(struct.unpack_from("<HHB", api, types) == (0,6,1) and
          struct.unpack_from("<Q", api, types+16)[0] == 0x16a030, "unexpected SSC message types")
    # C struct sizes differ from encoded TLV lengths. Tag 1 of either
    # indication is a mandatory uint64. Tag 2 has a two-byte array length.
    for i, (size, ptr, desc) in enumerate((
            (1008, 0x67128, "017004e80304c11080ed03"),
            (32, 0x67133, "020700000148100310c411021c"),
            (1016, 0x67140, "01030082700ce80304"),
            (62016, 0x67149, "01030082700c30f204"))):
        check(struct.unpack_from("<QQ", api, 0x16a030+16*i) == (size, ptr) and
              api[ptr:ptr+len(desc)//2] == bytes.fromhex(desc), "unexpected SSC TLV")
    for offset, label, value in (
            (0x16b0e0,b"SNS_STD_CLIENT_PROCESSOR_APSS",1), (0x16b128,b"SNS_STD_CLIENT_PROCESSOR_SSC",0),
            (0x16b2c0,b"SNS_CLIENT_DELIVERY_NO_WAKEUP",1), (0x16b2d8,b"SNS_CLIENT_DELIVERY_WAKEUP",0)):
        at, length, code = struct.unpack_from("<QQI", api, offset)
        # The enum names are length-delimited, consecutive substrings.
        check(length == len(label) and code == value and api[at:at+length] == label,
              "unexpected SSC processor or delivery")
    # send_request rejects payloads >= 1001 before copying the request.
    symbol = b"SNS_CLIENT_SVC_get_service_object_internal_v01\0"
    check(b"libsnsapi.so" in _ssc_needed(client) and symbol in api and symbol in client and
          client[0x145a0:0x145a8] == bytes.fromhex("1fa70ff1c2160054"), "unexpected SSC client binding")
    return {"service": service, "major": major, "minor": minor, "max_payload": 1000,
            "response_body": 25, "report_body": 1016, "report_client_required": True,
            "apss": 1, "no_wakeup": 1}


def _ssc_clients(fs):
    files = {path.split("/")[-1]: _ssc_elf(fs, path) for path in SSC_ELFS}
    daemon, sensors = files["sscrpcd"], files["sensors.ssc.so"]
    # sscrpcd selects a library after stat(). The HAL chooses its direct
    # channel independently. A missing sysfs node on XNU is not evidence.
    selector = b"/sys/kernel/boot_slpi\0"
    check(selector in daemon and selector in sensors and b"adsp_default_listener_start\0" in daemon and
          struct.unpack_from("<I", daemon, 0x1194)[0] == 0x9a9a0360 and
          struct.unpack_from("<I", sensors, 0x345cc)[0] == 0x340004a0, "unexpected SSC selection")
    for domain, listener in (("adsp", "libadsp_default_listener.so"), ("sdsp", "libssc_default_listener.so")):
        rpc = "lib" + domain + "rpc.so"
        check(listener.encode()+b"\0" in daemon and
              b"createstaticpd:sensorspd&_dom=" + domain.encode()+b"\0" in sensors and
              rpc.encode() in _ssc_needed(files[listener]) and
              b"adsp_default_listener_start\0" in files[listener] and
              b"sensorspd\0" in files[rpc] and b"adsp_listener_init2" in files[rpc],
              "unexpected SSC wire provider")
    check(all(b"libssc.so" in _ssc_needed(files[p]) for p in ("sensors.ssc.so", "sensors.qti")) and
          {b"libqmi_cci.so", b"libqmi_encdec.so"} <= _ssc_needed(files["libssc.so"]),
          "unexpected SSC data provider")
    return {"verified_elf": len(files), "boot_slpi_present": "sdsp", "boot_slpi_absent": "adsp",
            "data_client": "libssc.so", "selected": None, "executed": False,
            "qmi": _ssc_qmi(files["libsnsapi.so"], files["libssc.so"])}


def _listeners(fs):
    """Check declarations only. Do not execute or copy Android services."""
    targets = {
        b"vendor.sensors.sscrpcd.rc": (b"vendor.sensors", b"/vendor/bin/sscrpcd", b"sensorspd"),
        b"vendor.sensors.qti.rc": (b"vendor.sensors.qti", b"/vendor/bin/sensors.qti"),
    }
    def descend(nid, name, kind):
        target, typ = fs.entries(nid).get(name, (0, 0))
        check(typ == kind, "unexpected sensor listener file")
        return target
    init = descend(descend(fs.root, b"etc", 2), b"init", 2)
    binaries = descend(fs.root, b"bin", 2)
    for filename, wanted in targets.items():
        rc = fs.inode(descend(init, filename, 1), False)
        lines = [line.partition(b"#")[0].split() for line in rc.splitlines()]
        rows = [tuple(row[1:]) for row in lines if row[:2] == [b"service", wanted[0]]]
        check(rows == [wanted], "unexpected SSC listener declaration")
        descend(binaries, wanted[1].split(b"/")[-1], 1)
    return ["sscrpcd sensorspd", "sensors.qti"]


# The AP service locator answers service 0x40 using these records. The
# number 74 is the notifier instance, not the SSC client service ID.
DOMAINS = {
    "adspr.jsn": ("adsp/root_pd", 74, ()),
    "adsps.jsn": ("adsp/sensor_pd", 74, ()),
    "adspua.jsn": ("adsp/audio_pd", 74, ("avs/audio",)),
    "battmgr.jsn": ("adsp/charger_pd", 74, ()),
    "cdspr.jsn": ("cdsp/root_pd", 76, ()),
    "modemr.jsn": ("modem/root_pd", 180, ("gps/gps_service",)),
}


def read_domains(image):
    import runpy
    volume = runpy.run_path(str(Path(__file__).with_name("nx729j-wcn-inventory.py")))["FirmwareVolume"]
    with Path(image).open("rb") as stream:
        v = volume(stream)
        files = {}
        for name, directory, cluster, size in v.directory("image"):
            if not name.endswith(".jsn"):
                continue
            check(name in DOMAINS and name not in files and not directory and 0 < size <= 4096,
                  "unexpected service table")
            data = bytearray()
            for block in v.chain(cluster):
                check(len(data) < size, "overlong service record")
                data.extend(block[:size-len(data)])
            check(len(data) == size, "truncated service record")
            files[name] = bytes(data)
    return files


def parse_domains(files):
    check(files.keys() == DOMAINS.keys(), "missing service configuration")
    result = {}
    try:
        for name, (domain, instance, extra) in DOMAINS.items():
            doc = json.loads(files[name], object_pairs_hook=unique)
            check(set(doc) == {"sr_version", "sr_domain", "sr_service"} and
                  doc["sr_version"] == {"major": 1, "minor": 1, "patch": 1} and
                  all(type(n) is int for n in doc["sr_version"].values()), "invalid service table version")
            prefix, pd = domain.split("/")
            d = doc["sr_domain"]
            check(d == dict(soc="msm", domain=prefix, subdomain=pd, qmi_instance_id=instance)
                  and type(d["qmi_instance_id"]) is int, "unexpected protection domain")
            services = []
            for entry in doc["sr_service"]:
                check(set(entry) == {"provider", "service", "service_data_valid", "service_data", "dcomment"}
                      and all(type(entry[k]) is int and entry[k] == 0 for k in ("service_data_valid","service_data"))
                      and "/" not in entry["provider"] and "/" not in entry["service"], "invalid service fields")
                services.append(entry["provider"] + "/" + entry["service"])
            check(sorted(services) == sorted(("tms/servreg", *extra)), "service or provider mismatch")
            result["msm/" + domain] = {"instance": instance, "services": sorted(services)}
    except (KeyError, TypeError, AttributeError, RecursionError) as exc:
        raise ValueError("malformed service table") from exc
    return result


def audit(path):
    return parse_profiles(read_sensor_files(path, REQUIRED))


# Sensor files only. Include both name and length in each record to bind the
# file boundaries. The input remains in memory, never in the kernel image.
SENSOR_PACKS = {
    0:   (67, 151159, "75d5d9ecbc454b0084633ec3fc749c55a79e5a3e738cb206c8a39d762f823794"),
    519: (52, 130067, "87d10ffb10a255834dae358d4266399ddc750c3547bdbe866e901dd31173a1da"),
    536: (51, 126884, "d53075132c57ea1523153f34bbd96dc58e26f0f527ccef76570cb9037861f242"),
}


def _sensor_pack(files, soc):
    count, size, digest = SENSOR_PACKS[soc]
    check(len(files) == count and all(isinstance(k, str) and
          (k == "sns_reg_config" or re.fullmatch(r"[a-z0-9_]{1,43}\.json", k)) and
          isinstance(v, bytes) and 0 < len(v) <= 16384 for k, v in files.items())
          and sum(map(len, files.values())) == size, "review sensor file set")
    blob = b"".join(k.encode("ascii") + b"\0" + struct.pack("<I", len(v)) + v
                    for k, v in sorted(files.items()))
    check(hashlib.sha256(blob).hexdigest() == digest, "review sensor catalog identity")
    return blob


def sensor_packs(files):
    """Return the two offline candidates. A runtime identity is required to choose one."""
    _sensor_pack(files, 0)
    parse_profiles({k: files[k] for k in REQUIRED})
    choices = {519: {}, 536: {}}
    for name, body in files.items():
        cfg = {} if name == "sns_reg_config" else json.loads(body, object_pairs_hook=unique)["config"]
        check(isinstance(cfg, dict) and (not cfg or (cfg.keys() == {"hw_platform", "soc_id"} and
              all(isinstance(values, list) and values and all(isinstance(x, str) and x for x in values)
                  for values in cfg.values()))), "unsupported sensor selector")
        for soc, selected in choices.items():
            if not cfg or ("MTP" in cfg["hw_platform"] and str(soc) in cfg["soc_id"]):
                selected[name] = body
    check(choices[519].keys() - choices[536].keys() == {"kailua_akmlib.json"} and
          choices[536].keys() <= choices[519].keys() and set(REQUIRED) <= choices[536].keys(),
          "unexpected MTP configuration overlap")
    return {soc: _sensor_pack(selected, soc) for soc, selected in choices.items()}


def audit_images(super_image, modem_image):
    with Path(super_image).open("rb") as f:
        fs = Vendor(Sparse(f))
        files = fs.sensors()
        packs = sensor_packs(files)
        result = parse_profiles({k: files[k] for k in REQUIRED})
        result["catalog"] = {"verified_json": len(files)-1, "version": 31,
                             "mtp_json_by_soc": {str(k): SENSOR_PACKS[k][0]-1 for k in packs},
                             "applied": False}
        result["listeners"] = _listeners(fs)
        result["ssc_clients"] = _ssc_clients(fs)
    result["domains"] = parse_domains(read_domains(modem_image))
    return result
