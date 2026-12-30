#!/usr/bin/env python3
"""Decode current or legacy sysctl kern.rm8 reports offline. No device or network access."""
from pathlib import Path
import re
import sys


# BootDiagExport.c nx_board_status, AdspProbe.cpp survey and WifiProbe.cpp
# nxWcnThread. Limit the read before decoding, including the sysctl prefix.
LIMIT = 1536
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
WCN = {-7: "thread failed", -1: "mapping failed", 0: "not sampled", 1: "mapped", 2: "snapshot",
       17: "PCIe configuration read"}
FIRMWARE = rf"fw st={INT} err={INT} dtb_kib={INT} dsp_kib={INT} lcx={INT} lmx={INT}"
CHECKS = {0: "not sampled", 1: "running", 2: "checked", -1: "DTB", -2: "DSP",
          -3: "cmd-db copy", -4: "LCX", -5: "LMX"}
RAILS = rf"rails st={INT} err={INT} wcn={HEX} guard={HEX} pcie={HEX} tcs0=(-1|[0-7])"
GCC = rf"gcc pcie={INT}/{INT} usb={INT}/{INT} reset={INT} off={INT}"
USB_CLOCKS = ("master", "cfg_noc", "aggre", "mock_utmi", "sleep")
POWER = ("unknown", "down", "up", "conflicting")
RESOURCES = (("smpg5", "ldob15", "smpg2", "smpe4", "smpg4", "smpg6"),
             ("ldoe1", "ldoe3", "ldog1", "ldog3", "ldod1", "ldob17"), ("cx.lvl", "mx.lvl", "SN7"))


def gcc(line, wcn_stage):
    match = re.fullmatch(GCC, line)
    if not match:
        raise ValueError("invalid GCC report")
    *domains, reset, off = map(int, match.groups())
    if domains == [-1] * 4 and reset == off == -1:
        return "GCC completion bits and USB clocks not sampled"
    # CFG_GDSCR bits 16:15. Neither flag or both flags are inconclusive.
    if (wcn_stage != 2 or any(not 0 <= d < len(POWER) for d in domains)
            or reset not in (0, 1) or not 0 <= off < 1 << len(USB_CLOCKS)):
        raise ValueError("invalid GCC fields")
    labels = ("PCIe0", "PCIe0_PHY", "USB30", "USB3_PHY")
    power = " ".join(f"{name}={POWER[d]}" for name, d in zip(labels, domains))
    stopped = ", ".join(name for bit, name in enumerate(USB_CLOCKS) if off & (1 << bit))
    return (f"CFG_GDSCR {power}\n"
            f"USB30 reset={reset} clock_off_mask=0x{off:x} stopped={stopped or 'none'}\n"
            "Clock and power flags alone cannot confirm a PCIe link or USB enumeration.")


def rails(line):
    match = re.fullmatch(RAILS, line)
    if not match:
        raise ValueError("invalid rail report")
    st, err, wcn, guard, pcie, tcs = match.groups()
    stage, error, tcs = int(st), int(err), int(tcs)
    masks = tuple(int(x, 16) for x in (wcn, guard, pcie))
    states = {0: "not sampled", 1: "running", 2: "checked", -1: "map or allocation failed",
              -2: "resource check failed", -3: "RSC or TCS0 unavailable"}
    if (stage not in states or not -(1 << 31) <= error <= 0 or (stage < 0) != (error != 0) or
            any(bits >> len(names) for bits, names in zip(masks, RESOURCES))):
        raise ValueError("invalid rail fields")
    if stage in (0, 1):
        if any(masks) or tcs != -1:
            raise ValueError("unfinished rail results")
        return "Wireless resources " + states[stage]
    if stage == 2 and (tcs != 1 or masks != (63, 63, 7)):
        raise ValueError("incomplete rail check")
    result = [f"Wireless resources {states[stage]} err={error}"]
    if stage != -1:
        missing = [name for mask, names in zip(masks, RESOURCES)
                   for i, name in enumerate(names) if not mask & (1 << i)]
        result.append("Unconfirmed resources: " + (", ".join(missing) if missing else "none"))
    if tcs >= 0:
        result.append(f"TCS0 idle={tcs & 1} enabled={tcs >> 1 & 1} pending={tcs >> 2 & 1}")
    result.append("Resource names and controller state only. No voltage, ownership or link measurement.")
    return "\n".join(result)


