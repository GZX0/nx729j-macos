#!/usr/bin/env python3
"""Read-only NX729J PE client. Requires pyserial. Never flashes a partition."""
import argparse
import os
import re
import struct
import time
from pathlib import Path

BLOCK = 4096
PREFIX = 33 * BLOCK
SLOT_COUNT = (8192 - 33) // 16
EARLY = (0, 8, 16, 24, 32, 40, 48, 52, 60)
SAMPLE = struct.Struct("<21I5i9I")
REPORT_SIZE = 16 + (len(EARLY) + 3) * SAMPLE.size
TOUCH = struct.Struct("<4I2i5I")
TOUCH_SIZE = 16 + (len(EARLY) + 3) * TOUCH.size
TOUCH_GROUPS = (("nx touch", "step error hid frames bad contacts sent io"),)
GROUPS = (
    ("swap", "valid kicks copies blank flips retires"),
    ("gpu", "hangs restarts failed fence"),
    ("tables", "mode cp cpu live"),
    ("irq", "count last seen"),
    ("bringup", "stage"),
    ("zap", "stage init setup auth secure"),
    ("pages", "wired active inactive free"),
    ("system", "procs"),
    ("gpu", "submissions"),
    ("bo memory", "live_mib peak_mib refused"),
)
STATUS = rb"NXPE 1 Linux ([A-Za-z0-9.+_-]+) userdata=(matched|unavailable) uptime=(\d+) cpus=(\d+)\n"


def decode_slots(report, data, *, touch=False, reference=None):
    """Only fixed numeric samples, tied to the already validated message header."""
    sample, groups = (TOUCH, TOUCH_GROUPS) if touch else (SAMPLE, GROUPS)
    if len(report) != (TOUCH_SIZE if touch else REPORT_SIZE):
        raise ValueError("wrong slot report size")
    boot, = struct.unpack_from("<Q", data, 16)
    first, blocks, count, written, uptime, rounds, errors, before, after, state = struct.unpack_from("<10I", data, 48)
    if ((first, blocks, count) != (33, 16, SLOT_COUNT) or not boot or not 0 < written <= rounds
            or errors or before or after or state not in (2, 5)
            or struct.unpack_from("<QII", report) != (boot, written, uptime)):
        raise ValueError("invalid or mismatched slot header")
    indices = [i for i in range(max(0, written - SLOT_COUNT), written) if i in EARLY or written - i <= 3]
    lines = [f"boot={boot:x} written={written} uptime={uptime}"]
    last = 0
    for i, (seq, row) in enumerate(zip(indices, sample.iter_unpack(report[16:]))):
        number, t, mask = row[:3]
        if number != seq or not last <= t <= uptime or mask >> len(groups):
            raise ValueError("unexpected slot sequence, time or flags")
        if reference is not None and (seq, t) != struct.unpack_from("<II", reference, 16 + i * SAMPLE.size):
            raise ValueError("touch and slot samples differ")
        last = t
        lines.append(f"#slot {seq} t={t}s")
        pos = 3
        for flag, (name, fields) in enumerate(groups):
            names = fields.split()
            values = row[pos:pos + len(names)]
            pos += len(names)
            if mask & (1 << flag):
                pairs = []
                for key, value in zip(names, values):
                    fmt = "#x" if name == "bringup" or key in ("last", "seen") else "d"
                    pairs.append(f"{key}={value:{fmt}}")
                lines.append(f"[{name}] " + " ".join(pairs))
            elif any(values):
                raise ValueError("unexpected data for absent counters")
    if any(report[16 + len(indices) * sample.size:]):
        raise ValueError("unexpected extra slot")
    return ("\n".join(lines) + "\n").encode("ascii")


def decode(data):
    """Decode just the v5 header and msgbuf, without trusting device paths or lengths."""
    if len(data) != PREFIX:
        raise ValueError("short log transfer")
    magic, version, size, boot_id, lba, blocks, offset, count, valid = struct.unpack_from("<8sIIQQ4I", data)
    if (magic, version, size, lba, blocks, offset, count) != (b"SHLOG001", 5, 168, 0x3889ffb, 8192, 1, 32):
        raise ValueError("unexpected log geometry")
    uptime, rounds, errors, gpt_open, gpt_last, state = struct.unpack_from("<6I", data, 64)
    mode, _, head = struct.unpack_from("<IIQ", data, 148)
    area = data[BLOCK:]
    if mode not in (0, 1) or valid > len(area) or (mode and valid != min(len(area), head)):
        raise ValueError("invalid message length or ring")
    if mode and head > len(area):
        pivot = head % len(area)
        area = area[pivot:] + area[:pivot]
    return (f"boot={boot_id:x} uptime={uptime} rounds={rounds} errors={errors} "
            f"state={state} gpt={gpt_open:x}/{gpt_last:x}"), area[:valid]


def ask(link, command):
    link.write(command + b"\n")
    result = link.read_until(b"\n", 200)
    if not result.endswith(b"\n"):
        raise OSError("PE response incomplete")
    return result


def status(link):
    line = ask(link, b"status")
    match = re.fullmatch(STATUS, line)
    if not match:
        raise ValueError("unexpected PE response")
    print(line.decode().strip(), flush=True)
    return int(match[3]), match[2] == b"matched"


