#!/usr/bin/env python3
"""Repack the pinned SMMU handoff image for storage reports or a manual UFS boot."""
import argparse
from functools import partial
import gzip
import hashlib
from pathlib import Path
import runpy
import struct
import tomllib
import uuid
import zlib

repack = runpy.run_path(str(Path(__file__).with_name("repack-nx729j-probe.py")))
require = repack["require"]
SOURCE = "1b2ac2eb6a2ebdcfbb0269a9674bd78829917d3dd30fe6f0788de691b91d1bc4"
SHENG_ZAP = "4fd56fefa82c82a677b6ce09f24368cba47ed1b110d38860196787fb85cc17b4"
NX729J_ZAP = "3d6ed072b0887c0dae621f662564948932536e62c12d6feca2466c191b18b125"
ZAP_BYTES = 12088
# GMU and SQE in the verified d0eb069 desktop. These agree with the
# UniXNU 0531d414 pins, not every vendor's A740 firmware combination.
A740_DESKTOP = (
    ("GMU", 66844, "1a2a419c39046d3141fc5fed5aa7f971de2db40cc7a1d89693c3e26fad64dd98"),
    ("SQE", 75380, "6d38046654333a6a5a4ee77ab67abc24e3c0c5c68237513afe98e94da8fc9fcc"),
)
ADDON_SHA = "da363f950c6a6dd1dcc8d34d2c80985200b9a666b1b1e59e574ededb1c31fe90"
ADDON_DIR_SHA = "58359e6a8ac91554cbac18c59206887eb1458641a09efb627ebc9efde94dd5e8"
RM8_SHA = "5554ea05aac7d1a4ae8c8ec6707006cf7dbb6983f73534f62807fae5da7fe12b"
NET_SHA = "365a0774712619db6b526504a22bd2c8e68f07a9040702fb8d1db64ff699dada"
REPORTS = ((11, "UFS root check"), (12, "UFS media list"), (7, "SMMU info"))
BASE = ("-v serial=3 debug=0x14e kt_fixed_zones=120 -no_slto_panic use_contiguous_hint=0 "
        "native-source-storage=1 native-ufs-root=1 native-ufs-diagnostics=1 "
        "native-ufs-coherent=0 native-ufs-wb=0 data-persist=0 log=0 "
        "usb=0 dpu-scanout=0 backlight=0 wifi=0 bluetooth=0 touch=0 "
        "audio=0 adsp=0 gpu-power=0 gpu-metal=0 fb-gpu=0 timebase-hz=24000000 uefi-watchdog=1")


def menu(raw, title, direct, manual):
    entry = tomllib.loads(raw.decode())["entry"][0]
    require(entry["title"] == "macOS 27.3 - UFS" and entry["path"] == "Payloads/kernel.macho"
            and entry["initrd"] == "Payloads/scratch-data.img", "unexpected input")
    config = '''version = 1
[boot]
timeout = -1
fallback_timeout = 120
default = "shutdown"
[ui]
title = "NX729J - storage reports"
[kits]
autoload = false
'''
    for level, label in REPORTS:
        config += f'''[[entry]]
id = "probe{level}"
title = "{label}"
type = "xnu"
path = "Payloads/kernel.macho"
initrd = "Payloads/scratch-data.img"
args = "{BASE} native-ufs-probe={level}"
'''
    config += '''[[entry]]
id = "shutdown"
title = "Power off"
type = "action"
action = "shutdown"
'''
    parsed = tomllib.loads(config)
    require(parsed["boot"]["default"] == "shutdown" and len(parsed["entry"]) == 4,
            "bad diagnostic menu")
    data = config.encode()
    require(len(data) <= len(raw), f"menu needs {len(data)} B, have {len(raw)}")
    return data.ljust(len(raw), b" ")


LIMITS = ("vc-text=1 board-clock=0 platform-sleep=0 cpufreq-boost=0 "
          "thermal=0 thermal-level=0 boot-payload-release=0")


def boot_args(raw):
    entry = tomllib.loads(raw.decode())["entry"][0]
    require(entry["id"] == "xnu" and entry["path"] == "Payloads/kernel.macho"
            and entry["initrd"] == "Payloads/scratch-data.img", "unexpected boot entry")
    # Match the media report's UFS settings. RamBlock cannot write a 192 GiB
    # packed seed without a matching read/write overlay. Never reset on normal boot.
    omit = {"armcpu-spi-ipi", "armcpu-self-ipi", "offline-key-events", "offline-hid-input",
            "offline-hid-home", "keyboard", "ca-triple-buffer"}
    switches = {"smp": "0", "usb": "0", "ethernet": "0", "log": "0",
                "native-ufs-coherent": "0", "native-ufs-wb": "0", "native-ufs-diagnostics": "1"}
    removed = omit | switches.keys() | {s.partition("=")[0] for s in LIMITS.split()}
    args = [a for a in entry["args"].split() if a.partition("=")[0] not in removed]
    args.extend(f"{k}={v}" for k, v in switches.items())
    keys = [a.partition("=")[0] for a in args]
    require(len(keys) == len(set(keys)) and not {"native-ufs-probe", "autoreset", "data-reset"} & set(keys)
            and {"data-persist=2", "native-source-storage=1", "native-ufs-root=1",
                 "apfs-boot-shim=1", "gpu-addon=1", "offline-legacy-gop=1"} <= set(args),
            "unsafe or incomplete UFS settings")
    return " ".join(args)


def append_rm8(fat, *, network=False):
    """Use only zero padding in the pinned addon's final cluster. No new FAT links."""
    entry, first, size, base = 1067136, 6, 14278736, 1069056
    clusters = (size + 2047) // 2048
    end = base + 2048 * clusters
    require(isinstance(fat, bytearray) and len(fat) >= end and
            struct.unpack_from("<HBHB", fat, 11) == (512, 4, 32, 2) and
            struct.unpack_from("<II", fat, 32) == (524288, 1020), "unexpected rm8 FAT geometry")
    require(hashlib.sha256(fat[entry-64:entry+32]).hexdigest() == ADDON_DIR_SHA and
            struct.unpack_from("<H4xHI", fat, entry+20) == (0, first, size) and
            struct.unpack_from("<8sIIQ", fat, base) == (b"NGPUADD2", 373, 0, size) and
            hashlib.sha256(fat[base:base+size]).hexdigest() == ADDON_SHA, "unexpected rm8 addon")
    table = fat[16384:538624]
    require(table == fat[538624:1060864] and
            struct.unpack_from(f"<{clusters}I", table, first*4) == (*range(first+1, first+clusters), 0x0fffffff),
            "unexpected rm8 FAT chain")
    for i, (link,) in enumerate(struct.iter_unpack("<I", table)):
        if first <= (link & 0x0fffffff) < first+clusters:
            require(first <= i < first+clusters-1, "cross-linked rm8 chain")
    # Only one extra record fits in this cluster. Existing installed files
    # outside this record are never removed or changed by this repacker.
    name, digest = ("net", NET_SHA) if network else ("rm8", RM8_SHA)
    raw = Path(__file__).with_name(f"nx729j-{name}.sh").read_bytes().replace(b"\r\n", b"\n")
    require(hashlib.sha256(raw).hexdigest() == digest, f"unexpected {name} helper")
    data = zlib.compress(raw, 9)
    # NGPUADD2 names include the terminator. Mode has no execute or write bits.
    record = struct.pack("<IIQQ8s", 4, 0o444, len(raw), len(data), name.encode()) + data + bytes(-len(data) % 8)
    new = size + len(record)
    require(base + new <= end and not any(fat[base+size:end]) and zlib.decompress(data) == raw,
            "rm8 does not fit in unused addon space")
    fat[base+size:base+new] = record
    struct.pack_into("<IIQ", fat, base+8, 374, 0, new)
    struct.pack_into("<I", fat, entry+28, new)


