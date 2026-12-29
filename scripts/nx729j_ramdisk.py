"""Check the particular NX729J vendor_boot modules used to derive host models.

Read-only, bounded Android v4 legacy-LZ4 and newc reader. Never load, run or
extract modules. Presence in the vendor ramdisk says nothing about device use.
"""
import hashlib
import re
import stat
import struct


MODULES = {
    "bcl_pmic5": "02b3326d68a7b3fe1d30406cb99aa4fc655842ae56cde64cc67c3be2306b4064",
    "qcom-pdc": "720c185c8be0114a9aa2d422e0dd9e45902bc7db14723d1910463b7159d62a75",
    "socinfo": "28beb4209cddb932d9b521190ffead5da6f8b9f2920f855bf14f379a667d41d2",
    "qcom-spmi-adc5-gen3": "4676dd425e62a965f633d27dfdd47758604896dd62ab53d3b89eca7efd57e19d",
    "qcom-vadc-common": "7c01e23c7404e9e133d5a6cabf7383b33156227b4c1aa822942582105f1d4c8e",
    "qcom_tsens": "f82da9b816808b4fb332b3b1cb2ad1bb7e60b1194993378bd5eda88de0cc6e87",
    "soc_fan": "13c49fab805867670e80bfc2209c5f902dc1a250680719330e7ec234ea5d806c",
    "pwm-qti-lpg": "dd2a8c60cd058a5c8095f78e726a673c61be2004268aa7c203bafe97dc15825a",
    "frpc-adsprpc": "cd9bfce11ec60e29d71d762100242deb3e402de833897a251c5ea7e0ccc97fe2",
    "aw9620x": "3fa75b4f2f044682d1c481db6d33f5ad27b4cc294e86002659b40ea83367d4c8",
    "dual_haptic": "796f7c0b294cd864455d84b36a6d39d239d3c02022b3f2ab8c7986207b1632ca",
    "i2c-msm-geni": "a8a7a30e1d7aa217d190848e831bfb2592bd8ed8390d9dcabdee186d94945ce7",
}
TABLE_HASH = "ac684d77f64a5d7a9cc917b3abe2b1460e565b2187936c9097c51d39a34cf60e"


def require(ok, why):
    if not ok:
        raise ValueError(why)


def archive(stream):
    try:
        import lz4.block
    except ImportError as exc:
        raise ValueError("vendor_boot check needs lz4") from exc
    header = stream.read(4096)
    require(len(header) == 4096 and struct.unpack_from("<8sII", header) == (b"VNDRBOOT", 4, 4096) and
            struct.unpack_from("<I", header, 2096)[0] == 2128, "unexpected vendor_boot header")
    size, = struct.unpack_from("<I", header, 24)
    require(8 < size <= 64 << 20 and stream.read(4) == b"\x02\x21\x4c\x18", "unknown vendor ramdisk")
    remaining = size - 4
    data = bytearray()
    for _ in range(32):
        word = stream.read(4)
        require(remaining >= 4 and len(word) == 4, "short LZ4 length")
        count, = struct.unpack("<I", word)
        remaining -= 4
        require(0 < count <= min(remaining, (8 << 20) + 65536), "bad LZ4 block")
        raw = stream.read(count)
        require(len(raw) == count, "short LZ4 block")
        remaining -= count
        try:
            chunk = lz4.block.decompress(raw, uncompressed_size=8 << 20)
        except (ValueError, lz4.block.LZ4BlockError) as exc:
            raise ValueError("invalid legacy LZ4 block") from exc
        require(chunk and len(data) + len(chunk) <= 96 << 20, "invalid vendor archive length")
        data.extend(chunk)
        if not remaining:
            return data
    raise ValueError("too many vendor ramdisk blocks")


def selected(data):
    pos, found, seen = 0, {}, set()
    targets = {b"lib/modules/" + k.encode("ascii") + b".ko": k for k in MODULES}
    for _ in range(2048):
        head = data[pos:pos+110]
        require(re.fullmatch(rb"070701[0-9a-fA-F]{104}", head), "expected newc header")
        fields = [int(head[i:i+8], 16) for i in range(6, 110, 8)]
        mode, links, size, length = fields[1], fields[4], fields[6], fields[11]
        require(1 < length <= 256 and size <= 16 << 20 and not fields[12], "bad archive entry")
        end = pos + 110 + length
        start = (end + 3) & ~3
        next_pos = (start + size + 3) & ~3
        require(next_pos <= len(data) and not any(data[end-1:start]) and not any(data[start+size:next_pos]),
                "bad archive extent or padding")
        name = bytes(data[pos+110:end-1])
        require(name not in seen and b"\0" not in name and
                all(p not in (b"", b".", b"..") for p in name.split(b"/")), "ambiguous archive name")
        seen.add(name)
        if name == b"TRAILER!!!":
            require(not size and next_pos == len(data) and set(found) == set(MODULES), "review module set")
            return found
        if name in targets:
            require(stat.S_ISREG(mode) and links == 1 and 64 <= size <= 1 << 20, "invalid module entry")
            found[targets[name]] = bytes(data[start:start+size])
        pos = next_pos
    raise ValueError("too many archive entries")