def firmware(line):
    match = re.fullmatch(FIRMWARE, line)
    if not match:
        raise ValueError("invalid firmware row")
    state, err, dtb, dsp, lcx, lmx = map(int, match.groups())
    spans = dtb, dsp
    rails = lcx, lmx
    if (state not in CHECKS or not -(1 << 31) <= err < 1 << 31 or bool(err) != (state < 0) or
            any(n != -1 and not 0 < n <= bound for n, bound in zip(spans + rails, (512, 66048, 15, 15)))):
        raise ValueError("invalid firmware fields")
    # Results are published together. On failure, the worker still attempts
    # the later checks but only reports the first failure code.
    unavailable = [v == -1 for v in spans + rails]
    if state in (0, 1):
        if not all(unavailable):
            raise ValueError("unpublished firmware fields")
        return "Firmware " + CHECKS[state]
    if ((state == 2 and any(unavailable)) or
            (state == -1 and dtb != -1) or (state == -2 and (dtb == -1 or dsp != -1)) or
            (state <= -3 and -1 in spans) or (state == -3 and rails != (-1, -1)) or
            (state == -4 and lcx != -1) or (state == -5 and lmx != -1)):
        raise ValueError("inconsistent firmware results")
    result = CHECKS[state] if state == 2 else f"first failure={CHECKS[state]} err={err}"
    return (f"Firmware {result} DTB={dtb}KiB DSP={dsp}KiB LCX={lcx} LMX={lmx}\n"
            "The preflight checks layout and ARC indices only.")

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


# NxWcnSpmi.h changed three candidate PPIDs when adding the pages row.
LEGACY_PAGES = ("6a7", "14e", "69e", "4a4", "6a4", "6aa", "440", "442", "0ba")
PAGES = ("6a7", "1cf", "69e", "4a4", "6a4", "6aa", "4c1", "4c3", "0ba")
PAGE_ERRORS = ("", "missing APID", "ambiguous APID", "observer timeout",
               "observer channel error", "wrong peripheral type", "changed sample")


def s4g_details(line, page_error, kind):
    match = re.fullmatch(rf"s4g first={HEX} second={HEX} checks=([0-2]) err=([03456]) last={HEX}", line)
    if not match:
        raise ValueError("invalid S4G report")
    first, second, last = (int(match[i], 16) for i in (1, 2, 5))
    checks, error = int(match[3]), int(match[4])
    # A later matching pair cannot replace the original Changed result.
    # Timeout and channel errors retain the type from the first complete pair.
    if (first == second or page_error != (error or 6)
            or (not checks and error) or ((error or not checks) and last)
            or (error in (3, 4) and not kind)):
        raise ValueError("inconsistent S4G report")
    fields = (("status", 0xff000000), ("enable", 0xff0000), ("selector", 0xffff))
    changed = ",".join(name for name, mask in fields if (first ^ second) & mask)
    if changed == "status" and not (first ^ second) & 0x80000000:
        changed += "\nS4G status bit 7 unchanged"
    if (kind == 0x1c11 and page_error == 6 and checks and not error and last in (first, second)
            and {first, second} == {0x87800518, 0x8f800518}):
        changed += "\nS4G status bit 3 changed, enable=0x80 selector=1304 unchanged (UFS shared)"
        # BOOT.MXF.2.5.1 c60ac2f1 PmicLib pm_smps_driver.c and
        # pm_pwr_alg.c. Do not infer VSET_VALID (0x42/43) from 0x40/41.
        changed += ("\nFTS525 STATUS[7] ready in both samples, STATUS[5] clear. "
                    "Request=1304 mV (A17 initial setting), effective VSET unknown.")
    if not checks:
        result = "no recheck"
    elif error:
        result = PAGE_ERRORS[error]
    else:
        result = f"matching pair last=0x{last:08x}"
    return (f"S4G first=0x{first:08x} second=0x{second:08x} changed={changed}\n"
            f"S4G checks={checks} err={error} {result}. Page remains unavailable. No voltage measurement.")


def page_details(line, stage, ok, fail, recheck=None):
    match = re.fullmatch(rf"pages err={HEX} own={HEX} type=" + "/".join([HEX] * len(PAGES)), line)
    if not match or stage == 1:
        raise ValueError("invalid SPMI pages report")
    errors, owned, *types = (int(v, 16) for v in match.groups())
    seen = ok | fail
    if errors >> (3 * len(PAGES)) or owned & ~seen:
        raise ValueError("invalid SPMI page masks")
    details = []
    for i, kind in enumerate(types):
        bit = 1 << i
        code = errors >> (3 * i) & 7
        if i == 8:
            valid = 0x1010 <= kind <= 0x1013
        elif i in (1, 6, 7):
            valid = kind >> 8 in (4, 0x21)
        else:
            valid = kind >> 8 in (3, 0x1c, 0x22)
        # Timeout ends sampling immediately. Access failures can occur
        # either before or after the first complete TYPE:SUBTYPE read.
        if (code >= len(PAGE_ERRORS) or kind > 0xffff or bool(code) != bool(fail & bit)
                or (code == 3) != (stage == -3 and i == seen.bit_length() - 1)
                or ((not seen & bit or code in (1, 2)) and (kind or owned & bit))
                or ((ok & bit or code == 6) and not valid)
                or (code == 5 and valid) or (code in (3, 4) and kind and not valid)):
            raise ValueError("inconsistent SPMI page")
        reason = f" ({PAGE_ERRORS[code]})" if code else ""
        details.append(f"{reason} type=0x{kind:04x} EE0_APID={owned >> i & 1}")
        if PAGES[i] == "6a4" and recheck is not None:
            details[-1] += "\n" + s4g_details(recheck, code, kind)
    return details


