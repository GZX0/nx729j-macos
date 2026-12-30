"""Check the particular NX729J vendor_boot modules used to derive host models.

Read-only, bounded Android v4 legacy-LZ4 and newc reader. Never load, run or
extract modules. Presence in the vendor ramdisk says nothing about device use.
"""
import hashlib
import re
import stat
import struct


MODULES = {
    "qcom-spmi-temp-alarm": "1e4fad7b36cfb30135eab9905248ab96d64c0625fb1b04878a5aff335de148d6",
    "qti_battery_charger": "af3dc1324c1732569b4a8d7f3dcd39b7481af4778d3d4176f5fe8d93df9e31bd",
    "bcl_pmic5": "02b3326d68a7b3fe1d30406cb99aa4fc655842ae56cde64cc67c3be2306b4064",
    "qcom-pdc": "720c185c8be0114a9aa2d422e0dd9e45902bc7db14723d1910463b7159d62a75",
    "ucsi_glink": "04959d6367072b548bc7cc22373713ba12797da90077206546843ac0054a24e1",
    "qrtr": "8f85ead79f29837a6d10940a81d20c10b9d06fbdb114a8aaa9cd3ae689784d58",
    "sysmon_subsystem_stats": "fec13918c02e36ef1cfcabc328fb3c7719a7c6d258a07a09e8252b1a7155a1af",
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
DIE_HASH = "2b86d2da4f00a553fff67b4de324927ff0da93a2baf51d5edd3a9e751112e10c"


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


def power_profile(bc):
    # Current A17 qti_battery_charger.ko only. Linux power_supply property
    # numbers are the table VALUES. The PMIC GLINK property is the INDEX.
    def u32(p):
        return struct.unpack_from("<I", bc, p)[0]
    def imm(p):
        return u32(p) >> 5 & 65535
    require((imm(0x521c), imm(0x5224), imm(0x5254), imm(0x5258)) == (36, 0x30, 16, 0x32),
            "review battery and USB property counts and GET opcodes")
    batt = struct.unpack_from("<36I", bc, 0x3be0)
    usb = struct.unpack_from("<16I", bc, 0x3b38)
    require(batt[:16] == (0, 2, 3, 1, 46, 0, 14, 12, 8, 17, 33, 34, 51, 6, 28, 7)
            and usb[:11] == (4, 12, 8, 17, 16, 37, 0, 64, 0, 0, 51), "review supply property maps")
    for fetch, length, reply in ((0xb24c, 0xb260, 0x6fa8), (0xb65c, 0xb674, 0x6e48)):
        require(imm(fetch) == 32778 and imm(fetch+8) == 1 and imm(length) == 24
                and u32(reply) == 0xf10062bf and u32(reply+8) == 0xb9401684
                and u32(reply+12) == 0xb9400e83 and u32(reply+32) == 0xb9401288,
                "review PMIC GET owner, length and reply fields")
    # Branch table in battery_psy_get_prop selects a percentage rounded
    # with +50 then /100, and both TEMP branches do signed rounding by 10.
    targets = struct.unpack_from("<40i", bc, 0xbf8 + 0x234)
    require((targets[46-33], targets[51-33]) == (0x38, 0x74)
            and (u32(0xb2d8), u32(0xb2e0)) == (0x1100c908, 0xd365fd08)
            and (imm(0xb2cc) | imm(0xb2d0) << 16) == 0x51eb851f
            and (u32(0xb690), u32(0xb6a4), u32(0xb6a8), u32(0xb6c4)) ==
                (0x7100ce9f, u32(0xb308), u32(0xb314), u32(0xb32c)), "review A17 capacity or TEMP scale")
    # Each class attribute selects the index used for both GET and cache.
    # Preserve the three private temperatures and series delta as raw data.
    fields = {}
    for label, start, expected, source, load in (
            ("cycles", 0x7c5c, 15, 0x30, 0x74), ("pmic_raw", 0x7e6c, 32, 0x30, 0x74),
            ("smb1_raw", 0x7dbc, 33, 0x30, 0x74), ("smb2_raw", 0x7d0c, 34, 0x30, 0x74),
            ("series_delta_raw", 0x7bac, 35, 0x30, 0x74), ("usb_present", 0x8d78, 15, 0x32, 0x74),
            ("usb_type_raw", 0x9ac0, 11, 0x32, 0x64)):
        prop = imm(start+0x1c)
        require(prop == expected and (u32(start+load) >> 10 & 4095) == prop and
                u32(start+0x44) == (0xb9415409 if source == 0x30 else 0xb9418409),
                "review A17 GET for " + label)
        fields[label] = [source, prop]
    return {"capacity_rounding": "nearest", "temperature_scale": 100, "usb_temperature": [0x32, 10],
            "fields": fields}


def alarms_profile(image):
    tables = ((0x680,"12q",(90,110,140,95,115,145,100,120,150,105,125,155)),
              (0x6e0,"12q",(105,125,145,110,130,150,115,135,155,120,140,160)),
              (0x7d0,"4q",(115,125,135,145)), (0x7f0,"4q",(135,145,160,175)))
    for pos, fmt, values in tables:
        require(struct.unpack_from("<"+fmt,image,pos)==tuple(v*1000 for v in values),
                "review PMIC thermal alarm thresholds")
    stages = struct.unpack_from("<8I",image,0x810)
    maximum = struct.unpack_from("<3q",image,0x830)
    require(stages==(0,1,1,2,2,3,3,3) and maximum==(119375,159375,159375),
            "review PMIC thermal stages and DAC")
    return {"gen2_stages":list(stages), "dac_max_mc":list(maximum), "lite_hw_trips":2}


def fan_profile(image):
    # Only for the exact A17 module above. Read the sample window, raw
    # pulse scale and the high-gear display corrections separately.
    def word(pos):
        return struct.unpack_from("<I",image,pos)[0]
    def imm(pos):
        return (word(pos)>>5)&0xffff
    duration = imm(0x3ed8) | imm(0x3edc)<<16
    floor = [imm(p) for p in (0x2f88,0x2fb0,0x2fc0)]
    require(duration==500000000 and floor==[13000,16000,19000] and imm(0x3d2c)==2 and
            (word(0x2f70),word(0x2f74),word(0x3000))==(0x0b080908,0x531d7114,0x1a9482d4) and
            imm(0x327c)==8000 and imm(0x3284)==40000 and word(0x3288)==0x1b087e68,
            "review fan timer, falling edges and display correction")
    return {"period_ns":40000, "duty_step_ns":8000, "gate_ns":duration,
            "raw_multiplier":40, "display_offsets":floor, "calibrated_ppr":None}


def voltage_profile(controller, scale):
    """Pinned A17 adc5_chans_pmic, adc5_prescale_ratios and voltage conversion."""
    require(len(controller) >= 0xbc0 + 32*0x90 and len(scale) >= 0x5040, "short ADC voltage profile")
    # Both VPH_PWR muxes and VBAT_SNS_QBG use ratio index 1 and scale
    # function 5. The latter resolves to qcom_vadc_scale_hw_calib_volt
    # through the two ELF relocations for its CFI jump table entry.
    ratio = struct.unpack_from("<II", scale, 0x654)
    full_scale = struct.unpack_from("<I", controller, 0xb88+8)[0]
    require(all(struct.unpack_from("<5I", controller, 0xbc0+32*n+8) == (1, 0, 2, 0, 5)
                for n in (0x8e, 0x8f)) and ratio == (1, 3) and full_scale == 28900 and
            struct.unpack_from("<QQq", scale, 0x5028) == (0x7b8, 0xb000000101, 0x1b08) and
            struct.unpack_from("<QQq", scale, 0x4db8) == (0x1b0c, 0xb00000011a, 0x8bc),
            "review A17 ADC voltage channels or divider")
    # Signed input guard, reference voltage, ADC division, then ratio.
    low, high = struct.unpack_from("<II", scale, 0x28c4)
    reference_uv = ((low >> 5) & 65535) | (((high >> 5) & 65535) << 16)
    require(reference_uv == 1875000 and
            struct.unpack_from("<I", scale, 0x28cc)[0] == 0x0a683c48 and
            struct.unpack_from("<4I", scale, 0x28ec) == (0x9ac80928, 0x2940240a, 0x9b097d08, 0x9aca0d08),
            "review A17 ADC voltage code handling or scaling order")
    return {"reference_uv": reference_uv, "full_scale": full_scale, "prescale": list(ratio),
            "max_code": 0x7fff, "pack_voltage_verified": False}


def link_profile(files):
    # File offsets in the three fingerprinted A17 ELF modules. Do not
    # assume that another board or a new release has Nubia's extension.
    def check(name, offsets):
        raw = files[name]
        require(all(at + 4 <= len(raw) and struct.unpack_from("<I", raw, at)[0] == expected
                    for at, expected in offsets), "review A17 " + name + " protocol")

    # ucsi_callback reads CCI and orientation as a pair, then checks
    # completion/ACK and connector fields independently. cc_orientation_show
    # distinguishes 2 and 1. The upstream receiver word is board specific.
    check("ucsi_glink", ((0x18bc, 0x71004d1f), (0x18c4, 0xf100605f), (0x19b4, 0x294192b6),
                         (0x19d8, 0xb9000104), (0x1b04, 0x52b40008), (0x1b28, 0x53011ec1),
                         (0x1da4, 0x7100091f), (0x1dac, 0x7100051f)))
    require(b"nubia_global_cc_orientation\0" in files["ucsi_glink"], "review A17 orientation")
    # RESUME_TX copies the received destination (node,port) to body +4,+8.
    check("qrtr", ((0x4e74, 0x29452680), (0x4e78, 0x29462e8a), (0x4ed8, 0x528000e8),
                   (0x4ef8, 0xb9403288), (0x4f00, 0xb9000408), (0x4f04, 0xb9403688),
                   (0x4f08, 0xb9000808)))
    # sysmon_smem_init_adsp selects host 2 at each call. The parser
    # extracts a 12-bit length at bit 16 and a 4-bit tag at bit 28.
    check("sysmon_subsystem_stats", ((0x1614, 0x52800040), (0x1618, 0x52804bc1),
                                     (0x163c, 0x52800040), (0x1640, 0x52804ca1),
                                     (0x1668, 0x52800040), (0x166c, 0x52804f41),
                                     (0x1c5c, 0xd3506d1b), (0x1ca8, 0x531c7d02)))
    return {"ucsi_notice_bytes": 24, "cci_offset": 12, "orientation_offset": 16,
            "resume_body": "destination", "smem_host": 2, "smem_items": [606, 613, 634]}


def pdc_spi_profile(pdc):
    """Check only the fingerprinted A17 qcom-pdc.ko, without executing it."""
    error = "review A17 qcom-pdc SPI configuration"
    # File offsets in this ELF64 relocatable module. A BL instruction
    # alone does not identify its target. Verify its CALL26 relocation
    # against .text or the named undefined symbol in .symtab/.strtab.
    require(len(pdc) >= 0x8207, error)

    def call(rel, at, target):
        offset, info, addend = struct.unpack_from("<QQq", pdc, rel)
        index = info >> 32
        require(offset == at - 0x1000 and info & 0xffffffff == 283 and index < 222
                and struct.unpack_from("<I", pdc, at)[0] == 0x94000000, error)
        name, kind, _, section = struct.unpack_from("<IBBH", pdc, 0x5f98 + 24 * index)
        if isinstance(target, int):
            require(kind == 3 and section == 4 and addend == target - 0x1000, error)
        else:
            require(kind == 16 and section == 0 and not addend and name < 0xc1a
                    and pdc.startswith(target + b"\0", 0x75ed + name), error)

    call(0x3c28, 0x161c, b"of_address_to_resource")
    call(0x3ec8, 0x16e8, b"of_find_property")
    call(0x3f28, 0x1740, b"__ioremap")
    call(0x5110, 0x211c, b"_raw_spin_lock_irqsave")
    call(0x5158, 0x2154, 0x2214)  # readl
    call(0x51a0, 0x219c, 0x2294)  # writel
    call(0x5260, 0x21d0, b"_raw_spin_unlock_irqrestore")
    call(0x5278, 0x21e0, b"irq_chip_set_type_parent")
    # ADRP / ADD pairs reference the property name in .rodata and
    # the same lock at .bss + 0x24 for acquisition and release.
    for rel, high, low, symbol, addend in ((0x3e98, 0x16d8, 0x16e0, 137, 0x127),
                                           (0x50e0, 0x2108, 0x2114, 135, 0x24),
                                           (0x5230, 0x21c4, 0x21cc, 135, 0x24)):
        for pos, at, kind in ((rel, high, 275), (rel + 24, low, 277)):
            require(struct.unpack_from("<QQq", pdc, pos) ==
                    (at - 0x1000, (symbol << 32) | kind, addend), error)
    ops = (
        # Resource 1, presence of qcom,scm-spi-cfg, MMIO if absent.
        (0x1618, 0x52800021), (0x16fc, 0x1a9f07eb), (0x1704, 0x3900412b), (0x1710, 0xb40000a8),
        # Parent INTID - 32, word index * 4, low five bits select a single bit.
        (0x204c, 0xf9400515), (0x20c4, 0x510082b7), (0x20d4, 0x52800028), (0x20dc, 0x1a97b129),
        (0x20ec, 0x13057d38), (0x20f0, 0x531e7715),
        (0x2104, 0x121b6929), (0x2110, 0x4b0902f9), (0x2118, 0x9ad9211c),
        # MMIO branch, BIC for edge, ORR for level, same address for writel.
        (0x212c, 0x34000109), (0x2150, 0x8b150100), (0x215c, 0x121d7b6a), (0x2160, 0x0a3c0009),
        (0x2164, 0x2a1c000b), (0x2168, 0x71000d5f), (0x2174, 0x1a890161), (0x2178, 0x340000aa),
        (0x2190, 0x2a0103e0), (0x2194, 0x8b150108), (0x2198, 0xaa0803e1),
        # LDR W, DMB OSHLD and DMB OSHST, STR W.
        (0x2248, 0xb9400268), (0x224c, 0xd50331bf), (0x22d4, 0xd50332bf), (0x22d8, 0xb9000275))
    require(all(struct.unpack_from("<I", pdc, at)[0] == op for at, op in ops), error)
    return {"resource": 1, "intid_bias": 32, "word_bits": 32, "edge_bit": 0, "level_bit": 1,
            "locked_rmw": True, "reset_value": None, "hardware_verified": False}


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
    decimation = struct.unpack_from("<3I", controller, 23924)
    settling = struct.unpack_from("<3I", controller, 23936)
    # adc5_gen3_probe branches to 'mov w8,2' on a missing decimation property.
    # The defaults for settling index and averaging exponent are both zero.
    defaults = [struct.unpack_from("<I", controller, q)[0]
                for q in (0x464c, 0x468c, 0x4714, 0x4790, 0x47e4, 0x4800)]
    require(decimation == (85, 340, 1360) and settling == (15, 100, 200)
            and defaults == [0x37f80200, 0x52800048, 0x2a1f03e8, 0x2a1f03e8, 0x52800028, 0x1a881508]
            and all(struct.unpack_from("<I", controller, 0xbc0+32*n+24) == (8,)
                    for n in range(0x44, 0x4a)), "review ADC decimation, settling and scale")
    full_scale = struct.unpack_from("<I", controller, 0xb88+8)[0]
    low, high = struct.unpack_from("<II", scale, 0x2b98)
    reference_uv = ((low >> 5) & 65535) | (((high >> 5) & 65535) << 16)
    die = scale[0xa70:0xad0]
    require(full_scale == 28900 and reference_uv == 1875000
            and all(struct.unpack_from("<I", controller, 0xbc0+32*n+24) == (10,) for n in (3, 0x18))
            and hashlib.sha256(die).hexdigest() == DIE_HASH
            and struct.unpack_from("<ii", die, 8*8) == (551500, 0), "review die temperature curve")
    table = scale[256+12:256+12+168*8]
    require(hashlib.sha256(table).hexdigest() == TABLE_HASH and
            struct.unpack_from("<ii", table, 65*8) == (100000, 25*1024), "review ADC7 curve and units")
    return {"matched_modules": sorted(files), "thermistor_table_sha256": TABLE_HASH,
            "pmic_get": power_profile(files["qti_battery_charger"]),
            "alarms": alarms_profile(files["qcom-spmi-temp-alarm"]),
            "fan": fan_profile(files["soc_fan"]),
            "bcl": {"ibat_ua_per_code": ibat, "vbat_uv_per_code": vbat, "threshold_major": 4},
            "pdc_rising": {"gic_type": gic_pdc[0], "pin_type": gic_pdc[8]},
            "pdc_spi": pdc_spi_profile(pdc),
            "adsp_link": link_profile(files),
            "rpc": {"message_bytes": message, "metadata_tail": reserve, "sensor_pd": pd,
                    "arg_align": 128, "reply_bytes": [16, 24], "final_flags": [0, 3]},
            "die_adc": {"table_sha256": DIE_HASH, "reference_uv": reference_uv,
                        "full_scale": full_scale, "settle_us": settling[0], "points": len(die)//8},
            "voltage_adc": voltage_profile(controller, scale),
            "scale_per_c": 1024, "decimation": decimation[2], "settle_us": settling[2],
            "hardware_sampled": False}


def audit(path):
    with path.open("rb") as stream:
        return verify(selected(archive(stream)))