def verify(files):
    require(set(files) == set(MODULES), "unexpected module set")
    for name, expected in MODULES.items():
        require(hashlib.sha256(files[name]).hexdigest() == expected, "review hardware profile for " + name)
    # Offsets refer only to the above exact module digests. In particular,
    # the FastRPC header tail differs from the upstream tablet helper.
    bcl = files["bcl_pmic5"]
    def imm16(addr):
        return (struct.unpack_from("<I", bcl, addr)[0] >> 5) & 65535
    # A17 bcl_probe, bcl_read_ibat and bcl_read_vbat_tz. Only the DT
    # without CCM, 5A mode and nvmem overrides uses this calibration.
    ibat = [imm16(p) | imm16(p + 4) << 16 for p in (0x1a6c, 0x1a60)]
    vbat = imm16(0x2498)
    require(ibat == [78127, 93753] and vbat == 49827 and imm16(0x13ac) == 10 and
            imm16(0x1a84) == 10000 and imm16(0x16b0) == 0x80 and
            all(struct.unpack_from("<I", bcl, addr)[0] == op for addr, op in (
                (0x16b8, 0x11011915), (0x1a10, 0x11021901), (0x1a28, 0x13001ca8),
                (0x1a68, 0x71000d5f), (0x1a74, 0x1a8a816a), (0x1a9c, 0x1ac90d08),
                (0x2460, 0x1101d901), (0x2478, 0x7101fcbf), (0x24b0, 0x9366fd08))),
            "review BCL enable, data, revisions or scale")
    pdc = files["qcom-pdc"]
    # qcom_pdc_gic_set_type selects an edge-sensitive GIC parent for
    # rising input and puts encoding 6 in the PDC pin word. Whether the
    # second resource is MMIO is a separate, board-specific DT check.
    gic_pdc = struct.unpack_from("<16I", pdc, 0x290 + 0x3f0)
    require(gic_pdc == (1, 1, 1, 4, 1, 1, 1, 4, 6, 2, 7, 4, 6, 6, 6, 0)
            and pdc.startswith(b"qcom,scm-spi-cfg\0", 0x290 + 0x127), "review watchdog PDC routing")
    rpc = files["frpc-adsprpc"]
    def op(offset):
        return struct.unpack_from("<I", rpc, offset)[0]
    reserve = (op(0x26a34) >> 10) & 4095  # adds x26,x28,#imm12
    clear = (op(0x274b0) >> 5) & 65535    # mov w2,#imm16 before memset
    message = (op(0x29da0) >> 5) & 65535  # mov w2 before rpmsg_send
    pd = (op(0x2cc60) >> 5) & 65535       # flags=3 branch in fastrpc_init_process
    require(reserve == clear == 484 and message == 40 and pd == 2 and
            op(0x27578) == 0x9279e14a and op(0x352a0) == 0x12000d08 and
            struct.unpack_from("<4i", rpc, 0x20834) == (16, 120, 424, 16) and
            struct.unpack_from("<4i", rpc, 0x20844) == (16, 232, 256, 16),
            "review sensor PD, listener layout and completion flags")
    controller = files["qcom-spmi-adc5-gen3"]
    scale = files["qcom-vadc-common"]
    require(struct.unpack_from("<3I", controller, 23924) == (85, 340, 1360)
            and struct.unpack_from("<3I", controller, 23936) == (15, 100, 200)
            and all(struct.unpack_from("<I", controller, 576+2432+32*n+24) == (8,)
                    for n in range(0x44, 0x4a)), "review ADC decimation, settling and scale")
    table = scale[256+12:256+12+168*8]
    require(hashlib.sha256(table).hexdigest() == TABLE_HASH and
            struct.unpack_from("<ii", table, 65*8) == (100000, 25*1024), "review ADC7 curve and units")
    return {"matched_modules": sorted(files), "thermistor_table_sha256": TABLE_HASH,
            "bcl": {"ibat_ua_per_code": ibat, "vbat_uv_per_code": vbat, "threshold_major": 4},
            "pdc_rising": {"gic_type": gic_pdc[0], "pin_type": gic_pdc[8]},
            "rpc": {"message_bytes": message, "metadata_tail": reserve, "sensor_pd": pd,
                    "arg_align": 128, "reply_bytes": [16, 24], "final_flags": [0, 3]},
            "scale_per_c": 1024, "decimation": 85, "settle_us": 200, "hardware_sampled": False}


def audit(path):
    with path.open("rb") as stream:
        return verify(selected(archive(stream)))