def spmi(line, wcn_stage, pages=None, recheck=None):
    form = (rf"spmi st={INT} ok={HEX} fail={HEX} en={HEX} reg={HEX} sel="
            + "/".join([HEX] * 8) + rf" clk={HEX}/{HEX}")
    match = re.fullmatch(form, line)
    if not match or wcn_stage != 2:
        raise ValueError("invalid SPMI report")
    stage = int(match[1])
    ok, fail, en, reg, *values = (int(v, 16) for v in match.groups()[1:])
    states = {1: "running", 2: "complete", -1: "map failure", -2: "unsupported arbiter",
              -3: "observer timeout", -4: "partial"}
    seen = ok | fail
    if (stage not in states or seen > 0x1ff or ok & fail or (en | reg) & ~(ok & 0xff)
            or (stage in (1, -1, -2) and seen)
            or (stage == 2 and ok != 0x1ff)
            or (stage == -4 and (seen != 0x1ff or not fail))
            or (stage == -3 and (not fail or seen & (seen + 1) or not fail & ((seen + 1) >> 1)))
            or any(v > 0xffff or (v and not ok & (1 << i)) for i, v in enumerate(values[:8]))
            or values[8] > 0xffffff or values[9] > 0xffff
            or (not ok & 0x100 and any(values[8:]))):
        raise ValueError("inconsistent SPMI fields")
    lines = [f"SPMI {states[stage]} (candidate pages only, AP votes unknown)"]
    ids = LEGACY_PAGES if pages is None else PAGES
    details = [""] * len(ids) if pages is None else page_details(pages, stage, ok, fail, recheck)
    for i, (page, detail) in enumerate(zip(ids, details)):
        if ok & (1 << i):
            if i == 8:
                control, mux = values[8:]
                lines.append(f"GPIO3 config=0x{control:06x} mux=0x{mux:04x} (clock unconfirmed){detail}")
                # PMK8550 LV/MV GPIO3, A17 alt_sleep_clk. Never infer
                # oscillation or AP ownership from a static route.
                route = control & 0x800703 == 0x800001 and mux & 0x8f07 == 0x0205
                label = ("matches" if pages is not None else "untyped") if route else "mismatch"
                lines.append(f"GPIO3 sleep clock route={label} enable={control >> 23 & 1} "
                             f"direction={control & 3} vin={control >> 8 & 7} source={mux >> 8 & 15} "
                             f"invert={mux >> 15 & 1} pull={mux & 7}")
            else:
                lines.append(f"page={page} en7={en >> i & 1} status7={reg >> i & 1} selector={values[i]}{detail}")
        elif fail & (1 << i):
            lines.append(f"page={page} unavailable{detail}")
    return "\n".join(lines), bool(ok & 0x100)


def sid(line, inspected):
    form = (rf"sid st={INT} cr={HEX} id={HEX}/{HEX}/{HEX} "
            rf"pick={DEC}/{DEC}/{DEC} match={HEX}/{HEX}")
    match = re.fullmatch(form, line)
    if not match:
        raise ValueError("invalid SID report")
    stage = int(match[1])
    cr, id0, id1, id2, smr, s2cr = (int(match[i], 16) for i in (2, 3, 4, 5, 9, 10))
    slot, bank, asid = (int(match[i]) for i in (6, 7, 8))
    states = {0: "not sampled", 2: "candidate found", -1: "lock or mapping failure", -2: "read error",
              -3: "unsupported geometry", -4: "already matched", -5: "no slot", -6: "no bank", -7: "no ASID"}
    if stage not in states or bool(stage) != inspected:
        raise ValueError("invalid SID state")
    # Mirror NxUsbSelect.h. A matching SMR owns the SID even for a
    # bypass or fault route. No table or DMA addresses are exported.
    slots, banks, s2 = id0 & 255, id1 & 255, id1 >> 16 & 255
    pages = 1 << ((id1 >> 28 & 7) + 1)
    measured = (cr, id0, id1, id2) == (0x2c0406, 0x4c017e69, 0x60000046, 0x5111)
    # Original Wire rejected this implementation before reading SMRs.
    # Later images can scan it without using translation operations.
    geometry = ((cr & 0x409) == 0x400 and (id0 & 0x4c000100) == 0x48000000 and not id1 >> 31
                and id2 & 0x1000 and (id2 & 15) < 6 and (id2 >> 4 & 15) < 6
                and 0 < slots <= 128 and 3 <= banks <= 128 and s2 <= banks and pages + banks <= 0xd0)
    if ((stage in (0, -1) and any((cr, id0, id1, id2))) or (stage == -3 and geometry)
            or (stage in (2, -4, -5, -6, -7) and not (geometry or measured))):
        raise ValueError("inconsistent SMMU geometry")
    text = f"USB SID 0x40 {states[stage]}"
    if measured:
        if stage == -3:
            text = "USB SID 0x40 not scanned (original Wire capability check)"
        text += " ATOSNS=1, no hardware translation query. Stage 1 present, 105 slots, 70 banks."
    if stage == 2:
        if (slot >= slots or not max(1, s2) <= bank < banks - 1 or not 1 <= asid <= 255
                or smr or s2cr not in (0, 0x20000)):
            raise ValueError("invalid SID candidate")
        text += f" slot={slot} bank={bank} ASID={asid}. No reservation or DMA grant."
    elif stage == -4:
        cb = s2cr & 255
        translated = not (s2cr & 0x30000) and cb < banks
        if (slot >= slots or asid or not smr & 0x80000000 or (smr ^ 0x40) & 0x7fff & ~(smr >> 16)
                or bank != (cb if translated else 0)):
            raise ValueError("invalid SID match")
        text += f" slot={slot} SMR=0x{smr:08x} S2CR=0x{s2cr:08x}"
        if translated:
            text += f" bank={bank}"
    elif any((slot, bank, asid, smr, s2cr)):
        raise ValueError("unexpected SID selection")
    return text