def shim_prefix(payload, *, keep_addon=False, nx_preflight=False, nx_kiwi=False):
    """Validate the pinned FAT32 addon and optionally retain it alongside the APFS helper."""
    repack["check"]["check_chunks"](payload)
    fat = bytearray()
    for i in range(15):
        offset, size = struct.unpack_from("<II", payload, 24 + 8*i)
        fat.extend(repack["efi"].EfiDecompress(payload[offset:offset+size], size))
    require(struct.unpack_from("<HBHB", fat, 11) == (512, 4, 32, 2)
            and struct.unpack_from("<I", fat, 36)[0] == 1020, "unexpected FAT32 geometry")
    entry = 1067136
    first, size = struct.unpack_from("<HI", fat, entry + 26)
    require(fat[entry:entry+11] == b"KERNEL~1GPU" and first == 6, "unexpected addon entry")
    base = (32 + 2*1020)*512 + (first-2)*2048
    addon = fat[base:base+size]
    require(hashlib.sha256(addon).hexdigest() == ADDON_SHA, "wrong addon extent")
    magic, count, flags, total = struct.unpack_from("<8sIIQ", addon)
    require(magic == b"NGPUADD2" and total == size and count == 373, "unexpected addon header")
    pos, records = 24, []
    for _ in range(count):
        length, mode, unpacked, packed = struct.unpack_from("<IIQQ", addon, pos)
        data = pos + 24 + ((length + 7) & ~7)
        end = data + ((packed + 7) & ~7)
        require(end <= size, "truncated addon")
        if addon[pos+24:pos+24+length] == b"bootshim/apfs_boot_util\0":
            require(mode & 0o111 and len(zlib.decompress(addon[data:data+packed])) == unpacked,
                    "invalid APFS helper")
            records.append(addon[pos:end])
        pos = end
    require(pos == size and len(records) == 1, "expected exactly one boot helper")
    if nx_preflight:
        require(keep_addon, "rm8 requires the original GPU addon")
        append_rm8(fat, network=nx_kiwi)
        return bytes(fat)
    if keep_addon:
        # Original FAT, including both tables and the directory size, untouched.
        return bytes(fat)
    new_size = 24 + len(records[0])
    require(new_size <= 2048, "helper exceeds one FAT cluster")
    clusters = (size + 2047) // 2048
    for table in (32, 32+1020):
        start = table*512 + first*4
        chain = struct.unpack_from(f"<{clusters}I", fat, start)
        require(chain[:-1] == tuple(range(first+1, first+clusters)) and chain[-1] >= 0xffffff8,
                "unexpected FAT chain")
        fat[start:start+clusters*4] = struct.pack("<I", chain[-1]) + bytes(4*(clusters-1))
    require(fat[512:516] == b"RRaA" and fat[996:1000] == b"rrAa", "bad FSInfo")
    free, = struct.unpack_from("<I", fat, 1000)
    struct.pack_into("<I", fat, 1000, free + clusters - 1)
    struct.pack_into("<I", fat, entry+28, new_size)
    fat[base:base+clusters*2048] = (struct.pack("<8sIIQ", magic, 1, flags, new_size)
                                    + records[0]).ljust(clusters*2048, b"\0")
    return bytes(fat)


def seed_identity(seed):
    """Read the single APFS volume identity using the upstream packed ramdisk layout."""
    magic, version, block, size, count = struct.unpack_from("<8sIIQQ", seed)
    pos = 32 + count * 16
    require((magic, version, block, size) == (b"DBRDISK1", 1, 4096, 192 << 30)
            and pos <= len(seed), "wrong Data seed header")
    ids = set()
    for i in range(count):
        offset, length = struct.unpack_from("<QQ", seed, 32 + 16*i)
        require(not (offset % block or length % block) and offset + length <= size
                and pos + length <= len(seed), "bad Data extent")
        for start in range(pos, pos + length, block):
            if seed[start+32:start+36] == b"APSB":
                ids.add(uuid.UUID(bytes=bytes(seed[start+240:start+256])))
        pos += length
    require(pos == len(seed) and len(ids) == 1 and all(u.int for u in ids), "bad Data UUID")
    return str(ids.pop()).upper()