def read_prefix(link):
    result = ask(link, b"window")
    if result not in (b"NXPE window zero\n", b"NXPE window nonzero\n",
                      b"NXPE window shlog\n", b"NXPE window unreadable\n"):
        raise ValueError("unexpected window response")
    print(result.decode().strip(), flush=True)
    if result != b"NXPE window shlog\n":
        return
    return read_frame(link, b"messages", PREFIX)


def read_frame(link, command, size):
    # The gadget sends the body immediately after the line. One pending read
    # avoids a byte-at-a-time header loop while the Windows queue fills.
    header = b"NXPE " + command + b" %d\n" % size
    total = len(header) + size
    for attempt in range(3):
        link.write(command + b"\n")
        frame = link.read(total)
        if not frame.startswith(header):
            if command == b"touch":
                raise ValueError("touch capture requires the touch-enabled PE, log-sys=1 and valid slots")
            if command == b"slots":
                raise ValueError("slot capture requires the updated PE, log-sys=1 and valid slots")
            raise ValueError("PE refused the log header or framing was lost")
        if len(frame) == total:
            break
        if attempt == 2:
            raise ValueError("short log transfer after three attempts")
        # Never splice partial frames. Resynchronize on a valid status line.
        link.reset_input_buffer()
        if not status(link)[1]:
            raise ValueError("userdata unavailable during retry")
    return frame[len(header):]


def collect(link, out, verify=False, slots=None, touch=None):
    paths = [p.resolve() for p in (out, slots, touch) if p]
    if len(paths) != len(set(paths)) or any(p.exists() for p in paths):
        raise FileExistsError("use separate new output files")
    data = read_prefix(link)
    if data is None:
        if verify or slots or touch:
            raise ValueError("no PE log to verify")
        return
    summary, msg = decode(data)
    report = None
    if slots:
        report = read_frame(link, b"slots", REPORT_SIZE)
        text = decode_slots(report, data)
    if touch:
        touch_report = read_frame(link, b"touch", TOUCH_SIZE)
        touch_text = decode_slots(touch_report, data, touch=True, reference=report)
    if verify:
        if (read_prefix(link) != data or (slots and read_frame(link, b"slots", REPORT_SIZE) != report)
                or (touch and read_frame(link, b"touch", TOUCH_SIZE) != touch_report)):
            raise ValueError("PE log changed or second read failed")
        print("PE verified two identical full reads")
    print(summary, "message bytes", len(msg))
    if out:
        with out.open("xb") as f:
            f.write(msg)
    if slots:
        with slots.open("xb") as f:
            f.write(text)
        print("PE slot samples", text.count(b"#slot "))
    if touch:
        with touch.open("xb") as f:
            f.write(touch_text)
        print("PE touch rows", touch_text.count(b"[nx touch]"))


def main():
    import serial
    from serial.tools.list_ports import comports

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--wait", type=int, default=30, help="seconds for USB discovery")
    parser.add_argument("--observe", type=int, default=0, help="seconds to poll Linux uptime")
    parser.add_argument("--out", type=Path, help="new private msgbuf file, outside the repository")
    parser.add_argument("--slots", type=Path, help="new file for fixed counter samples, requires updated PE and log-sys=1 log-gpu=1 log-display=1")
    parser.add_argument("--touch", type=Path, help="new file for touch counters only, requires touch-enabled PE and log-sys=1")
    parser.add_argument("--verify", action="store_true", help="require two identical reads of the header, message buffer and any requested slot samples")
    parser.add_argument("--fastboot", action="store_true", help="request bootloader reboot after checks")
    parser.add_argument("--fastboot-only", action="store_true", help="check identity and reboot without reading the log")
    args = parser.parse_args()
    if args.fastboot_only and (args.out or args.slots or args.touch or args.observe or args.fastboot or args.verify):
        parser.error("--fastboot-only cannot be combined with capture or observation")
    until = time.monotonic() + args.wait
    while True:
        ports = [p for p in comports() if (p.vid, p.pid) == (0x1d6b, 0x0104)
                 and p.serial_number in (None, "", "NX729JPE")]
        if len(ports) > 1:
            raise SystemExit("ambiguous USB devices")
        if ports:
            break
        if time.monotonic() >= until:
            raise SystemExit("NX729J Linux PE serial port not found")
        time.sleep(1)
    with serial.Serial(ports[0].device, 115200, timeout=8, write_timeout=3) as link:
        if os.name == "nt":
            # USB CDC can deliver the whole message area before Python resumes.
            link.set_buffer_size(rx_size=256 * 1024)
        time.sleep(0.4)
        link.reset_input_buffer()
        last, matched = status(link)
        until = time.monotonic() + args.observe
        while (remaining := until - time.monotonic()) > 0:
            time.sleep(min(5, remaining))
            now, matched = status(link)
            if now < last:
                raise SystemExit("Linux uptime decreased")
            last = now
        if (args.verify or args.slots or args.touch) and not matched:
            raise ValueError("userdata unavailable for verification")
        if matched and not args.fastboot_only:
            collect(link, args.out, args.verify, args.slots, args.touch)
        if args.fastboot or args.fastboot_only:
            if ask(link, b"fastboot") != b"NXPE reboot\n":
                raise SystemExit("no reboot acknowledgement")
            print("PE acknowledged reboot, verify fastboot separately")


if __name__ == "__main__":
    main()
