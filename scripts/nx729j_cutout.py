"""Remove the MacBook camera cutout from the pinned NX729J Apple device tree."""
import hashlib
import struct


_ENTRY = 1067552
_FIRST = 17834
_SIZE = 19024
_START = 1060864 + (_FIRST - 2) * 2048
_CUTOUT = b"partially-occluded-display"
_TREE_SHA256 = "45147cfd021745a2fc1ac8dd868c888d782da469c240bab19d57f49b4ae0cbbf"
_RESULT_SHA256 = "df4e54be046a745c1be3a02cb22c8f9accaf780edc907a17a9e88979b6f2b723"
_PLAIN_SHA256 = "fdbfda22981459c191ac2a92cc625569c2528dd7c57d9df96bd18c71b46543b8"


def _require(ok, reason):
    if not ok:
        raise ValueError("NX729J ADT: " + reason)


def _without_cutout(tree, *, plain_artwork=False):
    """Walk the packed Apple nodes as DarwinBoot does, consuming the entire file."""
    target = None

    def visit(node, depth):
        nonlocal target
        _require(depth <= 64 and node + 8 <= len(tree), "bad node")
        count, children = struct.unpack_from("<II", tree, node)
        at = node + 8
        _require(0 < count <= (len(tree) - at) // 36, "bad property count")
        props = {}
        for _ in range(count):
            _require(at + 36 <= len(tree), "short property header")
            key, size = struct.unpack_from("<32sI", tree, at)
            key = key.rstrip(b"\0")
            _require(0 < len(key) < 32 and b"\0" not in key and key not in props, "bad property name")
            end = at + 36 + size
            padded = (end + 3) & ~3
            _require(padded <= len(tree) and not any(tree[end:padded]), "bad property extent")
            props[key] = (at, tree[at+36:end])
            at = padded
        name = props.get(b"name", (None, b""))[1]
        _require(len(name) > 1 and name.endswith(b"\0") and b"\0" not in name[:-1], "bad node name")
        if depth == 0:
            _require(name == b"device-tree\0", "wrong root")
        if depth == 1 and name == b"product\0":
            _require(target is None, "duplicate product")
            for key in (_CUTOUT, b"has-round-cornered-mac-display", b"oled-display"):
                _require(key in props and props[key][1] == struct.pack("<I", 1), "unexpected display flags")
            if plain_artwork:
                subtype = props.get(b"artwork-device-subtype")
                _require(subtype is not None and subtype[1] == struct.pack("<I", 1986),
                         "unexpected artwork subtype")
            target = node, count, props[_CUTOUT][0], subtype[0] if plain_artwork else None
        else:
            _require(_CUTOUT not in props, "cutout outside /product")
        _require(children <= (len(tree) - at) // 8, "bad child count")
        for _ in range(children):
            at = visit(at, depth + 1)
        return at

    _require(visit(0, 0) == len(tree) and target is not None, "missing product or trailing data")
    node, count, at, subtype_at = target
    result = bytearray(tree)
    if subtype_at is not None:
        # Change only display artwork selection. Keep the machine model,
        # OLED flag, rounded corners and touch/display IDs intact.
        struct.pack_into("<I", result, subtype_at + 36, 0)
    del result[at:at+40]
    struct.pack_into("<I", result, node, count - 1)
    return result


def remove_nx_cutout(fat: bytearray, *, plain_artwork=False) -> None:
    """Edit only kernel.macho.adt and its size in the expanded 256 MiB FAT32 image."""
    _require(len(fat) == 256 << 20 and not memoryview(fat).readonly
             and struct.unpack_from("<HBHB", fat, 11) == (512, 4, 32, 2)
             and struct.unpack_from("<II", fat, 32) == (524288, 1020)
             and struct.unpack_from("<I", fat, 44)[0] == 2, "unexpected FAT32 geometry")
    for entry, name, first, size in ((1060896, b"EFI        \x10", 3, 0),
                                     (1063008, b"UNIXNU     \x10", 4, 0),
                                     (1065056, b"PAYLOADS   \x10", 5, 0),
                                     (_ENTRY, b"KERNEL~1ADT\x20", _FIRST, _SIZE)):
        _require(fat[entry:entry+12] == name and struct.unpack_from("<H4xHI", fat, entry+20) == (0, first, size),
                 "unexpected directory entry")
    # Includes both long-name records and the short entry for kernel.macho.adt.
    _require(hashlib.sha256(fat[_ENTRY-64:_ENTRY+32]).hexdigest() ==
             "d6821913e294b1ff07d2a88afb03039726032f95fa08a42bdfed59c900682859", "wrong ADT filename or metadata")
    table = fat[16384:538624]
    _require(table == fat[538624:1060864], "FAT copies differ")
    _require(struct.unpack_from("<4I", table, 8) == (0x0fffffff,) * 4
             and struct.unpack_from("<10I", table, _FIRST*4) == (*range(_FIRST+1, _FIRST+10), 0x0fffffff),
             "unexpected directory or ADT chain")
    for cluster, (link,) in enumerate(struct.iter_unpack("<I", table)):
        if _FIRST <= (link & 0x0fffffff) < _FIRST+10:
            _require(_FIRST <= cluster < _FIRST+9, "cross-linked ADT chain")
    _require(not any(fat[_START+_SIZE:_START+10*2048]), "nonzero ADT cluster padding")
    tree = fat[_START:_START+_SIZE]
    _require(hashlib.sha256(tree).hexdigest() == _TREE_SHA256, "unexpected source SHA256")
    result = _without_cutout(tree, plain_artwork=plain_artwork)
    expected = _PLAIN_SHA256 if plain_artwork else _RESULT_SHA256
    _require(len(result) == _SIZE-40 and hashlib.sha256(result).hexdigest() == expected,
             "unexpected result SHA256")
    # Both versions use the same ten clusters. Commit only after every check.
    fat[_START:_START+_SIZE] = result.ljust(_SIZE, b"\0")
    struct.pack_into("<I", fat, _ENTRY+28, len(result))
