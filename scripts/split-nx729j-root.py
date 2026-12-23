#!/usr/bin/env python3
"""Split an already verified NX729J root into standard Android sparse transports."""
import argparse
import hashlib
import json
from pathlib import Path
import struct

BLOCK = 4096
RAW, SKIP = 0xCAC1, 0xCAC3
LIMIT = 256 << 20
ROOT_BYTES = 17603493888


def emit(source, folder):
    size = source.stat().st_size
    if size != ROOT_BYTES:
        raise ValueError("expected a 26C5035r root image")
    folder.mkdir(exist_ok=False)
    with source.open("rb") as image:
        for start in range(0, size, LIMIT):
            take = min(LIMIT, size - start)
            tail = size - start - take
            with (folder / f"part-{start // LIMIT:03}.img").open("xb") as part:
                part.write(struct.pack("<I4H4I", 0xED26FF3A, 1, 0, 28, 12, BLOCK,
                                       size // BLOCK, 1 + bool(start) + bool(tail), 0))
                if start:
                    part.write(struct.pack("<HHII", SKIP, 0, start // BLOCK, 12))
                part.write(struct.pack("<HHII", RAW, 0, take // BLOCK, take + 12))
                for off in range(0, take, 8 << 20):
                    part.write(image.read(min(take - off, 8 << 20)))
                if tail:
                    part.write(struct.pack("<HHII", SKIP, 0, tail // BLOCK, 12))


def verify(source, folder):
    cursor, parts = 0, []
    whole = hashlib.sha256()
    with source.open("rb") as original:
        for path in sorted(folder.glob("part-*.img")):
            checksum = hashlib.sha256()
            with path.open("rb") as part:
                def read(n):
                    data = part.read(n)
                    if len(data) != n:
                        raise ValueError("short sparse read")
                    checksum.update(data)
                    return data

                header = struct.unpack("<I4H4I", read(28))
                if header[:7] != (0xED26FF3A, 1, 0, 28, 12, BLOCK, ROOT_BYTES // BLOCK):
                    raise ValueError("wrong sparse geometry")
                pos = written = 0
                for _ in range(header[7]):
                    kind, reserved, blocks, length = struct.unpack("<HHII", read(12))
                    count = blocks * BLOCK
                    if reserved or not count:
                        raise ValueError("bad chunk")
                    if kind == RAW and not written and pos == cursor and length == count + 12 and count <= LIMIT:
                        for off in range(0, count, 8 << 20):
                            data = read(min(count - off, 8 << 20))
                            if data != original.read(len(data)):
                                raise ValueError("raw extent differs from source")
                            whole.update(data)
                        written = count
                        cursor += count
                    elif kind != SKIP or length != 12:
                        raise ValueError("unexpected, duplicate or out-of-order extent")
                    pos += count
                if not written or pos != ROOT_BYTES or part.read(1):
                    raise ValueError("sparse transport does not map the expected image")
            parts.append(dict(file=path.name, sha256=checksum.hexdigest()))
        if cursor != ROOT_BYTES or original.read(1):
            raise ValueError("incomplete mapped image")
    report = dict(image_bytes=cursor, sha256=whole.hexdigest(), parts=parts)
    (folder / "verified.json").write_text(json.dumps(report, indent=2))
    print(len(parts), "parts verified byte-for-byte", cursor, whole.hexdigest())


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image", type=Path)
    parser.add_argument("directory", type=Path)
    args = parser.parse_args()
    emit(args.image, args.directory)
    verify(args.image, args.directory)