def fifo_check(status, hw, cap, gsts, hw1, hw6, hw7, events, regs):
    """Mirror NxUsbFifo.h for a halted Wire capture. Never grant ownership."""
    idle = (1 << 23) | (1 << 17)
    if gsts & 0xf3 or status & (idle | (3 << 24) | (1 << 29)) != idle:
        return "core not idle or outstanding error/IRQ"
    if hw & 0xffffff03 != 0x40204002 or cap >> 2 & 3 != 1 or not (hw1 >> 15 & 63):
        return "unsupported bus width, PHY or interrupt count"
    if events:
        return "pending event state"
    shared = bool(hw1 & (1 << 23))
    tx_ram = hw6 >> 16 if shared else hw7 & 0xffff
    rx_ram = tx_ram if shared else hw7 >> 16
    if not tx_ram or not rx_ram or any(word & 0x8000 for word in regs):
        return "unknown RAM layout"
    spans = []
    for i, (word, minimum) in enumerate(zip(regs, (11, 5, 67, 197))):
        name = ("TX0", "TX1", "TX2", "RX")[i]
        start, size = word >> 16, word & 0x7fff
        end = start + size
        if size < minimum:
            return f"{name} too small ({size} < {minimum} words)"
        if end > (rx_ram if i == 3 else tx_ram):
            return f"{name} outside RAM"
        if (i < 3 or shared) and any(start < b and a < end for a, b in spans):
            return f"{name} overlaps another FIFO"
        spans.append((start, end))
    return "fits only the pre-reset check"


def wire(rows, gpio, usb_state, core, status, hw, cap, fits):
    form = (rf"wire st={INT} aux={HEX} gsts={HEX} hw={HEX}/{HEX}/{HEX} "
            rf"evt={HEX} q={HEX}/{HEX}/{HEX}")
    match = re.fullmatch(form, rows[0])
    fifo = re.fullmatch(rf"fifo tx={HEX}/{HEX}/{HEX} rx={HEX}", rows[1])
    if not match or not fifo:
        raise ValueError("invalid wire or FIFO report")
    stage = int(match[1])
    aux, gsts, hw1, hw6, hw7, events, general, hs, ss = (int(v, 16) for v in match.groups()[1:])
    tx0, tx1, tx2, rx = (int(v, 16) for v in fifo.groups())
    states = {2: "stable samples", -1: "mapping or read error", -2: "controller halt unconfirmed",
              -3: "device idle unconfirmed", -4: "samples changed", -5: "unsupported core or endpoints"}
    if stage not in states or (aux >> 16 != 1 if gpio else aux != 0):
        raise ValueError("invalid wire state or GPIO3 data")
    # NxUsbWire.h accesses the second set of registers only for the
    # observed USB 3.1 core, halted, with DSTS.COREIDLE set.
    registers = (gsts, hw1, hw6, hw7, events, tx0, tx1, tx2, rx, general, hs, ss)
    if usb_state != 2:
        valid = stage == -2 and not any(registers)
    elif core != 0x33313130 or not fits:
        valid = stage == -5 and not any(registers)
    elif not status & (1 << 23):
        valid = stage == -3 and not any(registers)
    elif stage == -3:
        valid = gsts != 0xffffffff and gsts & 3 and not any(registers[1:])
    else:
        valid = stage == -1 or (stage in (2, -4) and not gsts & 3 and 0xffffffff not in registers)
    if not valid:
        raise ValueError("inconsistent wire sample")
    lines = [f"USB wire {states[stage]} st={stage}"]
    if aux:
        lines.append(f"GPIO3 DTEST=0x{aux >> 8 & 255:02x} drive=0x{aux & 255:02x}")
        if aux == 0x10001:
            lines.append("GPIO3 DTEST off and drive match Wire. This does not verify the clock.")
    if stage == 2:
        # DWC_usb31 GTXFIFOSIZ bit 15 is TXFRAMNUM, not a depth bit.
        depths = "/".join(str(tx & 0x7fff) for tx in (tx0, tx1, tx2))
        ram = hw6 >> 16 if hw1 & (1 << 23) else hw7 & 0xffff
        lines.append(f"GSTS=0x{gsts:x} GEVNTCOUNT=0x{events:x} QSCRATCH general=0x{general:x} "
                     f"HS=0x{hs:x} SS=0x{ss:x}")
        lines.append(f"TX FIFO depths={depths} words RAM={ram} words MDWIDTH={hw >> 8 & 255} bits "
                     f"RX=0x{rx:x}. Inherited values only.")
        result = fifo_check(status, hw, cap, gsts, hw1, hw6, hw7, events, (tx0, tx1, tx2, rx))
        lines.append("ACM FIFO " + result)
        inherited = hs & 0x10100000 == 0x10100000 and ss & 0x01000000
        lines.append("QSCRATCH session bits " + ("set" if inherited else "incomplete") +
                     ". Physical VBUS unverified.")
    lines.append(sid(rows[2], stage == 2))
    return "\n".join(lines)


