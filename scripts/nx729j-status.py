#!/usr/bin/env python3
"""Decode five lines from sysctl kern.rm8 offline. No hardware or network access."""
from pathlib import Path
import re
import sys


# BootDiagExport.c nx_board_status, AdspProbe.cpp survey and WifiProbe.cpp
# nxWcnThread. Limit the read before decoding, including the sysctl prefix.
LIMIT = 512
DEC = r"(0|[1-9][0-9]{0,19})"
INT = r"(0|-?[1-9][0-9]{0,9})"
HEX = r"([0-9a-fA-F]{1,8})"
ROWS = (
    rf"(?:kern\.rm8: )?NX729J data writes={DEC} errors={DEC} read_errors={DEC}",
    rf"adsp st={INT} err={INT} slave={INT} items={HEX} aoss={HEX} rsc={HEX}(?: tcs=(-1|[0-7]))?",
    rf"wcn st={INT} gdsc={HEX} off={HEX}",
    "bt76-79 " + " ".join([HEX] * 4),
    "wcn80-83 " + " ".join([HEX] * 4) + " {1,2}pcie94-96 " + " ".join([HEX] * 3),
)
ADSP = ("not sampled", "mapping", "survey", "firmware", "SMP2P", "doorbells",
        "load state", "rails", "DTB", "load", "start", "ready", "GLINK", "channel")
WCN = {-7: "thread failed", -1: "mapping failed", 0: "not sampled", 1: "mapped", 2: "snapshot"}

# https://github.com/gregkh/linux/blob/v6.18.66/drivers/pinctrl/qcom/pinctrl-sm8550.c#L1574-L1594
# https://github.com/gregkh/linux/blob/v6.18.66/arch/arm64/boot/dts/qcom/sm8550.dtsi#L4903-L4917
# https://github.com/KFCheems/nx729j-mainline-linux/blob/fcd37871e01c5fca37d1fb2859a54469647ed132/kernel/dts/sm8550-nubia-nx729j.dts#L350-L364
# SW_CTRL labels follow the NX729J A17 bt-qca-converged properties, as in
# NxWcnSnapshot.h. Names describe the board wiring, not live peripheral state.
PINS = ((76, "CTS", "UART14"), (77, "RTS", "UART14"), (78, "TX", "UART14"), (79, "RX", "UART14"),
        (80, "WLAN_EN", "QUP2_SE5"), (81, "BT_EN", "QUP2_SE5"),
        (82, "BT_SW", "QUP2_SE5"), (83, "WLAN_SW", "QUP2_SE5"),
        (94, "PERST#", "phase_flag"), (95, "CLKREQ#", "pcie0_clk_req_n"), (96, "WAKE#", "phase_flag"))


def pin(number, role, alternate, word):
    if word & ~0x303ff:
        raise ValueError("invalid pin bits")
    mux = (word >> 2) & 15
    function = {0: "GPIO", 1: alternate}.get(mux, "other")
    return (f"{number} {role} mux={mux}/{function} pull={word & 3} drive={2 + 2 * ((word >> 6) & 7)}mA "
            f"oe={word >> 9 & 1} in={word >> 16 & 1} out={word >> 17 & 1}")


def decode(data):
    if len(data) > LIMIT:
        raise ValueError("oversize report")
    lines = data.decode("ascii").replace("\r\n", "\n").removesuffix("\n").split("\n")
    if len(lines) != len(ROWS):
        raise ValueError("expected five lines")
    values = []
    for pattern, line in zip(ROWS, lines):
        match = re.fullmatch(pattern, line)
        if not match:
            raise ValueError("invalid report")
        values.extend(match.groups())
    writes, errors, reads = map(int, values[:3])
    stage, err, slave = map(int, values[3:6])
    items, aoss, rsc = (int(x, 16) for x in values[6:9])
    tcs = int(values[9] or "-1")
    w = int(values[10])
    gdsc, off, *pins = (int(x, 16) for x in values[11:])
    if (max(writes, errors, reads) >= 1 << 64 or off > 0x3ff or
            any(not -(1 << 31) <= n < 1 << 31 for n in (stage, err, slave, w))):
        raise ValueError("out of range")
    if w != 2 and (gdsc or off or any(pins)):
        raise ValueError("unexpected WCN samples")

    phase = ADSP[abs(stage)] if abs(stage) < len(ADSP) else "unknown"
    report = [f"Data writes={writes} errors={errors} UFS read_errors={reads}",
              f"ADSP st={stage} {phase}{' failed' if stage < 0 else ''} err={err}"]
    if abs(stage) >= 2:
        found = [str(item) for i, item in enumerate((443, 429, 478, 479, 480)) if items & (1 << i)]
        report.append(f"SMEM adsp={items >> 8 & 1} global={items >> 9 & 1} items={','.join(found) or '-'} "
                      f"slave={slave if slave != -1 else 'unknown'} aoss={aoss:x} rsc={rsc:x}")
    if tcs >= 0:
        if abs(stage) < 2 or ((rsc >> 16) & 255) != 3:
            raise ValueError("unexpected TCS sample")
        report.append(f"TCS1 idle={tcs & 1} enabled={tcs >> 1 & 1} pending={tcs >> 2 & 1}")
    report.append(f"WCN st={w} {WCN.get(w, 'unknown')}")
    if w == 2:
        report.append(f"PCIe0 GDSC_PWR_ON={gdsc >> 31} clock_off_mask=0x{off:x}")
        report.extend(pin(*desc, word) for desc, word in zip(PINS, pins))
    report.append("Snapshot only. Battery level, Bluetooth operation and Wi-Fi connectivity are unverified.")
    return "\n".join(report)


def main(args):
    if args in (["-h"], ["--help"]):
        print(__doc__ + "\nUsage: python nx729j-status.py [FILE|-]  (default stdin)")
        return 0
    try:
        if not args or args == ["-"]:
            raw = sys.stdin.buffer.read(LIMIT + 1)
        else:
            if len(args) != 1 or args[0].startswith(("-", "//", "\\")) or "://" in args[0]:
                raise ValueError("expected local file")
            path = Path(args[0])
            if not path.is_file():
                raise ValueError("expected regular file")
            with path.open("rb") as stream:
                raw = stream.read(LIMIT + 1)
        print(decode(raw))
        return 0
    except (OSError, ValueError):
        # Do not expose a path, incomplete capture or unrelated terminal text.
        print("Expected only the five lines from sysctl kern.rm8 on stdin or in one local file.", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
