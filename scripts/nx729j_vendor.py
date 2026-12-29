"""Read a bounded set of vendor_a files from the owner's NX729J HyperOS4 super.img.

Supports the observed 4 KiB sparse/LP/EROFS layouts only. No mounting, external
commands, image modifications or extraction onto disk. Unknown formats fail.
"""
import bisect
import hashlib
from pathlib import Path
import stat
import struct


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

    def sensors(self, names):
        nid = self.root
        for part in (b"etc", b"sensors"):
            nid, kind = self.entries(nid).get(part, (0, 0))
            check(kind == 2, "missing vendor sensor directory")
        base = self.entries(nid)
        config, kind = base.get(b"config", (0, 0))
        check(kind == 2, "missing sensor configuration")
        files = self.entries(config)
        out = {}
        for name in names:
            folder = base if name == "sns_reg_config" else files
            target, kind = folder.get(name.encode("ascii"), (0, 0))
            check(kind == 1, "missing sensor file " + name)
            out[name] = self.inode(target, False)
        return out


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
    import json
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
    import json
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


def audit_images(super_image, modem_image):
    with Path(super_image).open("rb") as f:
        fs = Vendor(Sparse(f))
        result = parse_profiles(fs.sensors(REQUIRED))
        result["listeners"] = _listeners(fs)
    result["domains"] = parse_domains(read_domains(modem_image))
    return result