def usb(line, extension=(), gpio=False):
    # NxUsbHandoff.h samples the clocks independently of the GCC row.
    form = (rf"usb st={INT} off={HEX} reset={HEX} pipe={HEX} ref={HEX} id={HEX} "
            rf"ctl={HEX} hw={HEX} dev={HEX} status={HEX} cap={HEX}")
    match = re.fullmatch(form, line)
    if not match:
        raise ValueError("invalid USB report")
    state = int(match[1])
    off, reset, pipe, ref, core, ctl, hw, dev, status, cap = (int(v, 16) for v in match.groups()[1:])
    states = {-1: "read failed (partial sample)", -2: "clocks unavailable", -3: "unstable",
              -4: "unknown core or invalid GHWPARAMS3/DSTS", -5: "wrong mode or reset",
              1: "active (halt unconfirmed)", 2: "halted"}
    if state not in states or off > 0xfff or reset > 15 or pipe & ~0x307 or ref > 3:
        raise ValueError("invalid USB fields")
    clocks = off == 0xa00 and not reset and pipe == 7
    sampled = state not in (-1, -2)
    registers = any((core, ctl, hw, dev, status, cap))
    if ((not clocks and ref) or (state == -2 and registers)
            or ((sampled or registers) and not (clocks and ref == 3))):
        raise ValueError("inconsistent USB clock sample")
    run, halt = dev >> 31, status >> 22 & 1
    if sampled:
        if core >> 16 not in (0x5533, 0x3331, 0x3332):
            valid = state == -4 and not any((ctl, hw, dev, status, cap))
        elif not hw or hw & 1 or (ctl >> 12 & 3) != 2 or ctl & (1 << 11):
            valid = state == -5 and not (cap or dev or status)
        elif cap in (0, 0xffffffff):
            valid = state == -4 and not (dev or status)
        elif dev & (1 << 30):
            valid = state == -5 and not status
        elif status == 0xffffffff:
            valid = state == -4
        else:
            valid = state == -3 or state == (2 if not run and halt else 1)
        if not valid:
            raise ValueError("inconsistent USB sample")
    lines = [f"USB handoff {states[state]} st={state} off=0x{off:x} reset=0x{reset:x} pipe=0x{pipe:x} ref=0x{ref:x}"]
    if state != -1:
        branches = USB_CLOCKS + ("phy_aux", "phy_com_aux", "pipe")
        stopped = ", ".join(name for i, name in enumerate(branches) if off & (1 << i))
        resets = ", ".join(name for i, name in enumerate(("USB", "eUSB2", "QMP", "COM")) if reset & (1 << i))
        lines.append(f"USB30={POWER[off >> 8 & 3]} USB3_PHY={POWER[off >> 10]} stopped={stopped or 'none'} "
                     f"resets={resets or 'none'} AUX={pipe & 1} COM_AUX={pipe >> 1 & 1} "
                     f"PIPE={pipe >> 2 & 1} mux={pipe >> 8}")
    if sampled:
        lines.append(f"DWC3 id=0x{core:08x} ctl=0x{ctl:x} hw=0x{hw:x} dev=0x{dev:x} "
                     f"status=0x{status:x} cap=0x{cap:x}")
        if hw not in (0, 0xffffffff):
            # Linux drivers/usb/dwc3/core.h GHWPARAMS0_MODE describes the
            # hardware configuration. GCTL separately selects the active role.
            modes = ("device only", "host only", "dual-role (DRD)", "reserved")
            lines.append(f"GHWPARAMS0 mode={hw & 3} {modes[hw & 3]}")
    total, ep_in = cap >> 12 & 0x3f, cap >> 18 & 0x1f
    ep_out = total - ep_in
    fits = 3 <= ep_in <= 16 and 3 <= ep_out <= 16
    if state > 0:
        lines.append(f"Device mode RUN_STOP={run} DEVCTRLHLT={halt}")
        if state == 2:
            lines.append("st=2 confirms controller halt only. ACM traffic remains untested.")
        if 1 <= ep_in <= 16 and 1 <= ep_out <= 16:
            lines.append(f"GHWPARAMS3 endpoints IN={ep_in} OUT={ep_out} (includes EP0)")
            # NxUsbDma.h checks both directions through bulk endpoint 2.
            fit = "sufficient" if fits else "insufficient"
            lines.append(f"Single-port ACM endpoint counts {fit} (minimum IN=3 OUT=3)." +
                         ("" if extension else " FIFO capacity unverified."))
        else:
            lines.append("GHWPARAMS3 endpoint counts unconfirmed")
    if extension:
        lines.append(wire(extension, gpio, state, core, status, hw, cap, fits))
    lines.append("USB ownership, DMA safety and enumeration are unverified.")
    return "\n".join(lines)