def nx729j_zap_slot(kernel, firmware, *, installed, desktop=False):
    """Validate the only A740 slot in either the staged or installed collection."""
    require(len(firmware) == ZAP_BYTES and hashlib.sha256(firmware).hexdigest() == NX729J_ZAP,
            "expected the pinned NX729J vendor/firmware/a740_zap.mbn")
    # Both vendor files have the same ELF header, loadable segment and padding.
    # The kit emits a page-aligned image followed by its uint64_t size.
    prefix = firmware[:8192]
    pos = kernel.find(prefix)
    end = pos + ZAP_BYTES
    require(pos > 0 and pos % 4096 == 0 and kernel.find(prefix, pos + 1) == -1
            and kernel[end:end+8] == struct.pack("<Q", ZAP_BYTES)
            and hashlib.sha256(kernel[pos:end]).hexdigest() == (NX729J_ZAP if installed else SHENG_ZAP),
            "missing or ambiguous Adreno firmware")
    first = pos
    if desktop:
        # build-adreno740-kits.py puts all three images in a single
        # assembly object. Work backwards from ZAP so different link
        # addresses do not change the checks. Each blob is page aligned,
        # then padded to 8 bytes and followed by a little-endian .quad.
        for label, size, digest in reversed(A740_DESKTOP):
            aligned = (size + 7) & ~7
            first -= (aligned + 8 + 4095) & ~4095
            require(first > 0 and kernel[first+aligned:first+aligned+8] == struct.pack("<Q", size)
                    and hashlib.sha256(kernel[first:first+size]).hexdigest() == digest,
                    f"unexpected desktop A740 {label} object")
            require(kernel.count(kernel[first:first+size]) == 1,
                    f"ambiguous desktop A740 {label} object")
    count, length = struct.unpack_from("<II", kernel, 16)
    offset = 32
    found = 0
    require(count <= length // 8 and offset + length <= len(kernel), "bad kernel load commands")
    for _ in range(count):
        require(offset + 8 <= 32 + length, "truncated kernel command")
        cmd, size = struct.unpack_from("<II", kernel, offset)
        require(8 <= size <= 32 + length - offset, "bad kernel command size")
        if cmd == 0x19:  # LC_SEGMENT_64
            require(size >= 72, "short kernel segment")
            name, start, n = struct.unpack_from("<16s16xQQ", kernel, offset + 8)
            if start < end + 8 and start + n > first:
                require(name.rstrip(b"\0") == b"__DATA_CONST" and start <= first
                        and end + 8 <= start + n <= len(kernel), "firmware outside constant data")
                found += 1
        offset += size
    require(offset == 32 + length and found == 1, "expected one firmware segment")
    return pos


def with_nx729j_zap(kernel, firmware):
    """Select the complete vendor-signed A740 MBN in the kit's constant data."""
    pos = nx729j_zap_slot(kernel, firmware, installed=False)
    return kernel[:pos] + firmware + kernel[pos + ZAP_BYTES:]


def replace_kernel(fat, kernel, digest, *, zap=None):
    """Replace the pinned kernel, keeping every other file in its original clusters."""
    require(hashlib.sha256(kernel).hexdigest() == digest, "staged kernel SHA256 mismatch")
    require(kernel[:16] == bytes.fromhex("cffaedfe0c000001020000c00c000000")
            and all(s in kernel for s in (b"NXWDT t=", b"NXMON t=", b"_source_corecrypto14_bootstrap\0",
                                          b"NX729J UFS route changed before handoff")),
            "not the staged NX729J diagnostic kernel")
    identity = seed_identity(fat[15802368:15802368+21774496]).encode()
    require(kernel.count(identity) == 1, "kernel and Data seed do not match")
    if zap is not None:
        kernel = with_nx729j_zap(kernel, zap)
        print("NX729J GPU kernel SHA256", hashlib.sha256(kernel).hexdigest())
    write_kernel_extent(fat, kernel)


def write_kernel_extent(fat, kernel):
    entry, first, old_end, extra, cluster = 1067616, 17844, 90636, 90639, 2048
    base = 1060864
    old = (old_end - first) * cluster
    start = base + (first-2) * cluster
    require(fat[entry:entry+11] == b"KERNEL~1MAC"
            and struct.unpack_from("<HI", fat, entry+26) == (first, old)
            and hashlib.sha256(fat[start:start+old]).hexdigest() ==
            "2ca4e7ce5cede76c4b86748c1026fb795fecae5957431a2dacb4c5c134c4910a",
            "unexpected original kernel")
    require(abs(len(kernel) - old) <= 4 << 20, "unexpected kernel size change")
    needed = (len(kernel) + cluster - 1) // cluster
    delta = needed - old // cluster
    # The root policies and menu occupy the three clusters after the kernel.
    chain = list(range(first, min(old_end, first + needed))) + list(range(extra, extra + delta))
    require(fat[16384:538624] == fat[538624:1060864], "FAT copies differ")
    for table in (16384, 538624):
        links = list(struct.unpack_from("<130556I", fat, table))
        require(links[first:old_end] == list(range(first+1, old_end)) + [0xfffffff]
                and not any(links[extra:extra+max(0, delta)]), "kernel chain not available")
        links[first:old_end] = [0] * (old_end - first)
        for a, b in zip(chain, chain[1:] + [0xfffffff], strict=True):
            links[a] = b
        struct.pack_into("<130556I", fat, table, *links)
    free, = struct.unpack_from("<I", fat, 1000)
    require(free - delta == links[2:].count(0), "incorrect FSInfo free count")
    struct.pack_into("<II", fat, 1000, free - delta, links.index(0, 2))
    struct.pack_into("<I", fat, entry+28, len(kernel))
    fat[start:start+old] = kernel[:old].ljust(old, b"\0")
    if delta > 0:
        tail = base + (extra-2)*cluster
        fat[tail:tail+delta*cluster] = kernel[old:].ljust(delta*cluster, b"\0")


def extend_landscape_menu(fat):
    """Grow only the pinned UniXNU TOML inside its two existing FAT32 clusters."""
    entry, first, old, new = 1065120, 90637, 2552, 3840
    start = 1060864 + (first - 2) * 2048
    require(len(fat) == 256 << 20 and struct.unpack_from("<HBHB", fat, 11) == (512, 4, 32, 2)
            and struct.unpack_from("<II", fat, 32) == (524288, 1020), "unexpected menu FAT32 geometry")
    require(fat[entry:entry+12] == b"UNIXNU~1TOM\x20" and
            struct.unpack_from("<H4xHI", fat, entry+20) == (first >> 16, first & 0xffff, old),
            "unexpected UniXNU menu entry")
    for table in (16384, 538624):
        require(struct.unpack_from("<II", fat, table + first*4) == (first+1, 0x0fffffff),
                "unexpected UniXNU menu chain")
    # patch_payload finds the menu by its header and the next NUL in the
    # same 1 MiB EFI chunk. Leave the final 256 bytes of the allocation zero.
    require(start >> 20 == (start + 4095) >> 20
            and fat[start:start+old].startswith(b"version = 1\n[boot]\n")
            and b"\0" not in fat[start:start+old] and not any(fat[start+old:start+4096]),
            "unexpected UniXNU menu contents or padding")
    fat[start+old:start+new] = b" " * (new-old)
    struct.pack_into("<I", fat, entry+28, new)


def update_prefix(payload, kernel, digest, *, keep_addon=False, zap=None, nx_landscape=False, nx_fullscreen=False,
                  nx_plain_artwork=False, nx_preflight=False, nx_kiwi=False):
    require(not nx_kiwi or nx_preflight, "Kiwi requires NX729J preflight")
    require(not nx_preflight or (nx_plain_artwork and keep_addon and zap), "incomplete preflight profile")
    require(not nx_plain_artwork or nx_fullscreen, "plain artwork requires the fullscreen ADT")
    require(not nx_fullscreen or nx_landscape, "fullscreen needs the NX729J landscape profile")
    fat = bytearray(shim_prefix(payload, keep_addon=keep_addon, nx_preflight=nx_preflight, nx_kiwi=nx_kiwi))
    for i in range(15, struct.unpack_from("<I", payload, 20)[0]):
        offset, size = struct.unpack_from("<II", payload, 24 + 8*i)
        fat.extend(repack["efi"].EfiDecompress(payload[offset:offset+size], size))
    replace_kernel(fat, kernel, digest, zap=zap)
    if nx_landscape:
        extend_landscape_menu(fat)
    if nx_fullscreen:
        cutout = runpy.run_path(str(Path(__file__).with_name("nx729j_cutout.py")))
        cutout["remove_nx_cutout"](fat, plain_artwork=nx_plain_artwork)
    return bytes(fat)


def hardware_args(line):
    """Sample inherited WCN/ADSP state without enabling the controllers."""
    tokens = line.split()
    changes = {"wifi=0": "wifi=1", "adsp=0": "adsp=1",
               "log-gpu=1": "log-wifi=1", "log-display=1": "log-audio=1"}
    baseline = {"audio=0", "cam=0", "usb=0", "nx-touch=2", "buttons=2", "nx-panel=3",
                "platform-sleep=0", "log=1", "log-sys=1", "data-persist=2"}
    keys = [arg.partition("=")[0] for arg in tokens]
    require(baseline.union(changes) <= set(tokens) and len(keys) == len(set(keys))
            and not {"battery", "bluetooth", "awdl", "data-reset", "autoreset", "log-audio", "log-wifi"} & set(keys)
            and not any(k.startswith(("wifi-", "bluetooth-", "adsp-", "battery-")) for k in keys),
            "unexpected NX729J hardware survey baseline")
    return " ".join(changes.get(arg, arg) for arg in tokens)


def graphics_entries(common, logged, timesync, metal, one_ring, cpu_tables, nx_gpu, nx_touch, nx_wcn,
                     nx_screen=False, nx_keys=False, nx_fence=False, nx_landscape=False, nx_hardware=False):
    """Keep the camera disabled and reserve logging for manual comparison entries."""
    label = "macOS - no camera"
    switches = {}
    if timesync:
        # IOTimeSyncFamily derives the clock identifier from en0, even offline.
        label = "macOS - TimeSync"
        switches["ethernet=0"] = "ethernet=1"
    if metal:
        label = "macOS - Adreno 740"
        switches.update({"gpu-addon=0": "gpu-addon=1", "gpu-power=0": "gpu-power=9", "gpu-metal=0": "gpu-metal=1"})
    if one_ring:
        label = "macOS - CPU tables" if cpu_tables else "macOS - GPU one ring"
    if nx_gpu:
        label = "macOS - NX729J GPU"

    def arguments(line):
        tokens = line.split()
        required = {"wifi=0", "awdl=0", "usb=0", "gpu-dcvs=0", "fb-gpu=0", "dpu-scanout=0",
                    "data-persist=2", "apfs-boot-shim=1", "smp=1", "memory-outside=0"}
        require(required.union(switches) <= set(tokens), "unexpected graphics baseline")
        if one_ring:
            # Both switches default to zero. Avoid flooding the 128 KiB
            # message ring with process events, and leave DCVS off.
            require("exec-log=1" in tokens, "expected process tracing")
            tokens.remove("exec-log=1")
            tokens.remove("gpu-dcvs=0")
            tokens.append("gpu-preempt=0")
            if cpu_tables:
                # AWDL is opt-in. Keep per-process address spaces, switching
                # them from the CPU with the GPU idle instead of in-ring.
                tokens.remove("awdl=0")
                tokens.append("gpu-ttbr=1")
            if nx_gpu:
                # All three probes require explicit opt-in. Make room for
                # the slot groups without enabling any additional hardware.
                for arg in ("awdl=0", "bluetooth=0", "fingerprint=0"):
                    tokens.remove(arg)
                if "log=1" in tokens:
                    tokens.extend(("log-gpu=1", "log-display=1", "log-sys=1"))
        return " ".join(switches.get(arg, arg) for arg in tokens) + " nx-panel=1 cam=0"

    normal = arguments(common)
    test = arguments(logged)
    test_label = label + " log"
    if nx_touch:
        # Select the Goodix transport exclusively, even on mixed profiles.
        require(test.split().count("touch=0") == 1 and "log=1" in test.split(), "unexpected touch baseline")
        mode = "nx-touch=2" if nx_screen else "nx-touch=1"
        test = " ".join(mode if a == "touch=0" else a for a in test.split())
        test_label = "macOS - direct touch log" if nx_screen else "macOS - GT9916R log"
        if nx_screen:
            require(normal.split().count("touch=0") == 1 and "log=0" in normal.split(), "unexpected touchpad baseline")
            control_mode = "nx-touch=2" if nx_keys else "nx-touch=1"
            normal = " ".join(control_mode if a == "touch=0" else a for a in normal.split())
            label = "macOS - direct touch" if nx_keys else "macOS - touchpad"
    if nx_keys:
        require(all(line.split().count("buttons=0") == 1 for line in (normal, test)), "unexpected side key baseline")
        test = " ".join("buttons=2" if a == "buttons=0" else a for a in test.split())
        test_label = "macOS - touch and keys log"
    if nx_fence:
        # Keep touch and side keys active in both entries. The landscape
        # comparison uses the GPU completion wait in both orientations.
        normal = " ".join("buttons=2" if a == "buttons=0" else a for a in normal.split())
        log_args = {"log=0", "log=1", "nx-run=1", "nx-run=2", "log-gpu=1", "log-display=1", "log-sys=1"}
        require(test.split().count("nx-panel=1") == 1 and
                [a for a in normal.split() if a not in log_args] == [a for a in test.split() if a not in log_args],
                "unexpected GPU wait baseline")

        def panel_mode(line, mode):
            return " ".join(f"nx-panel={mode}" if a == "nx-panel=1" else a for a in line.split())

        if nx_landscape:
            require({"wifi=0", "adsp=0"} <= set(normal.split()), "unexpected landscape peripheral settings")
            large = panel_mode(test, 3)
            large_title = "macOS - large landscape"
            if nx_hardware:
                large = hardware_args(large)
                large_title = "macOS - large + HW check"
            return [("xnu", "macOS - portrait", panel_mode(normal, 2)),
                    ("record", large_title, large),
                    ("native", "macOS - native landscape", panel_mode(test, 4))]
        test = panel_mode(test, 2)
        label, test_label = "macOS - touch and keys", "macOS - GPU wait log"
    if nx_wcn:
        # WifiProbe stage 1 snapshots inherited state. Stage 2 would program
        # shared rails, PCIe and DMA. Do not take a numeric level from the CLI.
        tokens = test.split()
        require({"wifi=0", "log-gpu=1", "log-sys=1", "log=1", "touch=0"} <= set(tokens)
                and not any(t.startswith(("wifi-", "bluetooth=", "awdl=", "nx-touch=")) for t in tokens),
                "unexpected WCN baseline")
        tokens[tokens.index("wifi=0")] = "wifi=1"
        tokens[tokens.index("log-gpu=1")] = "log-wifi=1"
        test = " ".join(tokens)
        test_label = "macOS - WCN state log"
    return [("xnu", label, normal), ("record", test_label, test)]


def console_menu(raw, title, direct, manual, *, install=False, trace=False, shim=False,
                 snapshot=False, timing=False, window=False, watchdog=False, irq=False, progress=False,
                 pe_log=False, burst=False, single=False, wait=False, panel=False, no_display=False,
                 no_camera=False, timesync=False, metal=False, one_ring=False, cpu_tables=False, nx_gpu=False,
                 nx_touch=False, nx_wcn=False, nx_screen=False, nx_keys=False, nx_fence=False,
                 nx_landscape=False, nx_hardware=False, nx_preflight=False, nx_rails=False, nx_kiwi=False,
                 nx_spmi=False, nx_link=False, nx_wire=False, nx_acm=False,
                 nx_usb_preflight=False):
    require(not nx_acm or nx_wire, "USB ACM requires Wire")
    require(not (nx_acm and nx_usb_preflight), "USB ACM and HS preflight are mutually exclusive")
    require(not nx_wire or nx_link, "Wire requires Link")
    require(not nx_link or nx_spmi, "Link requires SPMI")
    require(not nx_spmi or nx_kiwi, "SPMI requires Kiwi")
    require(not nx_kiwi or nx_rails, "Kiwi requires wireless resources")
    require(not nx_rails or nx_preflight, "wireless resources require preflight")
    require(not nx_preflight or nx_hardware, "preflight needs the hardware survey")
    require(not nx_hardware or nx_landscape, "hardware survey needs the NX729J landscape profile")
    require(not nx_landscape or nx_fence, "landscape needs the NX729J GPU wait profile")
    require(not nx_fence or nx_keys, "GPU wait needs the NX729J side key profile")
    require(not nx_keys or nx_screen, "side keys need the NX729J direct touch profile")
    require(not nx_screen or nx_touch, "direct touch needs the NX729J touch profile")
    require(not (nx_touch and nx_wcn), "test touch and wireless separately")
    require(not (nx_touch or nx_wcn) or nx_gpu, "peripheral tests require the NX729J GPU profile")
    require(not nx_gpu or (one_ring and not cpu_tables), "NX729J GPU needs the single ring control")
    require(not cpu_tables or one_ring, "CPU table switching comparison needs one ring")
    require(not one_ring or metal, "GPU queue comparison needs Metal")
    require(not metal or timesync, "Metal needs the TimeSync source")
    require(not timesync or no_camera, "TimeSync needs the camera disabled")
    require(not no_camera or panel, "camera isolation needs the AppleDisplay log")
    require(not no_display or (burst and not (single or wait or panel)), "display control needs its own SMP burst log")
    require(not panel or (burst and not single and not wait), "panel test needs its own SMP burst log")
    require(not wait or (burst and not single), "pre-mount wait needs the SMP burst log")
    require(not single or burst, "single-core comparison needs the burst log")
    require(not burst or pe_log, "burst needs the PE log menu")
    require(not pe_log or progress, "PE logging needs the progress sampler")
    require(not (irq or progress) or watchdog, "comparison needs the diagnostic kernel")
    require(not (irq and progress), "choose only one comparison")
    require(not watchdog or window, "watchdog needs the SMP memory window")
    require(not (snapshot or timing or window) or shim, "SMP tests need the APFS helper")
    require(not (install and (trace or shim)), "trace cannot initialize Data")
    normal = boot_args(raw)
    # Override the sheng defaults in BootWatchdogPolicy.c and mirror the
    # kernel console onto the firmware framebuffer until display takeover.
    config = '''version = 1
[boot]
timeout = -1
fallback_timeout=120
default = "shutdown"
[kits]
autoload=false
'''
    boot = f"{normal} {LIMITS}"
    entries = [("xnu", "macOS 27.3 - text console", boot)]
    if install:
        entries.append(("install", "Initialize macOS Data and boot", boot))
        require(len((boot + " data-reset=1").encode()) <= 1000, "install arguments too long")
    elif trace or shim:
        # ShengAls defaults to off. Recover six bytes for the write-through switch.
        traced = " ".join(a for a in boot.split() if a != "als=0") + " exec-log=1"
        if shim:
            # The APFS shim installer independently imports the addon when GPU loading is off.
            traced = traced.replace("gpu-addon=1", "gpu-addon=0")
        label = "macOS APFS" if shim else "macOS"
        entries = [("xnu", label + " - direct writes", traced + " data-fua=1"),
                   ("cached", label + " - cached writes", traced + " data-fua=0")]
        if snapshot or timing or window:
            # Preserve the real read/write Data mount and APFS boot helper in both paths.
            common = " ".join(a for a in entries[0][2].split()
                              if a not in {"offline-mobile-graphics-client=1", "native-ufs-diagnostics=1"})
            smp = common.replace("smp=0", "smp=1") + " armcpu-spi-ipi=1 armcpu-self-ipi=1"
            if window:
                inside = smp + " memory-outside=0"
                entries = [("xnu", "SMP - main memory", inside),
                           ("quiet", "SMP - graphics", inside.replace("vc-text=1", "vc-text=0").replace("exec-log=1", "exec-log=0"))]
                if watchdog:
                    entries = [("xnu", "SMP - watchdog log", inside + " nx-wdt=1"),
                               ("normal", "SMP - main memory", inside)]
                    if irq or progress:
                        # HidInputProbe requires explicit touch-hid=1 before split
                        # matters. Omit both unused options to stay below 1000 B.
                        common = " ".join(a for a in inside.split()
                                          if a not in {"touch-split=0", "touch-hid=0"}) + " nx-wdt=1"
                        if progress:
                            common += " nx-run=1"
                            entries = [("xnu", "SMP - run counters", common),
                                       ("clock", "SMP - kernel time", common + " timebase-user=0")]
                            if pe_log:
                                # Retain the original first entry. Only the manual second entry
                                # enables the existing log writer in the fixed tail reservation.
                                require("log=0" in common.split() and "log-reserve=" not in common,
                                        "unexpected log reservation")
                                logged = " ".join("log=1" if a == "log=0" else a for a in common.split())
                                entries[1] = ("record", "macOS - save log for PE", logged)
                                if burst:
                                    logged = logged.replace("nx-run=1", "nx-run=2")
                                    title = "macOS - 250ms display log"
                                    if single:
                                        require("smp=1" in logged.split(), "missing SMP control")
                                        logged = " ".join("smp=0" if a == "smp=1" else a for a in logged.split())
                                        title = "macOS - 250ms single CPU"
                                    if wait:
                                        require("smp=1" in logged.split(), "missing SMP control")
                                        logged += " nx-wait=8"
                                        title = "macOS - wait 8s then boot"
                                    if panel and not no_camera:
                                        logged += " nx-panel=1"
                                        title = "macOS - AppleDisplay log"
                                    if no_display:
                                        tokens = logged.split()
                                        require(tokens.count("offline-legacy-register=1") == 1 and "vc-text=1" in tokens,
                                                "expected a legacy display and text console")
                                        tokens[tokens.index("offline-legacy-register=1")] = "offline-legacy-register=0"
                                        logged = " ".join(tokens)
                                        title = "macOS - text only log"
                                    if no_camera:
                                        entries = graphics_entries(common, logged, timesync, metal, one_ring, cpu_tables,
                                                                   nx_gpu, nx_touch, nx_wcn, nx_screen, nx_keys,
                                                                   nx_fence, nx_landscape, nx_hardware)
                                    else:
                                        entries[1] = ("record", title, logged)
                        else:
                            entries = [("xnu", "SMP - IRQ on CPU0", common + " armcpu-spi-cpu=0"),
                                       ("paced", "SMP - UFS paced", common + " native-ufs-wait=0")]
            elif timing:
                # No autoreset: uefi-watchdog=0 skips XNU takeover and leaves the
                # firmware's watchdog unchanged. An armed timer may expire.
                entries = [("xnu", "SMP - firmware timer", smp.replace("uefi-watchdog=1", "uefi-watchdog=0")),
                           ("ping", "SMP - XNU keepalive", smp)]
            else:
                entries = [("stats6", "APFS - stop at 6s", common + " native-ufs-probe=13 native-ufs-stats-delay=6"),
                           ("xnu", "macOS APFS - SMP", smp)]
    else:
        for delay in (3, 12):
            entries.append((f"stats{delay}", f"UFS stop {delay}s",
                            f"{BASE} {LIMITS} native-ufs-probe=13 native-ufs-stats-delay={delay}"))
    if nx_usb_preflight:
        # Linux v6.18's NX729J minimal DTS uses a fixed peripheral role and
        # maximum-speed = "high-speed".  Keep this entry read-only.  It is
        # deliberately separate from nx-acm=1, which owns SMMU/DWC3 DMA.
        tokens = boot.split()
        for i, token in enumerate(tokens):
            if token.startswith("nx-kiwi="):
                tokens[i] = "nx-kiwi=0"
        if not any(t.startswith("nx-kiwi=") for t in tokens):
            tokens.append("nx-kiwi=0")
        # DarwinBoot has a 1000-byte argument budget.  These optional
        # diagnostics are unrelated to a read-only USB handoff and are the
        # first three removed when the existing profile is near that limit.
        tokens = [t for t in tokens if t not in {"ci-mps=0", "als=0", "gpu-dcvs=0"}]
        tokens.append("nx-acm-preflight=1")
        entries = [("xnu", "macOS - USB HS preflight", " ".join(tokens)),
                   ("text", "macOS - text console", boot)]
    if nx_preflight:
        ident, label, cmd = entries[1]
        tokens = cmd.split()
        require(len(entries) == 3 and (ident, label) == ("record", "macOS - large + HW check") and
                tokens.count("adsp=1") == 1, "wrong preflight entry")
        tokens[tokens.index("adsp=1")] = "adsp=3"
        label = "macOS - driver checks"
        if nx_rails:
            # Stay within DarwinBoot's argument budget. Firmware status is
            # still visible in kern.rm8 even without its audio slot group.
            require({"wifi=1", "log-wifi=1", "log-audio=1", "adsp=3", "audio=0"} <= set(tokens) and
                    not any(t.startswith("nx-rails=") for t in tokens), "unexpected wireless resource baseline")
            tokens[tokens.index("log-audio=1")] = "nx-rails=1"
            label = "macOS - Wi-Fi rail check"
            if nx_kiwi:
                # Avoid concurrent modem reads while loading the radio image.
                tokens[tokens.index("adsp=3")] = "adsp=0"
                level = 4 if nx_wire else 3 if nx_link else 2 if nx_spmi else 1
                tokens[tokens.index("log-wifi=1")] = f"nx-kiwi={level}"
                label = "macOS - NX729J " + {1: "Kiwi", 2: "SPMI", 3: "Link", 4: "Wire"}[level]
                if nx_acm:
                    # Keep the two known desktop profiles intact. Avoid a second
                    # observer and any concurrent S1 setup for the video engine.
                    require({"nx-rails=1", "native-ufs-coherent=0", "log-sys=1", "dpu-scanout=0",
                             "usb=0", "cam=0", "board-clock=0", "cpufreq=0"} <= set(tokens) and
                            not any(a.startswith(("nx-acm=", "sheng-video=", "log-power=")) for a in tokens),
                            "unexpected USB ACM baseline")
                    tokens[tokens.index("nx-rails=1")] = "nx-acm=1"
                    tokens[tokens.index("log-sys=1")] = "sheng-video=0"
                    label = "macOS - USB serial"
        entries[1] = (ident, label, " ".join(tokens))
    for ident, label, cmd in entries:
        keys = [a.partition("=")[0] for a in cmd.split()]
        require(len(cmd.encode()) <= 1000 and len(keys) == len(set(keys)), "bad kernel arguments")
        config += f'''[[entry]]
id="{ident}"
title="{label}"
type="xnu"
path="Payloads/kernel.macho"
initrd="Payloads/scratch-data.img"
args="{cmd}"
'''
        if ident == "install":
            config += '''confirm="Erase macOS Data and initialize from this seed?"
confirm_titles=["Erase Data and boot"]
confirm_args=["data-reset=1"]
'''
    config += '''[[entry]]
id = "shutdown"
title = "Power off"
type = "action"
action = "shutdown"
'''
    parsed = tomllib.loads(config)
    first, second = parsed["entry"][:2]
    normal = second if snapshot else first
    require(parsed["boot"]["default"] == "shutdown" and "confirm" not in normal
            and normal["id"] == "xnu" and "native-ufs-probe" not in normal["args"]
            and config.count("data-reset") == int(install),
            "unexpected reset or probe")
    if install:
        require(second["args"] == first["args"] and second["confirm"] and
                second["confirm_args"] == ["data-reset=1"], "unsafe install entry")
    data = config.encode()
    require(len(data) <= len(raw), f"menu needs {len(data)} B, have {len(raw)}")
    return data.ljust(len(raw), b" ")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    modes = parser.add_mutually_exclusive_group()
    modes.add_argument("--console", action="store_true",
                       help="text console boot and two timed read-only checkpoints, no erase option")
    modes.add_argument("--install", action="store_true",
                       help="text console boot and a separately confirmed macOS Data erase option")
    modes.add_argument("--trace", action="store_true",
                       help="log process starts and exits with write-through and cached Data options")
    modes.add_argument("--shim-only", action="store_true",
                       help="trace boot with only the existing APFS helper in the addon")
    modes.add_argument("--snapshot", action="store_true",
                       help="APFS helper with a timed diagnostic stop and separate SMP boot")
    modes.add_argument("--timing", action="store_true",
                       help="compare untouched firmware timer and inherited watchdog servicing on SMP")
    modes.add_argument("--window", action="store_true",
                       help="SMP with memory outside DarwinBoot's main window excluded")
    modes.add_argument("--watchdog", type=Path, metavar="KERNEL",
                       help="stage an installation-matched kernel with manual watchdog diagnostics")
    parser.add_argument("--kernel-sha256", help="staged digest from the kernel build log")
    comparison = parser.add_mutually_exclusive_group()
    comparison.add_argument("--irq", action="store_true", help="compare boot-core SPI routing and paced UFS waits")
    comparison.add_argument("--progress", action="store_true", help="sample independent kernel progress and compare time reads")
    comparison.add_argument("--pe-log", action="store_true", help="manual second entry writes the UFS log for PE retrieval")
    comparison.add_argument("--pe-burst", action="store_true", help="manual second entry samples display state and logs every 250 ms during early boot")
    comparison.add_argument("--pe-single", action="store_true", help="like --pe-burst with secondary CPU startup off in the second entry")
    comparison.add_argument("--pe-wait", action="store_true", help="like --pe-burst with an 8 second pause before BSD root mount")
    comparison.add_argument("--pe-panel", action="store_true", help="like --pe-burst with the AppleDisplay fallback")
    comparison.add_argument("--pe-no-display", action="store_true", help="like --pe-burst without legacy display registration")
    comparison.add_argument("--pe-no-camera", action="store_true", help="AppleDisplay with the sheng camera worker disabled in both entries")
    comparison.add_argument("--pe-timesync", action="store_true", help="add the en0 clock source to both no-camera entries, radios off")
    comparison.add_argument("--pe-metal", action="store_true", help="TimeSync with the original GPU addon and Adreno 740 Metal service")
    comparison.add_argument("--pe-one-ring", action="store_true", help="Metal without GPU ring switching or per-process log noise")
    comparison.add_argument("--pe-cpu-tables", action="store_true", help="one ring with GPU-idle CPU switching of per-process page tables")
    comparison.add_argument("--pe-nx-gpu", type=Path, metavar="MBN",
                            help="one ring with the original NX729J A740 ZAP file and separate GPU/display log slots")
    comparison.add_argument("--pe-nx-touch", type=Path, metavar="MBN",
                            help="NX729J GPU plus a GT9916R pointer in the manual logging entry only")
    comparison.add_argument("--pe-nx-screen", type=Path, metavar="MBN",
                            help="NX729J GPU with a GT9916R touchpad or direct touchscreen with logging")
    comparison.add_argument("--pe-nx-keys", type=Path, metavar="MBN",
                            help="NX729J direct touch with side keys enabled only in the logging entry")
    comparison.add_argument("--pe-nx-fence", type=Path, metavar="MBN",
                            help="NX729J touch and side keys with GPU completion wait in the logging entry")
    comparison.add_argument("--pe-nx-landscape", type=Path, metavar="MBN",
                            help="NX729J portrait or logged large/native landscape with GPU wait, touch and keys")
    parser.add_argument("--nx-fullscreen", action="store_true",
                        help="remove the MacBook cutout from the pinned ADT with --pe-nx-landscape")
    parser.add_argument("--nx-plain-artwork", action="store_true",
                        help="use generic display artwork instead of subtype 1986, implies --nx-fullscreen")
    comparison.add_argument("--pe-nx-hardware", type=Path, metavar="MBN",
                            help="fullscreen landscape with read-only WCN/ADSP samples in the large entry only")
    comparison.add_argument("--pe-nx-preflight", type=Path, metavar="MBN",
                            help="plain artwork, manual rm8 helper and read-only firmware checks in the large entry")
    comparison.add_argument("--pe-nx-rails", type=Path, metavar="MBN",
                            help="preflight plus read-only wireless supply metadata and TCS0 in the large entry")
    comparison.add_argument("--pe-nx-kiwi", type=Path, metavar="MBN",
                            help="load the A17 AMSS candidate locally, keep RF off, include the manual LAN helper")
    comparison.add_argument("--pe-nx-spmi", type=Path, metavar="MBN",
                            help="Kiwi plus read-only SPMI supply checks in the large entry, keep RF off")
    comparison.add_argument("--pe-nx-link", type=Path, metavar="MBN",
                            help="SPMI plus a read-only USB handoff sample, no controller activation or RF")
    comparison.add_argument("--pe-nx-acm", type=Path, metavar="MBN",
                            help="opt in to the NX729J device-only USB serial port on the large entry")
    comparison.add_argument("--pe-nx-acm-preflight", action="store_true",
                            help="add a delayed read-only USB high-speed peripheral preflight entry")
    comparison.add_argument("--pe-nx-wire", type=Path, metavar="MBN",
                            help="Link plus S4G, GPIO3, USB FIFOs and SID 0x40 checks without enabling DMA or RF")
    comparison.add_argument("--pe-nx-wcn", type=Path, metavar="MBN",
                            help="NX729J GPU and inherited WCN clock/pin state only, no radio power-up or join")
    args = parser.parse_args()
    if args.pe_nx_acm:
        args.pe_nx_wire = args.pe_nx_acm
    if args.pe_nx_wire:
        args.pe_nx_link = args.pe_nx_wire
    if args.pe_nx_link:
        args.pe_nx_spmi = args.pe_nx_link
    if args.pe_nx_spmi:
        args.pe_nx_kiwi = args.pe_nx_spmi
    if args.pe_nx_kiwi:
        args.pe_nx_rails = args.pe_nx_kiwi
    if args.pe_nx_rails:
        args.pe_nx_preflight = args.pe_nx_rails
    if args.pe_nx_preflight:
        args.pe_nx_hardware = args.pe_nx_preflight
        args.nx_plain_artwork = True
    if args.pe_nx_hardware:
        args.pe_nx_landscape = args.pe_nx_hardware
        args.nx_fullscreen = True
    if args.nx_plain_artwork:
        args.nx_fullscreen = True
    if args.nx_fullscreen and not args.pe_nx_landscape:
        parser.error("--nx-fullscreen requires --pe-nx-landscape or --pe-nx-hardware")
    if args.pe_nx_landscape:
        args.pe_nx_fence = args.pe_nx_landscape
    if args.pe_nx_fence:
        args.pe_nx_keys = args.pe_nx_fence
    if args.pe_nx_keys:
        args.pe_nx_screen = args.pe_nx_keys
    if args.pe_nx_screen:
        args.pe_nx_touch = args.pe_nx_screen
    if args.pe_nx_touch or args.pe_nx_wcn:
        args.pe_nx_gpu = args.pe_nx_touch or args.pe_nx_wcn
    if args.pe_cpu_tables or args.pe_nx_gpu:
        args.pe_one_ring = True
    if args.pe_one_ring:
        args.pe_metal = True
    if args.pe_metal:
        args.pe_timesync = True
    if args.pe_timesync:
        args.pe_no_camera = True
    if args.pe_no_camera:
        args.pe_panel = True
    if args.pe_single or args.pe_wait or args.pe_panel or args.pe_no_display:
        args.pe_burst = True
    if args.pe_burst:
        args.pe_log = True
    if args.pe_log:
        args.progress = True
    if bool(args.watchdog) != bool(args.kernel_sha256):
        parser.error("--watchdog and --kernel-sha256 must be specified together")
    if (args.irq or args.progress) and not args.watchdog:
        parser.error("comparison modes require --watchdog")
    if args.watchdog:
        args.window = True
    header, arm, dtb = repack["read_image"](args.source, SOURCE)
    prefix = repack["PREFIX"]
    result = bytearray(arm[:prefix])
    builder = menu
    shim = args.shim_only or args.snapshot or args.timing or args.window
    if args.console or args.install or args.trace or shim or args.pe_nx_acm_preflight:
        builder = partial(console_menu, install=args.install, trace=args.trace,
                          shim=shim, snapshot=args.snapshot, timing=args.timing, window=args.window,
                          watchdog=bool(args.watchdog), irq=args.irq, progress=args.progress, pe_log=args.pe_log,
                          burst=args.pe_burst, single=args.pe_single, wait=args.pe_wait, panel=args.pe_panel,
                          no_display=args.pe_no_display, no_camera=args.pe_no_camera, timesync=args.pe_timesync,
                          metal=args.pe_metal, one_ring=args.pe_one_ring, cpu_tables=args.pe_cpu_tables,
                          nx_gpu=bool(args.pe_nx_gpu), nx_touch=bool(args.pe_nx_touch), nx_wcn=bool(args.pe_nx_wcn),
                          nx_screen=bool(args.pe_nx_screen), nx_keys=bool(args.pe_nx_keys),
                          nx_fence=bool(args.pe_nx_fence), nx_landscape=bool(args.pe_nx_landscape),
                          nx_hardware=bool(args.pe_nx_hardware), nx_preflight=bool(args.pe_nx_preflight),
                          nx_rails=bool(args.pe_nx_rails), nx_kiwi=bool(args.pe_nx_kiwi),
                          nx_spmi=bool(args.pe_nx_spmi), nx_link=bool(args.pe_nx_link),
                          nx_wire=bool(args.pe_nx_wire), nx_acm=bool(args.pe_nx_acm),
                          nx_usb_preflight=args.pe_nx_acm_preflight)
    payload = arm[prefix:]
    if args.watchdog:
        kernel = args.watchdog.read_bytes()
        if args.progress:
            require(b"NXRUN ms=" in kernel and b"nx-run\0" in kernel, "missing progress sampler")
        if args.pe_log:
            require(b"SHLOG001" in kernel and b"log-reserve\0" in kernel, "missing log writer or reservation")
        if args.pe_burst:
            require(all(key in kernel for key in (b"NXLOG ms=", b"NXFRAME valid=", b"NXDISP kext=")),
                    "missing early display diagnostics")
        if args.pe_wait:
            require(all(key in kernel for key in (b"NXWAIT step=", b"NXWAIT resume BSD startup", b"after_x2=")),
                    "missing pre-mount wait diagnostics")
        if args.pe_panel:
            require(all(key in kernel for key in (b"NXPANEL AppleDisplay", b"nx-panel\0", b"after_x2=")),
                    "missing AppleDisplay fallback")
        if args.pe_no_camera:
            require(all(key in kernel for key in (b"_sheng_camera_probe\0", b"_qcom_camera_probe\0", b"cam\0")),
                    "missing sheng camera probe or switch")
        if args.pe_timesync:
            require(all(key in kernel for key in (b"_sheng_ethernet_probe\0", b"ShengEthernet:", b"IOTimeSyncClockManager")),
                    "missing Ethernet or TimeSync support")
        if args.pe_metal:
            require(all(key in kernel for key in (b"_sheng_gpu_power_probe\0", b"gpu-power\0", b"gpu-metal\0",
                                                   b"gpu-addon\0", b"NGPUADD2", b"NativeAdrenoMetal.bundle")),
                    "missing Adreno or addon support")
        if args.pe_one_ring:
            require(b"gpu-preempt\0" in kernel and b"gpu-dcvs=1 " not in kernel, "unexpected GPU options")
        if args.pe_cpu_tables:
            require(b"gpu-ttbr\0" in kernel and b"awdl=1" not in kernel, "unexpected GPU or AWDL options")
        if args.pe_nx_touch:
            require(all(k in kernel for k in (b"nx-touch\0", b"NXTOUCH GT9916R ready", b"_nx_touch_begin\0",
                                               b"_nx_touch_mouse_update\0", b"[nx touch] step=", b"NX729J Touch Mouse")),
                    "missing GT9916R, HID pointer or touch log support")
        if args.pe_nx_screen:
            require(all(k in kernel for k in (b"_nx_screen_update\0", b"_nx_screen_attach\0", b"NX729J GT9916R Screen",
                                               b"displayUUID\0", b"kUSBContainerID\0", b"IOMFBUUID\0",
                                               b"DigitizerCollectionDispatch\0")),
                    "missing GT9916R direct touch or display association support")
        if args.pe_nx_keys:
            require(all(k in kernel for k in (b"_nx_keys_sample\0", b"_nx_buttons_begin\0",
                                               b"NX729J Side Keys", b"NXKEYS ready")),
                    "missing NX729J side key support")
        if args.pe_nx_fence:
            require(b"NXFENCE start" in kernel, "missing NX729J GPU wait support")
        if args.pe_nx_landscape:
            require(b"NXLAND mode=" in kernel and b"_nx_legacy_landscape\0" in kernel,
                    "missing NX729J landscape display or touch support")
        if args.pe_nx_kiwi:
            require(all(k in kernel for k in (b"nx-kiwi\0", b"_nx_wifi_amss_status\0", b"_nx_wcn_gcc\0",
                        b"_nx_wifi_amss_stage\0", b"_nx_wifi_storage_read\0", b"_nx_wlan_target_accept\0",
                        b"image/kiwi/amss20.bin", b"NXWCN AMSS err=", b"gcc pcie=%d/%d usb=%d/%d reset=%d off=%d amss=%d")),
                    "missing NX729J Kiwi loader")
        if args.pe_nx_spmi:
            require(all(k in kernel for k in (b"_nx_wcn_spmi\0", b"NXWCN SPMI page=",
                                               b"spmi st=%d ok=%x fail=%x en=%x reg=%x")),
                    "missing NX729J SPMI checks")
        if args.pe_nx_link:
            require(all(k in kernel for k in (b"_nx_usb_handoff\0", b"pages err=%x own=%x type=",
                                               b"usb st=%d off=%x reset=%x pipe=%x ref=%x")),
                    "missing NX729J Link checks")
        if args.pe_nx_acm:
            require(all(k in kernel for k in (b"_nx729j_begin_acm\0", b"nx-acm\0", b"nx729j-acm\0",
                                               b"_nx_acm_status\0", b"acm st=%d sid=%d iso=",
                                               b"_nx729j_scan_usb_smmu\0", b"nx_acm\0", b"NX729JACM")),
                    "missing NX729J USB serial implementation")
        if args.pe_nx_acm_preflight:
            require(all(k in kernel for k in (b"nx-acm-preflight\0", b"_nx729j_usb_readonly_preflight\0",
                                               b"nxObserveUsb")),
                    "missing NX729J USB HS preflight implementation")
        if args.pe_nx_wire:
            require(all(k in kernel for k in (b"_nx_usb_wire\0", b"_sm8550_apps_smmu_lock\0",
                                               b"_sm8550_apps_smmu_unlock\0", b"s4g first=%x second=%x checks=",
                                               b"wire st=%d aux=%x gsts=%x hw=", b"fifo tx=%x/%x/%x rx=%x",
                                               b"sid st=%d cr=%x id=%x/%x/%x pick=")),
                    "missing NX729J Wire checks")
        if args.pe_nx_rails:
            require(all(k in kernel for k in (b"nx-rails\0", b"_nx_wcn_rails\0", b"NXWCN rails st=",
                                               b"rails st=%d err=%d wcn=%x guard=%x pcie=%x tcs0=%d")),
                    "missing NX729J wireless resource checks")
        if args.pe_nx_preflight:
            # Generic sheng treats values >= 2 as a request to start the DSP.
            require(all(k in kernel for k in (b"NXADSP preflight st=", b"_nx_adsp_preflight\0", b"_nx_rsc_sample\0",
                                               b"fw st=%d err=%d dtb_kib=%d dsp_kib=%d lcx=%d lmx=%d")),
                    "missing NX729J read-only preflight kernel")
        if args.pe_nx_hardware:
            require(all(k in kernel for k in (b"NXADSP survey", b"NXWCN uart14", b"NX729J data writes=",
                                               b"_sysctl__kern_rm8\0", b"_nx_bt_uart_pins\0", b"_nx_wcn_pins\0", b"log-audio\0"))
                    and not any(k in kernel for k in (b"adsp=2", b"battery=1", b"bluetooth=1")),
                    "missing NX729J board status or unexpected hardware defaults")
        if args.pe_nx_wcn or args.pe_nx_hardware:
            require(all(k in kernel for k in (b"_sheng_wifi_probe\0", b"_native_wifi_stats\0", b"log-wifi\0",
                                               b"[wifi] st=%d v8="))
                    and not any(k in kernel for k in (b"wifi-aj=1", b"wifi=2", b"wifi=3", b"wifi=4", b"wifi=5")),
                    "missing WCN snapshot or unexpected wireless defaults")
        if args.pe_nx_gpu:
            require(all(k in kernel for k in (b"log-gpu\0", b"log-display\0", b"log-sys\0",
                                               b"_native_adreno_zap_image\0", b"_native_gpu_zap\0"))
                    and not any(k in kernel for k in (b"awdl=1", b"bluetooth=1 ", b"fingerprint=1 ")),
                    "unexpected NX729J GPU kernel options")
        replacement = update_prefix(payload, kernel, args.kernel_sha256, keep_addon=args.pe_metal,
                                    zap=args.pe_nx_gpu.read_bytes() if args.pe_nx_gpu else None,
                                    nx_landscape=bool(args.pe_nx_landscape), nx_fullscreen=args.nx_fullscreen,
                                    nx_plain_artwork=args.nx_plain_artwork, nx_preflight=bool(args.pe_nx_preflight),
                                    nx_kiwi=bool(args.pe_nx_kiwi))
    else:
        replacement = shim_prefix(payload) if shim else None
    result.extend(repack["patch_payload"](payload, menu_builder=builder, replace_prefix=replacement))
    struct.pack_into("<Q", result, 16, len(result))
    transport = gzip.compress(result, mtime=0) + dtb
    image = bytearray(header)
    struct.pack_into("<I", image, 8, len(transport))
    image.extend(transport)
    image.extend(bytes(-len(transport) % 4096 + struct.unpack_from("<I", header, 1580)[0]))
    repack["check"]["inspect"](image)
    with args.output.open("xb") as f:
        f.write(image)
    print(args.output, len(image), hashlib.sha256(image).hexdigest())


if __name__ == "__main__":
    main()