def typec(line):
    form = rf"port st={INT} model={HEX} kind={HEX} own={HEX} sink={HEX} sm={HEX} misc={HEX}"
    match = re.fullmatch(form, line)
    if not match:
        raise ValueError("invalid Type-C report")
    stage = int(match[1])
    model, kind, owner, sink, sm, misc = (int(v, 16) for v in match.groups()[1:])
    states = {-1: "layout", -2: "APID", -3: "timeout", -4: "read error", -5: "model",
              -6: "peripheral", -7: "unstable", 2: "stable"}
    if (stage not in states or max(model, kind) > 0xffff or owner > 3 or max(sink, sm, misc) > 255
            or (stage != 2 and any((sink, sm, misc))) or (stage in (-1, -2) and any((model, kind, owner)))
            or (stage == -5 and (model == 0x5147 or kind)) or (kind and model != 0x5147)
            or (stage == -6 and (model != 0x5147 or kind == 0x2ae))
            or (stage == 2 and (model, kind) != (0x5147, 0x2ae))):
        raise ValueError("inconsistent Type-C fields")
    label = "unknown"
    note = ""
    if stage == 2:
        if misc & 0x80:
            note = " water-status bit set in generic PMIC layout"
        if (misc & 0x20) and not (sm & 0x20):
            label = "VBUS detected, VSAFE5V not asserted"
        elif misc in (0x29, 0x2b) and sm & 0xe0 == 0x20 and sink in (2, 4, 8):
            label = "possible 5V sink"
        elif not misc and not sink and sm & 0xe0 == 0xc0:
            label = "possible disconnect"
    return (f"Type-C {states[stage]} model={model:04x} kind={kind:04x} signal={label}.{note} "
            "Boot snapshot only. No live VBUS or data-role grant.")


def s4g_vset(line):
    form = rf"vset st={INT} kind={HEX} req={DEC} applied={DEC} status={HEX} en={HEX}"
    match = re.fullmatch(form, line)
    if not match:
        raise ValueError("invalid S4G VSET record")
    state, kind, req, applied, status, en = (int(n, b) for n, b in zip(match.groups(), (10, 16, 10, 10, 16, 16)))
    states = {2: "stable", -1: "layout", -2: "APID", -3: "timeout", -4: "read error",
              -5: "model", -6: "not ready", -7: "changed", -8: "out of range",
              -9: "request differs", -10: "status bit 3 changed"}
    if state not in states or en > 255 or kind > 65535:
        raise ValueError("invalid S4G VSET state")
    label = f"S4G VSET {states[state]}"
    if state in (2, -9, -10):
        samples = set(status.to_bytes(4, "little"))
        if (kind != 0x1c11 or en != 0x80 or any(v & 0xe0 != 0x80 or (v ^ (status & 255)) & ~8 for v in samples)
                or any(v < 1200 or v > 1352 or v % 4 for v in (req, applied)) or (req != applied) != (state == -9)
                or (state != -9 and (len(samples) > 1) != (state == -10))):
            raise ValueError("inconsistent S4G VSET changes")
        label += f" request={req} mV applied selector={applied} mV"
    elif req or applied:
        raise ValueError("unexpected S4G VSET selectors")
    return label + ". No ADC measurement or permission to change UFS power."


def drv2_status(line):
    form = (rf"drv2 st={INT} issues={HEX} off={HEX} cfg={HEX} irq={HEX}/{HEX} "
            rf"wait={HEX}/{HEX}/{HEX} ver={HEX}")
    match = re.fullmatch(form, line)
    if not match:
        raise ValueError("invalid DRV2 record")
    st = int(match[1])
    issues, offset, cfg, mask, pending, w0, w1, w2, version = (int(x, 16) for x in match.groups()[1:])
    states = {2: "idle", -1: "read unavailable", -2: "timeout", -3: "changed", -4: "layout",
              -5: "invalid read", -6: "pending interrupt", -7: "foreign IRQ", -8: "busy",
              -9: "WAIT set", -10: "TCS2 IRQ enabled", -11: "TCS0 IRQ disabled"}
    if st not in states:
        raise ValueError("unknown DRV2 state")
    if -5 <= st <= -1:
        registers = {0, 0xc, 0xd00, 0xd04}
        registers.update(0xd20 + i * 0x2a0 + j * 4 for i in range(3) for j in range(4))
        if st == -1:
            registers.add(0xffffffff)  # lock unavailable before MMIO
        if any((issues, cfg, mask, pending, w0, w1, w2, version)) or offset not in registers:
            raise ValueError("unexpected DRV2 failure data")
        failure = "lock unavailable" if offset == 0xffffffff else f"offset=0x{offset:x}"
        return f"DRV2 {states[st]} {failure}"
    waits = (w0, w1, w2)
    expected = sum(1 << i for i, w in enumerate(waits) if w)
    expected |= (bool(pending) << 8) | (bool((pending | mask) & ~7) << 9)
    expected |= (bool(mask & 4) << 10) | (int(not mask & 1) << 11)
    code = next((s for bits, s in ((256, -6), (512, -7), (112, -8), (7, -9),
                                    (1024, -10), (2048, -11)) if issues & bits), 2)
    if (st != code or (issues & ~0x70) != expected or offset != 0xffffffff or version >> 16 & 255 != 3
            or not 8 <= (cfg >> 12 & 63) <= 32 or not 3 <= cfg >> 27 <= 16 or
            0xffffffff in (mask, pending, *waits)):
        raise ValueError("inconsistent DRV2 snapshot")
    return (f"DRV2 {states[st]} IRQ enable=0x{mask:x} pending=0x{pending:x} "
            f"WAIT={w0:x}/{w1:x}/{w2:x} busy mask=0x{issues >> 4 & 7:x}. "
            "Snapshot only. IRQ routing and exclusive ownership remain unverified.")


def tcs1_failure(line):
    form = (rf"tcs1 step=([1-9]|10|11) votes={HEX} irq={HEX}/{HEX} status={HEX} "
            rf"cmd={HEX}/{HEX} off={HEX} value={HEX}")
    match = re.fullmatch(form, line)
    if not match:
        raise ValueError("invalid TCS1 failure record")
    step = int(match[1])
    steps = ("inherited CMD status", "program", "prepared", "arm", "trigger", "wait",
             "completion check", "retire", "ack", "restore", "GIC rearm")
    votes, mask, pending, status, cmd0, cmd1, offset, value = (int(x, 16) for x in match.groups()[1:])
    # The offset is relative to APPS DRV2. Only IRQ_ENABLE, TCS1 control,
    # WAIT, CMD_ENABLE and two command triplets have a put/readback pair.
    if offset not in (0xd00, 0xfc0, 0xfc4, 0xfcc, 0xfd4, 0xfd8, 0xfdc, 0xfec, 0xff0, 0xff4, 0xffffffff):
        raise ValueError("unexpected TCS1 register")
    levels = ("vote fields unavailable" if votes == 0xffffffff else
              f"LCX={votes & 255} LMX={votes >> 8 & 127} in_flight={votes >> 15 & 1} IRQ count={votes >> 16}")
    return (f"TCS1 first failure step={step} ({steps[step - 1]}) votes=0x{votes:x} {levels}\n"
            f"IRQ enable=0x{mask:x} pending=0x{pending:x} status=0x{status:x} cmd=0x{cmd0:x}/0x{cmd1:x} "
            f"last write offset=0x{offset:x} readback=0x{value:x}. "
            "Latched values only. 0xffffffff may indicate an unavailable sample or failed read.")


def acm_status(line):
    form = rf"acm st={INT} sid={INT} iso={INT} active={INT} vbus={INT} map={INT} phase={INT}"
    match = re.fullmatch(form, line)
    if not match:
        raise ValueError("invalid USB ACM report")
    stage, sid, iso, active, vbus, mapping, phase = map(int, match.groups())
    steps = {-1: "boot profile rejected", -2: "port or early handoff unavailable",
             -3: "physical 5V sink or dual PHY unavailable", -4: "pinned allocation failed",
             -5: "controller start refused", -6: "worker thread failed", 2: "worker entered"}
    if (stage not in steps and not -206 <= stage < -100 or sid not in (0, 2, *range(-7, 0)) or
            iso not in (0, 2, *range(-6, 0)) or not 0 <= active <= 70 or
            vbus not in range(3) or mapping not in range(4) or phase not in range(5)):
        raise ValueError("out of range USB ACM state")
    if ((stage == 2 or stage < -100) and
            (sid != 2 or iso != 2 or active or vbus != 2 or mapping != 3 or
             (stage == 2 and phase != 3))):
        raise ValueError("inconsistent USB ACM session")
    if stage in (-1, -2, -3, -4) and (sid or iso or active or mapping or phase):
        raise ValueError("late state in an early USB ACM failure")
    steps_text = steps.get(stage, f"worker stopped, errno={-100 - stage}")
    if sid == -4:
        steps_text += ", SID 0x40 already covered"
    elif active or iso in (-5, -6):
        steps_text += ", active or incompatible translation domain"
    return (f"USB ACM {steps_text}. Initial VBUS={('unknown', 'absent', '5V')[vbus]} "
            f"SID={sid} isolation={iso} active={active} "
            f"DMA={('new', 'rejected', 'retained', 'mapped')[mapping]} "
            f"phase={('new', 'rejected', 'retained', 'online', 'stopped')[phase]}. "
            "Worker status alone cannot confirm host enumeration or SSH.")


def decode(data):
    if len(data) > LIMIT:
        raise ValueError("oversize report")
    lines = data.decode("ascii").replace("\r\n", "\n").removesuffix("\n").split("\n")
    failure = None
    if lines[-1].startswith("tcs1 "):
        if len(lines) < len(ROWS) + 4 or not lines[len(ROWS)].startswith("fw st=2 ") or " amss=" not in lines[len(ROWS) + 2]:
            raise ValueError("missing ADSP preflight or GCC record")
        failure = tcs1_failure(lines.pop())
    drv = drv2_status(lines.pop()) if lines[-1].startswith("drv2 ") else None
    vset = s4g_vset(lines.pop()) if lines and lines[-1].startswith("vset ") else None
    handoff = drv and not vset and len(lines) == len(ROWS) + 3 and lines[2] == "wcn st=17 gdsc=0 off=0"
    if (drv or vset) and not handoff and (len(lines) < len(ROWS) + 9 or not any(row.startswith("wire st=") for row in lines)):
        raise ValueError("missing Wire report")
    acm = None
    if lines[-1].startswith("acm "):
        if len(lines) < 2 or len(lines) != len(ROWS) + 4 + int(lines[-2].startswith("port ")):
            raise ValueError("unexpected USB ACM record")
        acm = acm_status(lines.pop())
    port = None
    if (acm or len(lines) >= len(ROWS) + 10) and lines[-1].startswith("port "):
        port = typec(lines.pop())
    extension = lines[len(ROWS) + 6:]
    if len(lines) < len(ROWS) or len(extension) not in (0, 3, 4):
        raise ValueError("incomplete or unexpected report")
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
        report.append(f"TCS1 idle={tcs & 1} enabled={tcs >> 1 & 1} pending={tcs >> 2 & 1} (survey snapshot)")
    if failure:
        report.append(failure)
    if len(lines) > len(ROWS):
        report.append(firmware(lines[len(ROWS)]))
    if len(lines) >= len(ROWS) + 2:
        report.append(rails(lines[len(ROWS) + 1]))
    report.append(f"WCN st={w} {WCN.get(w, 'unknown')}")
    if w == 2:
        report.append(f"PCIe0 GDSC_PWR_ON={gdsc >> 31} clock_off_mask=0x{off:x} "
                      "(legacy status bit cannot confirm power completion)")
    if len(lines) >= len(ROWS) + 3:
        fields, separator, length = lines[len(ROWS) + 2].partition(" amss=")
        report.append(gcc(fields, w))
        if separator:
            if not re.fullmatch(r"0|6008896|-[1-9][0-9]{0,2}", length) or (length != "0" and w != 2):
                raise ValueError("invalid firmware size or error")
            if length == "6008896":
                report.append("Kiwi AMSS verified in modem_a. No transfer to the radio.")
            elif length != "0":
                report.append(f"Kiwi AMSS unavailable, errno={-int(length)}")
        if len(lines) >= len(ROWS) + 4:
            if not separator:
                raise ValueError("missing Kiwi status")
            pages = lines[len(ROWS) + 4] if len(lines) >= len(ROWS) + 5 else None
            recheck = extension.pop(0) if len(extension) == 4 else None
            sample, gpio = spmi(lines[len(ROWS) + 3], w, pages, recheck)
            report.append(sample)
            if len(lines) >= len(ROWS) + 6:
                report.append(usb(lines[len(ROWS) + 5], extension, gpio))
                if port or vset:
                    prefix = lines[len(ROWS) + 3]
                    if not (prefix.startswith("spmi st=2 ") or (
                            prefix.startswith("spmi st=-4 ok=1ef fail=10 ") and recheck and " err=0 " in recheck)):
                        raise ValueError("unexpected Type-C sample after a channel failure")
                    # spmi() has validated all nine page types and their order.
                    if vset and int(pages.split(" type=")[1].split("/")[4], 16) != 0x1c11:
                        raise ValueError("wrong S4G model for VSET")
                    if port:
                        report.append(port)
                    if vset:
                        report.append(vset)
                if drv:
                    report.append(drv)
    if handoff:
        report.append("First online battery handoff check. " + drv)
    if w == 2:
        report.extend(pin(*desc, word) for desc, word in zip(PINS, pins))
    if acm:
        if port:
            report.append(port)
        report.append(acm)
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
        print("Expected only the sysctl kern.rm8 report on stdin or in one local file.", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
