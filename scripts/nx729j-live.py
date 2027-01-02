#!/usr/bin/env python3
"""Read a macOS status report or open an interactive, fingerprint-verified SSH session."""
import argparse
import ipaddress
from itertools import combinations
from pathlib import Path
import re
import runpy
import subprocess
import sys
import tempfile


# Use system utilities available before installing developer tools. Only
# counts leave the phone. Do not send the device tree, IPs or process list.
PROBE = r"""
set -eu
export LC_ALL=C PATH=/usr/bin:/bin:/usr/sbin:/sbin
[ "$(uname -s)" = Darwin ] || exit 2
mouse_tree=$(ioreg -p IOService -r -c NxTouchMouse -w 0)
screen_tree=$(ioreg -p IOService -r -c NxTouchScreen -w 0)
printf '%s\n' "$mouse_tree" "$screen_tree" | awk '
    /<class NxTouchMouse[,>]/ {mouse++}
    /<class NxTouchScreen[,>]/ {screen++}
    /<class IOHIDInterface[,>]/ {iface++}
    /<class (IOHIDEventDriver|IOHIDEventService|AppleUserHIDEventService|AppleUserHIDEventDriver)[,>]/ {child++}
    END {printf "touch_mouse=%d touch_screen=%d hid_interface=%d hid_event_child=%d\n", mouse, screen, iface, child}'
processes=$(ps -Aww -o comm=)
printf '%s\n' "$processes" | awk -F/ '
    {sub(/^[ \t]+/, "", $NF); sub(/[ \t]+$/, "", $NF)}
    $NF=="WindowServer" {w++}
    $NF=="loginwindow" {l++}
    $NF=="Finder" {f++}
    END {printf "window_server=%d login_window=%d finder=%d\n", w, l, f}'
if nic=$(ifconfig en0 2>/dev/null); then
    printf '%s\n' "$nic" | awk '
        $1=="status:" && $2=="active" {active=1}
        $1=="inet" && $2 !~ /^(0\.|127\.|169\.254\.)/ {v4++}
        $1=="inet6" && $2 !~ /^(::1$|fe[89ab][0-9a-f]:)/ {v6++}
        END {printf "en0=1 active=%d ipv4=%d ipv6=%d\n", active, v4, v6}'
else
    echo 'en0=0 active=0 ipv4=0 ipv6=0'
fi
"""

FIELDS = (("touch_mouse", "touch_screen", "hid_interface", "hid_event_child"),
          ("window_server", "login_window", "finder"),
          ("en0", "active", "ipv4", "ipv6"))

WIFI_QUERY = "/usr/sbin/sysctl -n kern.wcn"
TEMPERATURE_QUERY = "/usr/sbin/sysctl -n kern.nxtemp"
# Inspect the union mount and node with stat only. The transport's
# qbt_power_on sysctl *starts* the controller even when read. Do not
# query that subtree, open the tty or ask bluetoothd to scan here.
BT_RUNTIME_QUERY = """/bin/sh -c '
set -eu
src=/var/ngpu/sbin
dst=/usr/sbin
staged=0; marker=0; daemon=0; running=0; tty=0
if [ -s "$src/QcaBluetooth.runtime" ] && [ -x "$src/bluetoothd" ]; then
    staged=1
    if /usr/bin/cmp -s "$src/QcaBluetooth.runtime" "$dst/QcaBluetooth.runtime"; then marker=1; fi
    if /usr/bin/cmp -s "$src/bluetoothd" "$dst/bluetoothd"; then daemon=1; fi
fi
if /usr/bin/pgrep -x bluetoothd >/dev/null; then running=1; else [ "$?" = 1 ] || exit 1; fi
if [ -c /dev/cu.BLTH ]; then tty=1; fi
echo "BT staged=$staged marker_match=$marker daemon_match=$daemon running=$running cu_blth=$tty"
'"""
HARDWARE_QUERIES = {
    "adsp": "/usr/sbin/sysctl -n kern.nxadsp",
    "ipcc": "/usr/sbin/sysctl -n kern.nxipcc_claim",
    "pdc-parent": "/usr/sbin/sysctl -n kern.nxpdc_parent",
    "pdc-pin": "/usr/sbin/sysctl -n kern.nxpdc_pin",
    "pdc-spi": "/usr/sbin/sysctl -n kern.nxpdc_spi",
    "pdc-enable": "/usr/sbin/sysctl -n kern.nxpdc_enable",
    "adsp-start": "/usr/sbin/sysctl -n kern.nxadsp_start",
    "adsp-load": "/usr/sbin/sysctl -n kern.nxload",
    "glink-start": "/usr/sbin/sysctl -n kern.nxglink_start",
    "ucsi-start": "/usr/sbin/sysctl -n kern.nxucsi_start",
    "io-plan": "/usr/sbin/sysctl -n kern.nxio_plan",
    "usb-rails": "/usr/sbin/sysctl -n kern.nxusbrails",
    "host-rails": "/usr/sbin/sysctl -n kern.nxhost_rails",
    # Read the existing caches only. Bracket the rail report with both
    # serials and the display result, even when that attempt was blocked.
    "dock": ("/usr/sbin/sysctl -n kern.nxhost_audit kern.nxpd_contract kern.nxusbinput "
             "kern.nxhost_rails kern.nxusbinput kern.nxpd_contract kern.nxhost_audit"),
    "epss": "/usr/sbin/sysctl -n kern.nxepss",
    "previous-desktop": "/usr/sbin/sysctl -n kern.nxprevdesk",
    # Four status rows and the optional cached GPU result. No root prompt, wake request, raw
    # kernel messages, device identifiers, contact or key reports.
    "desktop": r"""export LC_ALL=C
sample() {
    /usr/sbin/sysctl -n kern.nxrot kern.nxinput kern.unixnu_disp_diag |
    /usr/bin/sed -nE '/^nxrot v=1 /p; /^display off=/p; s/^\[disp clock\] uptime_us=([0-9]+) mach_abs=[0-9]+$/uptime_us=\1/p; s/^\[gpu llcc\] en=([01]) gpu=[0-9]+ htw=[0-9]+ rep=([0-9]+) .*/llcc=\1 rep=\2/p; /^\[gpu zap\] stage=/p'
}
sample
/bin/sleep 2
sample""",
    # The only device-tree records returned by this command are counts
    # below our own provider. Bracket the registry walk with kernel counters.
    "usb-hid": r"""/bin/sh -c '
set -eu
export LC_ALL=C PATH=/usr/bin:/bin:/usr/sbin:/sbin
sample() {
    sysctl -n kern.nxnative kern.nxhid_watch
}
sample
tree=$(ioreg -p IOService -r -n nx729j-physical-usb2 -w 0)
printf "%s\n" "$tree" | awk "
    /<class NxNativeController,/ { controllers++ }
    /<class NxNativePort,/ { ports++ }
    /<class IOUSBHostDevice,/ { devices++ }
    /<class IOUSBHostInterface,/ { interfaces++ }
    /<class (IOUSBHostHIDDevice|AppleUSBHostHIDDevice|IOUSBHIDDriver|AppleUserUSBHostHIDDevice),/ { hid++ }
    /[^[:space:]]/ { content=1 }
    /<class / { objects++ }
    END {
        if (content && !objects) exit 1
        print controllers+0, ports+0, devices+0, interfaces+0, hid+0
    }"
sleep 1
sample
'""",
    # Two read-only bookends around one PMIC cache and four registry
    # counts. The remote command never returns device names or serials.
    "usb-link": r"""/bin/sh -c '
set -eu
export LC_ALL=C PATH=/usr/bin:/bin:/usr/sbin:/sbin
snapshot() {
    sysctl -n kern.nxpdc_enable kern.nxadsp_start kern.nxglink_start kern.nxucsi_start kern.nxcache kern.nxucsi
}
snapshot
port=$(sysctl -n kern.nxtypec)
printf "%s\n" "$port"
for cls in AppleUSBXHCI IOUSBHostController IOUSBHostDevice IOUSBHostInterface; do
    rows=$(ioreg -p IOService -r -c "$cls" -d 1 -w 0)
    printf "%s " "$cls"
    printf "%s\n" "$rows" | awk "/<class / {n++} /[^[:space:]]/ {seen=1} END {if (seen && !n) exit 1; print n+0}"
done
snapshot
'""",
    "game": "/usr/sbin/sysctl -n kern.nxgame",
    "accessory": "/usr/sbin/sysctl -n kern.nxaccessory",
    "buses": "/usr/sbin/sysctl -n kern.nxbuses",
    "adc": "/usr/sbin/sysctl -n kern.nxadc",
    "soc": "/usr/sbin/sysctl -n kern.nxsoc",
    "bcl": "/usr/sbin/sysctl -n kern.nxbcl",
    "power": "/usr/sbin/sysctl -n kern.nxpower",
    "supply": "/usr/sbin/sysctl -n kern.nxusbsupply",
    "alarms": "/usr/sbin/sysctl -n kern.nxalarms",
    "audio": "/usr/sbin/sysctl -n kern.nxaudio",
    "dpsw": "/usr/sbin/sysctl -n kern.nxdpsw",
    "pdc": "/usr/sbin/sysctl -n kern.nxpdc6",
    "charge": "/usr/sbin/sysctl -n kern.nxcharge",
    "charge-flags": "/usr/sbin/sysctl -n kern.nxcharge",
    "bt-runtime": BT_RUNTIME_QUERY,
    "bt": "/usr/sbin/sysctl -n kern.nxbt",
    "fan": "/usr/sbin/sysctl -n kern.nxfan",
    # Stable QRTR service lists around the PDR and SSC caches. None of
    # these reads starts ADSP, opens a listener or issues a lookup.
    "sensor-link": r"""set -eu
export LC_ALL=C
services() {
    qrtr=$(/usr/sbin/sysctl -n kern.unixnu_als_diag)
    printf '%s\n' "$qrtr"
}
services
/usr/sbin/sysctl -n kern.nxdomains kern.nxsensors
services""",
    "sensor-routes": "/usr/sbin/sysctl -n kern.nxrpc",
    "sensors": "/usr/sbin/sysctl -n kern.nxsensors",
    "sample": "/usr/sbin/sysctl -n kern.nxsample",
}
# Only named caches. Do not enumerate a tree or use a report's output as
# a command or a node name. The manual slot numbers match NxHardwareControls.
# The asynchronous firmware audit, boot routes and DSP clients use their
# own clocks. No reading here requests a fresh sample.
_CACHE_ROWS = (
    ("temperature", "nxtemp", 3), ("fan", "nxfan", 4), ("alarms", "nxalarms", 18),
    ("adc", "nxadc", 14), ("bcl", "nxbcl", 16), ("charge-flags", "nxcharge", 8),
    ("supply", "nxusbsupply", 17), ("input", "nxusbinput", 0), ("power", "nxpower", 0),
    ("soc", "nxsoc", 15), ("adsp", "nxadsp", 5), ("pdc", "nxpdc6", 7),
    ("sensor-routes", "nxrpc", 0), ("sensors", "nxsensors", 0), ("sample", "nxsample", 0),
    ("game", "nxgame", 6), ("accessory", "nxaccessory", 11), ("buses", "nxbuses", 13),
    ("dpsw", "nxdpsw", 12), ("audio", "nxaudio", 9), ("bt", "nxbt", 0),
)
_CACHE_KEYS = ("nxcache", *(key for _, key, _ in _CACHE_ROWS), "nxcache")
HARDWARE_QUERIES["snapshot"] = r"""/bin/sh -c '
export LC_ALL=C
for key in """ + " ".join(_CACHE_KEYS) + r"""; do
    if value=$(/usr/sbin/sysctl -n "kern.$key" 2>/dev/null); then
        printf "%s|ok|%s\n" "$key" "$value"
    else
        printf "%s|na|\n" "$key"
    fi
done
'"""
BATTERY_QUERIES = {
    "current": "/usr/sbin/sysctl -n kern.nxbat_start kern.nxbat",
    "service": "/usr/sbin/sysctl -n kern.nxbat_start kern.nxbat_publish kern.nxbat",
    "input": "/usr/sbin/sysctl -n kern.nxusbinput",
    "resources": "/usr/sbin/sysctl -n kern.nxbat_db",
    "plan": "/usr/sbin/sysctl -n kern.nxbat_plan",
    "bandwidth": "/usr/sbin/sysctl -n kern.nxbat_bw",
    "previous": "/usr/sbin/sysctl -n kern.nxprevbat",
}
_SAMPLE = re.compile(
    rb"phase=(?:[0-9]|1[01]) percent=(?:-1|[0-9]{1,2}|100) usb=(?:-1|[01]) "
    rb"details=(?:0|1 status=[0-4] uv=[1-9][0-9]{0,9} ua=-?[0-9]{1,10} decic=-?[0-9]{1,10})")
_PREVIOUS = re.compile(
    rb"\[adsp nxbat\] boot=([0-9a-f]{16}) (seq=([0-9]{1,10}) t=[0-9]{1,10} "
    rb"st=-?[0-9]{1,10} err=-?[0-9]{1,10} qrtr=-?[0-9]{1,10}) (.+)")


def _bandwidth_groups(line, name, size):
    """Recover ordered VCD group sizes, or a preview error code."""
    row = re.fullmatch(name + rb" rc=(0|-1|-2) count=([0-8]) domains=([0-8]) batches=([0-8]) "
                       rb"max=([0-4]) commit=([0-9a-f]{2}) end=([0-9a-f]{2})", line)
    if not row:
        return None
    rc, count, domains, batches, largest = map(int, row.groups()[:5])
    commit, end = (int(v, 16) for v in row.groups()[5:])
    if rc:
        return rc if not any((count, domains, batches, largest, commit, end)) else None
    if count != size or commit.bit_length() != size:
        return None
    # Each commit ends a domain. Pack whole domains into four slots in order.
    groups, previous, used, expected = [], 0, 0, 0
    for i in range(1, size + 1):
        if commit & (1 << (i - 1)):
            width = i - previous
            if used + width > 4:
                if width > 4:
                    return None
                expected |= 1 << (previous - 1)
                used = 0
            groups.append(width)
            used += width
            previous = i
    expected |= 1 << (size - 1)
    if (domains, batches, largest, end) != (len(groups), bin(expected).count("1"), max(groups), expected):
        return None
    return tuple(groups)


def _bandwidth_preview(lines):
    if len(lines) != 4 or lines[0] != b"bandwidth=preview slots=4 baseline=unknown applied=0":
        return False
    lpass = _bandwidth_groups(lines[1], b"lpass", 4)
    scm = _bandwidth_groups(lines[2], b"scm", 7)
    both = _bandwidth_groups(lines[3], b"both", 8)
    if None in (lpass, scm, both) or lpass == -2:
        return False
    # LP0 plus the three shared links are checked first. A later invalid
    # SCM-only row can be preceded by overflow only with >=2 LPASS links
    # together, since at most three valid SCM-only links precede it.
    if lpass == -1:
        return both == -1
    if scm == -1:
        return both == -1 or (both == -2 and max(lpass) >= 2)
    if scm == -2:
        return both == -2
    # BOTH adds only LP0 to SCM. It joins an existing domain or creates
    # one. LPASS must fit in the same ordered domains, including LP0's.
    for i in range(len(scm) + 1):
        for new in (True, False):
            if not new and i == len(scm):
                continue
            merged = scm[:i] + (1,) + scm[i:] if new else scm[:i] + (scm[i] + 1,) + scm[i+1:]
            if both != (-2 if max(merged) > 4 else merged):
                continue
            for indices in combinations(range(len(merged)), len(lpass)):
                if i in indices and all(n <= merged[j] for n, j in zip(lpass, indices)):
                    return True
    return False


def battery_report(data, mode):
    """Emit only checked readings and resource labels. Never include a boot ID."""
    message = "Unexpected battery report. Raw output withheld."
    if not data or len(data) > 16384 or mode not in BATTERY_QUERIES:
        raise ValueError(message)
    lines = data.removesuffix(b"\n").split(b"\n")
    if mode == "bandwidth":
        if len(data) > 239 or not _bandwidth_preview(lines):
            raise ValueError(message)
        return b"\n".join(lines).decode("ascii")
    if mode == "input":
        # This is the USB input cache, not the cell voltage/current. Only
        # ready samples carry readings. A link can fail before the first GET.
        if len(lines) != 1:
            raise ValueError(message)
        ready = re.fullmatch(
            rb"usb_input=ready gen=([1-9][0-9]{0,9}) uv=(0|[1-9][0-9]{0,9}) "
            rb"ua=(0|-?[1-9][0-9]{0,9}) age_ms=(0|[1-9][0-9]{0,3}) window_ms=(0|[1-9][0-9]{0,3})", lines[0])
        if ready:
            gen, uv, ua, age, window = map(int, ready.groups())
            if uv >= 2147483647 or not -2147483648 < ua < 2147483647 or age >= 4000:
                raise ValueError(message)
        else:
            state = re.fullmatch(
                rb"usb_input=(offline|idle|pending|running|expired|failed) gen=(0|[1-9][0-9]{0,9}) "
                rb"err=([0-4]) window_ms=(0|[1-9][0-9]{0,3})", lines[0])
            if not state:
                raise ValueError(message)
            gen, error, window = map(int, state.groups()[1:])
            if (state[1] == b"failed") != bool(error) or (not gen and state[1] in (b"running", b"expired")):
                raise ValueError(message)
        if gen >= 1 << 32 or window > 5000:
            raise ValueError(message)
        return lines[0].decode("ascii")
    if mode == "plan":
        # A valid proxy index may coexist with an unsatisfied vendor
        # request. Missing and malformed BCM rows have distinct sentinels.
        index = rb"(-1|[1-9]|1[0-5])"
        pair = index + b"/" + index
        match = len(lines) == 2 and re.fullmatch(
            rb"cmd_db=plan xo=(?:3|-1) lcx=" + pair + b" lmx=" + pair +
            rb" applied=0(?: bcm=([0-7]{8}))?", lines[0])
        if not match or int(match[1]) > int(match[2]) or int(match[3]) > int(match[4]):
            raise ValueError(message)
        keys = (b"LP0", b"SH0", b"MC0", b"ACV", b"CE0", b"SN3", b"SN0", b"SH1")
        cells = lines[1].split(b" ")
        if len(cells) != len(keys):
            raise ValueError(message)
        reasons = match[5]
        # New kernels can accept the two high labels together only on
        # the complete NX729J layout. Keep parsing older preview reports.
        board = (reasons == b"00000000" and
                 [cell.rpartition(b"@")[2] for cell in cells] ==
                 [b"10", b"1", b"0", b"12", b"6", b"3", b"3", b"1"])
        for i, (name, cell) in enumerate(zip(keys, cells)):
            reason = int(reasons[i:i+1]) if reasons else None
            if cell in (name + b"=-1@-1", name + b"=-2@-1"):
                if reasons and (reason not in range(1, 7) or (reason == 1) != cell.endswith(b"=-1@-1")):
                    raise ValueError(message)
                continue
            m = re.fullmatch(name + rb"=([1-9][0-9]{0,4})@(0|[1-9][0-9]{0,2})", cell)
            if (not m or int(m[1]) > 16383 or int(m[2]) > 255 or
                    (reason or 0) != (7 if int(m[2]) >= 10 and not board else 0) or (name == b"ACV" and m[1] != b"8")
                    or (name == b"SH1" and m[1] != b"1")):
                raise ValueError(message)
        return b"\n".join(lines).decode("ascii")
    if mode == "resources":
        keys = (b"xo.lvl", b"lcx.lvl", b"lmx.lvl", b"LP0", b"SH0", b"MC0", b"ACV")
        inventory = b" ".join(re.escape(k) + rb"=(?:present|missing|invalid)" for k in keys)
        if len(lines) != 1 or not re.fullmatch(
                b"cmd_db=inventory " + inventory + b" power=unknown pdc6=unchecked", lines[0]):
            raise ValueError(message)
        return lines[0].decode("ascii")
    if mode in ("current", "service"):
        service = mode == "service"
        if (len(lines) != (3 if service else 2) or not re.fullmatch(rb"[0-4]", lines[0]) or
                (service and not re.fullmatch(rb"[0-5]", lines[1])) or not _SAMPLE.fullmatch(lines[-1])):
            raise ValueError(message)
        if service:
            lines[1] = b"publish=" + lines[1]
        return "start=" + b" ".join(lines).decode("ascii")
    if len(lines) > 64:
        raise ValueError(message)
    boot, last, readings = None, -1, []
    for row in lines:
        m = _PREVIOUS.fullmatch(row)
        if not m or not _SAMPLE.fullmatch(m[4]) or (boot and m[1] != boot) or int(m[3]) <= last:
            raise ValueError(message)
        boot, last = m[1], int(m[3])
        readings.append(m[2] + b" " + m[4])
    return b"\n".join(readings).decode("ascii")


def _temperature_zones(raw, valid, alarm, peaks, cpu0, message):
    """Cross-check the ordered NX die sensors against the aggregate snapshot."""
    layout = (
        ("aoss-0", *(f"cpuss-{i}" for i in range(4)), *(f"cpu-1-{i}" for i in range(11))),
        ("aoss-1", *(f"cpu-0-{i}" for i in range(3)), *(f"nspss-{i}" for i in range(4)),
         "video", "ddr", *(f"mdmss-{i}" for i in range(4)), "camera-0", "camera-1"),
        ("aoss-2", *(f"gpuss-{i}" for i in range(8))),
    )
    rows = raw.split(b"/")
    if len(rows) != 3:
        raise ValueError(message)
    zones = []
    readings, alarms = {}, []
    for c, (bank, keys) in enumerate(zip(rows, layout)):
        words = bank.split(b",")
        if len(words) != len(keys):
            raise ValueError(message)
        values = []
        for s, (label, word) in enumerate(zip(keys, words)):
            if word == b"na":
                value = None
            elif re.fullmatch(rb"0|-?[1-9][0-9]{0,3}", word) and -400 <= int(word) <= 1500:
                value = int(word)
            else:
                raise ValueError(message)
            if bool(valid[c] & (1 << s)) != (value is not None):
                raise ValueError(message)
            if value is not None:
                readings[label] = value
            if alarm[c] & (1 << s):
                alarms.append(label)
            values.append(value)
        zones.append(values)

    def peak(values):
        return max((n for n in values if n is not None), default=None)

    high, low, graphics = zones
    if (peaks != [peak(low[1:4]+high[5:]), peak(graphics[1:]), peak(low[1:4]), peak(high[5:13]),
                  peak(high[13:]), low[9]] or low[1] != cpu0 or not readings):
        raise ValueError(message)
    label = max(readings, key=readings.get)
    summary = [f"coverage={len(readings)}/41", f"hottest={label}@{readings[label]/10:.1f}C",
               f"alarm_zones={','.join(alarms) if alarms else 'none'}"]
    for group in ("aoss", "cpuss", "nspss", "mdmss", "video", "camera"):
        n = peak(value for name, value in readings.items() if name.split("-")[0] == group)
        summary.append(f"{group}=na" if n is None else f"{group}={n/10:.1f}C")
    return " " + " ".join(summary)


def temperature_report(data):
    """Validate the last admin-triggered snapshot and label it as cached."""
    message = "Unexpected TSENS report. Raw output withheld."
    if not data or len(data) > 512:
        raise ValueError(message)
    names = ("cpu", "gpu", "cpu0_2", "cpu3_6", "cpu7", "ddr")
    values = b" ".join(name.encode() + rb"=(na|-?[0-9]{1,4})" for name in names)
    masks = b" ".join(key + rb"=([0-9a-f]{1,4}/[0-9a-f]{1,4}/[0-9a-f]{1,4})"
                      for key in (b"valid", b"enabled", b"alarm"))
    m = re.fullmatch(rb"TSENS st=(ok|partial) units=dC " + values +
                     rb" mapped=([0-7]) ready=([0-7]) " + masks +
                     rb" v=[0-9a-f]{1,8}/[0-9a-f]{1,8}/[0-9a-f]{1,8}"
                     rb"(?: cpu0=(na|-?[0-9]{1,4}) fan_curve=(na|[0-5]/[0-5]) applied=0"
                     rb"(?: zones=([0-9,na/-]{1,204}))?)?\n?", data)
    if not m:
        raise ValueError(message)
    nums = [None if item == b"na" else int(item) for item in m.groups()[1:7]]
    mapped, ready = int(m[8]), int(m[9])
    valid, enabled, alarm = [[int(n, 16) for n in m[i].split(b"/")] for i in (10, 11, 12)]
    wanted = [0xffff, 0xffff, 0x01ff] if m[15] else [0xffe0, 0x020e, 0x01fe]
    versions = [int(v, 16) for v in data.split(b" v=")[1].split()[0].split(b"/")]
    if not any(valid) or ready & ~mapped or (m[1] == b"ok") != (valid == wanted):
        raise ValueError(message)
    for i in range(3):
        if (alarm[i] & ~valid[i] or valid[i] & ~enabled[i] or enabled[i] & ~wanted[i] or
                (enabled[i] and (not mapped & (1 << i) or versions[i] >> 28 != 2)) or
                (ready & (1 << i) and not enabled[i]) or
                (valid[i] and not ready & (1 << i))):
            raise ValueError(message)
    present = (valid[0] & 0xffe0 or valid[1] & 14, valid[2] & 0x1fe, valid[1] & 14, valid[0] & 0x1fe0,
               valid[0] & 0xe000, valid[1] & 0x200)
    if any(bool(group) != (n is not None) or (n is not None and not -400 <= n <= 1500)
           for n, group in zip(nums, present)):
        raise ValueError(message)
    if nums[0] != max((n for n in nums[2:5] if n is not None), default=None):
        raise ValueError(message)
    readings = " ".join(f"{name}=na" if n is None else f"{name}={n / 10:.1f}C"
                        for name, n in zip(names, nums))
    extra = ""
    if m[13] is not None:
        cpu0 = None if m[13] == b"na" else int(m[13])
        if (cpu0 is not None) != bool(valid[1] & 2):
            raise ValueError(message)
        band, value = "na", "na"
        if cpu0 is not None:
            if not -400 <= cpu0 <= nums[2] or ((valid[1] & 14) == 2 and cpu0 != nums[2]):
                raise ValueError(message)
            trips = (480, 580, 680, 780, 850)
            band = f"{sum(cpu0 >= t for t in trips)}/{sum(cpu0 >= t - 30 for t in trips)}"
            value = f"{cpu0 / 10:.1f}C"
        if m[14] != band.encode():
            raise ValueError(message)
        extra = f" cpu0={value} fan_curve={band} applied=0"
        if m[15]:
            extra += _temperature_zones(m[15], valid, alarm, nums, cpu0, message)
    return f"cached TSENS {m[1].decode()} {readings} alarm={m[12].decode()}{extra}"


_ADSP_WORD = rb"(0|[1-9a-f][0-9a-f]{0,7})"
_ADSP_STATUS = re.compile(
    rb"ADSP rsc=([0-7][0-9a-f]) ipcc=([0-7][0-9a-f]) wdog=([0-7][0-9a-f]) "
    rb"conflict=([0-7]) unknown=([0-7]) pdc6=unchecked drv2=(2|-[6-9]|-1[01]) "
    rb"issues=(0|[1-9a-f][0-9a-f]{0,2}) irq=" + b"/".join([_ADSP_WORD] * 2) +
    rb" wait=" + b"/".join([_ADSP_WORD] * 3) + rb" commands=(?:[3-9]|1[0-6]) xo=unknown"
    rb"(?: ipcc_ack=(?:explicit|read|na)(?: ipcc_held=1)?)? applied=0\n?")


_GAME_CONFIG = rb"([0-9a-f]{3}|[1-9a-f][0-9a-f]{3,7})"
_GAME_STATUS = re.compile(
    rb"GAME st=(ok|equal|config|changed|invalid) pos=(up|down|unknown) "
    rb"gpio17=(0|1|na) gpio85=(0|1|na) cfg17=" + _GAME_CONFIG + rb" cfg85=" + _GAME_CONFIG + rb"\n?")


def _tlmm_gpio(cfg, output=False):
    """Match SM8550 ownership, GPIO mux, strong pull-up and direction."""
    return ((cfg & ~0x39c3) == (0x200 if output else 0)
            and (cfg & 0x1800) in (0, 0x1800) and (not cfg & 0x2000 or (cfg & 3) == 3))


def _power_report(data):
    """One A17 PMIC property. Never expose a stale value or guess a unit."""
    error = "Unexpected power sensor report. Raw output withheld."
    m = len(data) <= 112 and re.fullmatch(
        rb"power=(offline|idle|pending|running|ready|expired|failed) gen=(0|[1-9][0-9]{0,9})"
        rb" field=([0-8]) blocked=([0-9a-f]{2})"
        rb" (?:err=([0-5])|raw=(0|-?[1-9][0-9]{0,9}) age_ms=(0|[1-9][0-9]{0,3}))"
        rb" window_ms=(0|[1-9][0-9]{0,3})\n?", data)
    if not m:
        raise ValueError(error)
    phase, gen, field, blocked, window = m[1], int(m[2]), int(m[3]), int(m[4], 16), int(m[8])
    refused = field and (blocked & (1 << (field - 1)))
    if (gen > 0xffffffff or window > 5000 or
            (field == 0) != (phase in (b"offline", b"idle")) or
            (not gen and phase in (b"ready", b"running", b"failed")) or
            (window and phase in (b"offline", b"pending", b"running")) or
            (refused and phase in (b"pending", b"running", b"ready")) or
            (phase == b"failed" and not refused) or
            (phase == b"failed") != bool(int(m[5] or 0)) or
            (phase == b"ready") != bool(m[6])):
        raise ValueError(error)
    line = data.removesuffix(b"\n").decode("ascii")
    if phase != b"ready":
        return line
    raw = int(m[6])
    if (int(m[7]) >= 4000 or not -0x80000000 < raw < 0x7fffffff or
            (raw < 0 and field in (2, 7, 8))):
        raise ValueError(error)
    label = ("", "usb_temp_c", "cycles", "pmic_raw", "smb1_raw", "smb2_raw",
             "series_delta_raw", "usb_present", "usb_type_raw")[field]
    value = str(raw)
    if field == 1:
        tenth = (abs(raw) + 5) // 10
        sign = "-" if raw < 0 and tenth else ""
        value = f"{sign}{tenth // 10}.{tenth % 10}"
    elif field == 7:
        value = str(int(bool(raw)))
    return f"{line} {label}={value}"


def _alarm_report(data):
    """Check the cached PMIC alarm stage and thresholds, never guess a temperature."""
    error = "Unexpected thermal alarm report. Raw output withheld."
    row = data.removesuffix(b"\n")
    if len(row)>=512 or not row.startswith(b"PMALARM page=") or not row.endswith(b" applied=0"):
        raise ValueError(error)
    fields = row.removesuffix(b" applied=0").split(b" page=")[1:]
    if len(fields) != 3:
        raise ValueError(error)
    stop = False
    for page, field in zip((b"10a", b"70a", b"70c"), fields):
        match = re.fullmatch(rb"([0-9a-f]{3}) st=(-[1-8]|[012])"
                             rb"(?: rev=([0-9a-f]{2})/([0-9a-f]{2}) ctl=([0-9a-f]{2}))?"
                             rb"(?: status=([0-9a-f]{2}) stage=([0-3])"
                             rb" cfg=([0-9a-f]{2}(?:/[0-9a-f]{2}){0,2}) trip_mc=([na0-9/]+))?"
                             rb"(?: fail=([0-9a-f]{3})/([0-9a-f]{2})/[12] bus=(0[0-9a-f]))?", field)
        if not match or match[1] != page:
            raise ValueError(error)
        st = int(match[2])
        if ((st==0) != stop or (st>0) != bool(match[3]) or (st==2) != bool(match[6])):
            raise ValueError(error)
        if match[10]:
            rev = b"101" if page == b"10a" else b"701"
            bus = int(match[12], 16)
            allowed = {4, 5}
            if match[10] == page:
                allowed.update((0, 1, 0x46))
                allowed.update((0x10, 0x50, 0x51) if page == b"70c" else (8, 0x40, 0x47, 0x48, 0x49))
            if (match[10] not in (rev, page) or int(match[11], 16) not in allowed
                    or st not in (-3, -4) or (st == -4) != bool(bus & 1) or bus == 1):
                raise ValueError(error)
        if st<=0:
            stop = stop or st in (-1,-3,-7,-8)
            continue
        major, minor, ctl = (int(match[i],16) for i in (3,4,5))
        if 255 in (major,minor,ctl) or (st==2) != bool(ctl&128):
            raise ValueError(error)
        if st==1:
            continue
        lite = page==b"70c"
        raw = int(match[6],16)
        stage = (raw&1) if lite else (0,1,1,2,2,3,3,3)[(raw>>4)&7]
        cfg = [int(x,16) for x in match[8].split(b"/")]
        if (len(cfg)!=(2 if lite else 3 if major>=2 else 1) or raw==255
                or 255 in cfg or stage!=int(match[7])):
            raise ValueError(error)
        if lite:
            warn = (115,125,135,145)[(cfg[0]>>2)&3]*1000
            cut = (135,145,160,175)[(cfg[1]>>2)&3]*1000
            limit = f"{warn}/na/{cut}" if warn<cut else "na"
        elif major>=2:
            good = cfg[0]<=63 and cfg[0]<cfg[1]<cfg[2]<=127
            limit = "/".join(str(80000+x*625) for x in cfg) if good else "na"
        else:
            start = (90,110,140) if major else (105,125,145)
            limit = "/".join(str(1000*(c+5*(cfg[0]&3))) for c in start)
        if match[9]!=limit.encode("ascii"):
            raise ValueError(error)
    return row.decode("ascii")


def _bcl_report(data):
    """Recompute monitor units independently. Never infer pack or USB power."""
    error = "Unexpected BCL report. Raw output withheld."
    if len(data) > 128:
        raise ValueError(error)
    # 0c35cef first recorded 0902. Later kernels can qualify that exact
    # board identity with version bytes, never voltage/current readings.
    board = re.fullmatch(
        rb"BCL st=-5 page=747 reg=04 observed=0902 rev=([0-9a-f]{2})/([0-9a-f]{2}) "
        rb"param=(na|[0-9a-f]{2}/[0-9a-f]{2})(?: monitor_en=([01]))? applied=0\n?", data)
    if board:
        major, minor = int(board[1], 16), int(board[2], 16)
        if (not major or 255 in (major, minor) or (major < 4) != (board[3] == b"na")
                or b"ff" in board[3]
                or (board[4] is not None and (major, minor, board[3]) != (4, 2, b"47/00"))):
            raise ValueError(error)
        return data.removesuffix(b"\n").decode("ascii")
    mismatch = re.fullmatch(
        rb"BCL st=-5 page=747 reg=(04|05) observed=([0-9a-f]{2})([0-9a-f]{2}) applied=0\n?", data)
    if mismatch:
        kind, subtype = mismatch[2], mismatch[3]
        if (kind in (b"00", b"ff") or subtype in (b"00", b"ff") or
                (kind == b"0d") != (mismatch[1] == b"05") or (kind, subtype) == (b"0d", b"12")):
            raise ValueError(error)
        return data.removesuffix(b"\n").decode("ascii")
    fail = re.fullmatch(rb"BCL st=-([1-8]) page=(000|701|747) reg=([0-9a-f]{2}) applied=0\n?", data)
    if fail:
        state, page, reg = int(fail[1]), int(fail[2], 16), int(fail[3], 16)
        if state in (1, 8):
            ok = page == reg == 0
        elif state == 2:
            ok = page != 0 and reg == 0
        elif state == 5:
            ok = page != 0 and reg in (4, 5)
        elif state == 6:
            ok = page == 0x747 and reg in (0, 1, 0xe, 0xf, 0x46, 0x72)
        else:
            ok = ((page == 0x701 and (reg in (4, 5) or (state == 7 and reg == 0))) or
                  (page == 0x747 and reg in (0, 1, 4, 5, 0xe, 0xf, 0x46, 0x72, 0x76, 0x86)))
        if not ok:
            raise ValueError(error)
        return data.removesuffix(b"\n").decode("ascii")
    m = re.fullmatch(
        rb"BCL st=([12]) rev=([0-9a-f]{2})/([0-9a-f]{2}) ctl=([0-9a-f]{2})"
        rb"(?: cap=([0-9a-f]{2}) v=([0-9a-f]{2})/([0-9a-f]{2}) i=([0-9a-f]{2})/([0-9a-f]{2})"
        rb" mon_mv=(na|[0-9]{1,4}) mon_ma=(na|-?[0-9]{1,5}))? applied=0\n?", data)
    if not m:
        raise ValueError(error)
    major, minor, ctl = (int(v, 16) for v in m.groups()[1:4])
    enabled = bool(ctl & 128)
    if (not major or 255 in (major, minor, ctl) or enabled != (m[1] == b"2") or enabled != bool(m[5])):
        raise ValueError(error)
    if enabled:
        cap, v, v2, i, i2 = (int(v, 16) for v in m.groups()[4:9])
        voltage = bool(cap & 1) if major >= 4 else bool(cap)
        if cap == 255 or (not voltage and (v or v2)):
            raise ValueError(error)
        mv = str(v * 49827 // 1000) if voltage and 0 < v < 127 and v == v2 else "na"
        ma = "na"
        if 0 < i < 255 and i == i2:
            signed = i if i < 128 else i - 256
            scaled = abs(signed) * (93753 if major >= 4 else 78127) // 1000
            ma = str(scaled if signed >= 0 else -scaled)
        if (m[10], m[11]) != (mv.encode(), ma.encode()):
            raise ValueError(error)
    return data.removesuffix(b"\n").decode("ascii")


def _adc_report(data):
    """Check the PMK pair without trusting the status classification or reading a result."""
    error = "Unexpected ADC report. Raw output withheld."
    if len(data) > 160:
        raise ValueError(error)
    raw = data.removesuffix(b"\n")
    fail = re.fullmatch(rb"ADC st=-([1-8]) page=(000|001|090|091) reg=([0-9a-f]{2}) applied=0", raw)
    if fail:
        state, page, reg = (int(x, 16) for x in fail.groups())
        if state in (1, 8):
            valid = page == reg == 0
        elif state == 2:
            valid = page and reg == 0
        elif state == 5:
            valid = page and reg in (4, 5)
        else:
            valid = page and (reg in (4, 5) or (state == 7 and reg == 0) or
                              (page != 1 and reg in (0x45, 0xe5, 0x46, 0x48, 0x49, 0x4a)))
        if not valid:
            raise ValueError(error)
    else:
        bank = b"/".join([rb"([0-9a-f]{2})"] * 6)
        ok = re.fullmatch(rb"ADC st=2 pmk=514a sdam=2e([0-9a-f]{2}) owner=[0-7] bank0=" + bank +
                          b" bank1=" + bank + rb" flags=([0-9a-f])/([0-9a-f]) applied=0", raw)
        if not ok or b"ff" in ok.groups():
            raise ValueError(error)
        values = [int(x, 16) for x in ok.groups()[1:]]
        for i in range(2):
            hs, req, status, low, high, eoc = values[i*6:i*6+6]
            bits = (int(hs != 1 or req != 0) | (2 if status & 0x80 else 0) |
                    (4 if low or high or eoc or status & 1 else 0) | (8 if status & 0x7e else 0))
            if bits != values[12+i]:
                raise ValueError(error)
    return raw.decode("ascii")


def _pin_report(data, mode):
    """Require an intact cached observation. No pin access or role changes."""
    error = "Unexpected pin report. Raw output withheld."
    if len(data) > 256:
        raise ValueError(error)
    raw = data.removesuffix(b"\n")
    word = rb"([0-9a-f]{8})"
    level = rb"(na|0|1)"
    if mode == "buses":
        m = re.fullmatch(rb"BUSES st=stable cfg=" + b"/".join([word]*8) +
                         rb" votes=([0-3][0-9a-f]{2}) off=([0-3][0-9a-f]{2}) "
                         rb"mux=([0-9a-f]) gates=([0-9a-f]) applied=0", raw)
        if not m or b"ffffffff" in m.groups():
            raise ValueError(error)
        fields = [int(v, 16) for v in m.groups()]
        pads = [v in (7, 0x1807, 0x2007, 0x3807) for v in fields[:8]]
        on = fields[8] & ~fields[9]
        required = (31, 32+64+128, 32+64+256, 32+64+512)
        mux = sum(1 << i for i in range(4) if all(pads[i*2:i*2+2]))
        gates = sum(1 << i for i, mask in enumerate(required) if on & mask == mask)
        if fields[10:] != [mux, gates]:
            raise ValueError(error)
    elif mode == "accessory":
        # These are only configurations. Even an input with the expected
        # mux and direction provides no evidence of a button press.
        pins = (b"62", b"63", b"9", b"61", b"8", b"60", b"14")
        m = re.fullmatch(rb"ACCESSORY st=changed gpio=([1-9][0-9]?) before=" + word + b" after=" +
                         word + b" applied=0", raw)
        if m:
            if m[1] not in pins or m[2] == m[3] or b"ffffffff" in m.groups():
                raise ValueError(error)
        else:
            fields = b" ".join(b"gpio" + pin + b"=" + word for pin in pins)
            m = re.fullmatch(b"ACCESSORY st=stable " + fields + b" applied=0", raw)
            if not m or b"ffffffff" in m.groups():
                raise ValueError(error)
    elif mode == "audio":
        if raw == b"AUDIO st=changed applied=0":
            return raw.decode("ascii")
        m = re.fullmatch(rb"AUDIO st=(stable|config|changed) cfg=" + b"/".join([_GAME_CONFIG]*5) +
                         rb" level=" + b"/".join([level]*5) + rb" applied=0", raw)
        if not m:
            raise ValueError(error)
        cfg = [int(x, 16) for x in m.groups()[1:6]]
        bits = m.groups()[6:]
        if 0xffffffff in cfg:
            raise ValueError(error)
        if m[1] == b"changed":
            # Earlier builds kept a mixed set of configuration words.
            if any(bit != b"na" for bit in bits):
                raise ValueError(error)
            return "AUDIO st=changed applied=0"
        valid = [_tlmm_gpio(v, i in (0, 1, 3)) for i, v in enumerate(cfg)]
        if valid != [b != b"na" for b in bits] or all(valid) != (m[1] == b"stable"):
            raise ValueError(error)
    elif mode == "dpsw":
        if raw == b"DPSW st=changed applied=0":
            return raw.decode("ascii")
        m = re.fullmatch(rb"DPSW st=(stable|partial) cfg11=" + word + b" cfg90=" + word + b" cfg91=" +
                         word + b" in11=" + level + b" en_latch=" + level + b" mode_latch=" + level +
                         rb" aux_latch=(normal|reverse|isolated|unknown)"
                         rb"(?: pad90=([01]) pad91=([01]))? applied=0", raw)
        if not m:
            raise ValueError(error)
        cfg = [int(x, 16) for x in m.groups()[1:4]]
        bits = m.groups()[4:7]
        valid = [_tlmm_gpio(v, i != 0) for i, v in enumerate(cfg)]
        if (0xffffffff in cfg or valid != [b != b"na" for b in bits]
                or all(valid) != (m[1] == b"stable")):
            raise ValueError(error)
        # EN_N is active low. An isolated switch does not require MODE.
        expected = b"isolated" if bits[1] == b"1" else b"unknown" if b"na" in bits[1:] else (
            b"reverse" if bits[2] == b"1" else b"normal")
        # New kernels sample input bit 0 only for the three inherited
        # input configurations. A pad voltage is not an output latch.
        if m[8] != expected or (m[9] is not None and cfg != [1, 1, 1]):
            raise ValueError(error)
    else:
        raise ValueError(error)
    return raw.decode("ascii")


def _game_report(data):
    """Mirror NxGameSwitch.h. Only stable complementary GPIO inputs give a position."""
    message = "Unexpected GAME report. Raw output withheld."
    match = len(data) <= 512 and _GAME_STATUS.fullmatch(data)
    if not match:
        raise ValueError(message)
    state, position, a, b = match.groups()[:4]
    cfg17, cfg85 = int(match[5], 16), int(match[6], 16)
    inputs = _tlmm_gpio(cfg17) and _tlmm_gpio(cfg85)
    # Older kernels reported "config" for *all* high bits, even a
    # valid TLMM-owned shared pin. Never infer a position for that case.
    legacy_inputs = not (cfg17 | cfg85) & ~0x1c3
    sentinel = 0xffffffff in (cfg17, cfg85)
    if state in (b"ok", b"equal"):
        if not inputs or b"na" in (a, b) or (state == b"equal") != (a == b):
            raise ValueError(message)
        expected = b"unknown" if a == b else b"down" if a == b"1" else b"up"
        if position != expected:
            raise ValueError(message)
    else:
        if (position, a, b) != (b"unknown", b"na", b"na"):
            raise ValueError(message)
        # A changed configuration may no longer be an input. All-ones
        # always wins over a change; invalid level data requires inputs.
        if ((state == b"invalid" and not (sentinel or inputs)) or
                (state != b"invalid" and sentinel) or (state == b"config" and legacy_inputs)):
            raise ValueError(message)
    return data.removesuffix(b"\n").decode("ascii")


def _supply_path(chgr, dcdc, usb):
    if chgr & 0x80 and dcdc & 0xfb == 0xe2 and usb & 15 == 1:
        return b"usb"
    if not chgr & 0x80 and dcdc & 0xf3 == 1 and usb & 31 in (0, 4):
        return b"battery"
    return b"unknown"


def _supply_report(data):
    """Verify all derived values without claiming USB data, PD or load current."""
    error = "Unexpected USB supply report. Raw output withheld."
    if len(data) > 220:
        raise ValueError(error)
    failure = re.fullmatch(rb"USBSUPPLY st=-([1-8]) page=([0-9a-f]{3}) reg=([0-9a-f]{2}) applied=0\n?", data)
    if failure:
        st, page, reg = int(failure[1]), int(failure[2], 16), int(failure[3], 16)
        registers = {0x701: (), 0x726: (6,), 0x727: (6,7,8,9,11,13), 0x729: (10,11,16)}
        if st in (1,8):
            ok = page == reg == 0
        elif page not in registers:
            ok = False
        elif st == 2:
            ok = reg == 0
        elif st == 5:
            ok = reg == 4
        elif st == 6:
            ok = reg in registers[page]
        else:
            ok = reg in (4,5) + registers[page] or (st == 7 and reg == 0)
        if not ok:
            raise ValueError(error)
        return data.removesuffix(b"\n").decode("ascii")
    keys = (b"chgr", b"dcdc", b"rt", b"bst", b"apsd", b"result")
    raw = b"".join(b" "+key+rb"=([0-9a-f]{2})" for key in keys)
    m = re.fullmatch(rb"USBSUPPLY st=2 path=([a-z]+)" + raw + rb" icl=([0-9a-f]{8})"
                     rb" otg=([a-z]+) apsd_port=([a-z0-9]+) icl_ma=([0-9/]+|na) applied=0\n?", data)
    if not m:
        raise ValueError(error)
    chgr, dcdc, rt, bst, apsd, result = values = tuple(int(v,16) for v in m.groups()[1:7])
    limits = bytes.fromhex(m[8].decode("ascii"))
    path = _supply_path(chgr, dcdc, rt)
    mode = (b"disabled", b"starting", b"enabled", b"stopping", b"error", b"unknown", b"unknown", b"unknown")[bst & 7]
    currents, port = b"na", b"unknown"
    if path == b"usb" and mode == b"disabled":
        if apsd & 1 and not rt & 0x80 and result & 127:
            port = (b"sdp", b"ocp", b"cdp", b"dcp", b"float", b"qc2", b"qc3")[(result & 127).bit_length()-1]
        if not rt & 0xc0 and max(limits) <= 100:
            currents = b"/".join(str(v*50).encode() for v in limits)
    if 255 in values or 255 in limits or (path,mode,port,currents) != (m[1],m[9],m[10],m[11]):
        raise ValueError(error)
    return data.removesuffix(b"\n").decode("ascii")


def _charge_report(data):
    message = "Unexpected SCPQ report. Raw output withheld."
    if len(data) > 128:
        raise ValueError(message)
    if re.fullmatch(rb"SCPQ st=-[1-8] page=(?:000|701|726|727|729) reg=(?:00|04|05|06|07|0a|0b|10)\n?", data):
        return data.removesuffix(b"\n").decode("ascii")
    match = re.fullmatch(rb"SCPQ st=2 phase=([a-z]+) path=([a-z]+) chgr=([0-9a-f]{2}) en=([0-9a-f]{2}) "
                         rb"ibat=([0-9a-f]{2}) dcdc=([0-9a-f]{2}) usb=([0-9a-f]{2})\n?", data)
    if not match:
        raise ValueError(message)
    raw = [int(part, 16) for part in match.groups()[2:]]
    chgr, _, _, dcdc, usb = raw
    phases = (b"inhibit", b"trickle", b"precharge", b"fullon", b"taper", b"termination", b"pause", b"disabled")
    phase = b"fault" if chgr & 0x38 else b"unknown" if chgr & 0x40 else phases[chgr & 7]
    path = _supply_path(chgr, dcdc, usb)
    if (not chgr & 0x80 and dcdc & 0xf3 == 1 and usb & 31 == 0x10 and 255 not in raw and
            phase == match[1] and match[2] == b"battery"):
        # bd4cf97 and earlier ignored GT_VT if all lower bits were clear.
        return data.removesuffix(b"\n").decode("ascii") + " decoded_path=unknown"
    # a3d35f4 returned unknown on a stable battery path with USBIN_UV.
    # Keep the original kernel verdict visible alongside the host reading.
    if (255 not in raw and phase == match[1] and match[2] == b"unknown" and
            path == b"battery" and usb & 31 == 4):
        return data.removesuffix(b"\n").decode("ascii") + " decoded_path=battery"
    if 255 in raw or (phase, path) != (match[1], match[2]):
        raise ValueError(message)
    return data.removesuffix(b"\n").decode("ascii")


def _charge_flags(data):
    # BOOT.MXF.2.5.1 pm_scpq_chgr_get_chgr_status(), PK. These are
    # comparator / enable status bits, not an ADC reading or proof of
    # battery bypass. Keep the original cache ABI and older path fixups.
    report = _charge_report(data)
    if not report.startswith("SCPQ st=2 "):
        return report
    fields = dict(part.split("=") for part in report.split()[1:])
    en, ibat = int(fields["en"], 16), int(fields["ibat"], 16)
    return (report + f" chg_enable={en >> 4 & 1} chg_disable={en >> 5 & 1}"
            f" zero_ibat={ibat & 1} forced_zero={ibat >> 1 & 1} pre_term={ibat >> 2 & 1}")


def _sensor_report(data):
    """Fixed names only. Never echo SUIDs, unfiltered NAME attributes or partial reports."""
    error = "Unexpected SSC metadata. Raw output withheld."
    m = len(data) <= 320 and re.fullmatch(
        rb"sensors=(offline|idle|pending|domain|registry|missing|running|ready|renew|expired|failed) sent=([0-9]|1[0-2])"
        rb" err=([0-8]) window_ms=(0|[1-9][0-9]{0,3})"
        rb"(?: done=3f present=([0-3][0-9a-f]) available=([0-3][0-9a-f])"
        rb" physical=([0-3][0-9a-f]) primary=([0-3][0-9a-f]) stream=([0-3][0-9a-f]) change=([0-3][0-9a-f])"
        rb" hlos_bad=([0-3][0-9a-f]) dri_known=([0-3][0-9a-f]) dri=([0-3][0-9a-f])"
        rb" eligible=([0-3][0-9a-f])"
        rb" models=((?:(?:stk3|lsm6|icm4|ak09|lps2|unknown),){5}(?:stk3|lsm6|icm4|ak09|lps2|unknown))"
        rb" age_ms=(0|[1-9][0-9]{0,4})(?: round=([1-9]|1[0-6]))?)?\n?", data)
    if not m:
        raise ValueError(error)
    state = m[1]
    sent, code, window = map(int, m.groups()[1:4])
    if (window > 5000 or (window and state not in (b"idle", b"renew", b"missing")) or
            (state == b"failed") != bool(code) or (state == b"ready") != bool(m[5]) or
            (state in (b"offline", b"idle", b"pending", b"domain", b"registry", b"missing") and sent) or
            (state == b"running" and not sent) or (state in (b"renew", b"expired") and sent < 6)):
        raise ValueError(error)
    if state == b"ready":
        present, available, physical, primary, stream, change = (int(v, 16) for v in m.groups()[4:10])
        incompatible, known, dri, eligible = (int(v, 16) for v in m.groups()[10:14])
        models = m[15].split(b",")
        allowed = ((b"stk3",), (b"stk3",), (b"lsm6", b"icm4"), (b"lsm6", b"icm4"), (b"ak09",), (b"lps2",))
        safe = available & physical & primary & ((change & 3) | (stream & 60))
        safe &= ~(incompatible | (known & (dri ^ 2) & 3))
        if present & 12 == 12 and models[2] != models[3]:
            safe &= ~12
        if ((available | physical | primary | stream | change | incompatible | known) & ~present or
                change & stream or dri & ~known or
                eligible & ~safe or sent != 6 + present.bit_count() or int(m[16]) >= 30000 or
                any((model != b"unknown" and not present & (1 << i)) or
                    (eligible & (1 << i) and model not in allowed[i]) for i, model in enumerate(models))):
            raise ValueError(error)
    return data.removesuffix(b"\n").decode("ascii")


def _sample_report(data):
    """Only an explicit administrator trial can populate this short-lived cache."""
    error = "Unexpected SSC sample. Raw output withheld."
    m = len(data) <= 256 and re.fullmatch(
        rb"sample=(offline|idle|pending|arming|collecting|stopping|closing|ready|expired|failed)"
        rb" kind=([0-6]) tried=([0-3][0-9a-f]) options=([0-3][0-9a-f]) window_ms=(0|[1-9][0-9]{0,3})"
        rb"(?: round=([0-9]|1[0-6]))?"
        rb" err=([0-9]) stopped=([01]) closed=([01]) uncertain=([01])"
        rb"(?: count=([1-9][0-9]?) accuracy=([1-3]) data=(0|-?[1-9][0-9]{0,8}),(0|-?[1-9][0-9]{0,8}),(0|-?[1-9][0-9]{0,8})"
        rb" axis=(na|[+-][xyz]) age_ms=(0|[1-9][0-9]{0,3}))?\n?", data)
    if not m:
        raise ValueError(error)
    state, kind = m[1], int(m[2])
    tried, options = int(m[3], 16), int(m[4], 16)
    window, epoch = int(m[5]), m[6]
    err, stopped, closed, uncertain = map(int, m.groups()[6:10])
    active = state in (b"pending", b"arming", b"collecting", b"stopping", b"closing")
    bit = (1 << (kind - 1)) if kind else 0
    if (window > 5000 or (window and not options) or tried & options or (stopped and uncertain)
            or (state in (b"offline", b"idle")) != (kind == 0)
            or (kind and (state != b"pending") != bool(tried & bit))
            or ((active or uncertain or state == b"offline") and options)
            or (epoch == b"0" and (state not in (b"offline", b"failed") or options))
            or (stopped and not closed and options)
            or (err == 9 and (state != b"failed" or not stopped or closed or uncertain))
            or (state == b"ready") != bool(m[11]) or (state == b"failed" and not err)
            or (state in (b"ready", b"expired") and (not stopped or not closed or err))
            or (state in (b"offline", b"idle", b"pending") and (stopped or closed or uncertain or err))):
        raise ValueError(error)
    if state == b"ready":
        count, quality, x, y, z = map(int, m.groups()[10:15])
        axis = m[16]
        if (count > 64 or (kind in (1, 2, 6) and (y or z))
                or (kind == 1 and not 0 <= x <= 250000000) or (kind == 2 and x not in (0, 1))
                or (kind == 6 and not 100000 <= x <= 1300000)
                or (kind in (3, 4, 5) and max(abs(x), abs(y), abs(z)) > {3:327680, 4:80000, 5:8000000}[kind])):
            raise ValueError(error)
        if axis != b"na":
            values = (x, y, z)
            index = b"xyz".index(axis[1:])
            if (kind != 3 or count < 3 or quality < 2 or abs(values[index]) < 8200
                    or (axis[:1] == b"-") != (values[index] < 0)
                    or any(abs(v) > 3900 for i, v in enumerate(values) if i != index)
                    or not 8500**2 <= x*x + y*y + z*z <= 11100**2):
                raise ValueError(error)
    return data.removesuffix(b"\n").decode("ascii")


def _fan_timing(kind, enabled, timer):
    """Recompute duty, rounded-up period and Linux curve match from captured LPG words."""
    if enabled & ~0xa6 or enabled & 6 == 6:
        return False
    if enabled & 0x86 != 0x84:
        return timer is None
    if not timer:
        return False
    duty, period, match, fields = timer
    clock, divider, value = (int(v, 16) for v in fields.split(b"/"))
    high = kind == b"130c"
    source = clock & (7 if high else 3)
    if (clock & ~(0x77 if high else 7) or divider & ~0x67 or not 1 <= source <= (4 if high else 3)):
        return False
    bits = 8 + (clock >> 4) if high else (9 if clock & 4 else 6)
    limit = (1 << bits) - 1
    rates = (0, 1024, 32768, 19200000, 76800000)
    divisor = (1, 3, 5, 6)[divider >> 5] << (divider & 7)
    ticks = limit * divisor * 10**9
    if (value > limit or int(period) != -(-ticks // rates[source])
            or int(duty) != (value * 10000 + limit // 2) // limit):
        return False
    grade = b"na"
    if (clock, divider) == ((0x24, 0x20) if high else (3, 0x22)):
        levels = (0, 204, 409, 614, 819, 1023) if high else (0, 12, 25, 38, 51, 63)
        if value in levels:
            grade = str(levels.index(value)).encode()
    return match == grade


def _fan_report(data):
    """Accept cached observations only. Neither a timer nor a voltage request is a tachometer."""
    error = "Unexpected PM8550 fan report. Raw output withheld."
    if not data or len(data) > 512:
        raise ValueError(error)
    row = data.removesuffix(b"\n")
    pin, _, tail = row.partition(b" lpg=")
    m = re.fullmatch(rb"FAN st=([a-z]+) cfg=([0-9a-f]{8}) end=([0-9a-f]{8}) level=(na|[01]) pwm_en=(na|[01]) rpm=na", pin)
    if not m:
        raise ValueError(error)
    cfg, end = int(m[2], 16), int(m[3], 16)
    if 0xffffffff in (cfg, end):
        raise ValueError(error)
    if cfg != end:
        state = b"changed"
    elif cfg & ~0x3bff or cfg & 0x1800 == 0x1000:
        state = b"unknown"
    elif cfg & 0x1800 == 0x800:
        state = b"egpio"
    elif cfg & 0x3c:
        state = b"mux"
    elif cfg & 0x200:
        state = b"output"
    elif cfg & 0x2003 != 3:
        state = b"pull"
    else:
        state = b"ok" if cfg & ~0x1800 == 0x1c3 else b"drive"
    if state != m[1] or (state == b"ok") != (m[4] != b"na"):
        raise ValueError(error)
    if row == pin and m[5] == b"na":  # Original tach-only cache
        return row.decode("ascii")
    timer, _, route = tail.partition(b" pmgpio9=")
    if re.fullmatch(rb"-[1-9] page=(000|101|1eb) reg=(00|04|05|4[12456]) duty_bp=na period_ns=na", tail):
        if m[5] != b"na":
            raise ValueError(error)
        return row.decode("ascii")
    t = re.fullmatch(rb"2 kind=(130[bc]) (?:duty_bp=na period_ns=na|duty_bp=([0-9]{1,5}) "
                     rb"period_ns=([1-9][0-9]{0,13}) timer_match=(na|[0-5])) enable=([0-9a-f]{2})"
                     rb"(?: timing=([0-9a-f]{2}/[0-9a-f]{2}/[0-9a-f]{4}))?", timer)
    if not t or bool(t[2]) != bool(t[6]):
        raise ValueError(error)
    enable = int(t[5], 16)
    if (m[5] != str(enable >> 7).encode() or
            not _fan_timing(t[1], enable, (t[2], t[3], t[4], t[6]) if t[6] else None)):
        raise ValueError(error)
    if re.fullmatch(rb"-[1-8] func1=na", route):
        return row.decode("ascii")
    gpio, _, rail = route.partition(b" l16b=")
    g = re.fullmatch(rb"2 subtype=1[0-3] ctrl=([0-9a-f]{2}(?:/[0-9a-f]{2}){6}) func1=([01]) route_match=([01])", gpio)
    if not g:
        raise ValueError(error)
    v = [int(x,16) for x in g[1].split(b"/")]
    func = (v[:2] == [1, 0] and v[3] < 128 and v[4] & 127 == 2 and v[5] <= 3 and v[6] == 128)
    if (255 in v or (g[2] == b"1") != func or (g[3] == b"1") != (func and v[4:6] == [130, 1])):
        raise ValueError(error)
    if re.fullmatch(rb"-[1-8] ldo_sub=(?!ff)[0-9a-f]{2} ready=na shared=1 applied=0", rail):
        return row.decode("ascii")
    r = re.fullmatch(rb"2 ldo_sub=([0-9a-f]{2}) status=([0-9a-f]{2}) en_ctl=([0-9a-f]{2}) "
                     rb"request_mv=([0-9]{1,4}) ready=(na|[01]) shared=1 applied=0", rail)
    if not r:
        raise ValueError(error)
    subtype, status, en = (int(x, 16) for x in r.groups()[:3])
    mv = int(r[4])
    ready = b"na" if status & 0x60 or en & 127 or (status ^ en) & 128 else str(en >> 7).encode()
    if (not (99 <= subtype <= 102 or 122 <= subtype <= 125 or 144 <= subtype <= 147 or subtype == 179)
            or 255 in (status, en) or (mv == 0 and (status | en) & 128)
            or (mv and (mv % 8 or not 1504 <= mv <= 3544)) or r[5] != ready):
        raise ValueError(error)
    return row.decode("ascii")


def _bt_report(data):
    """Verify the one-shot firmware, pin, IRQ and clock snapshot without powering Bluetooth."""
    error = "Unexpected UART14 metadata. Raw output withheld."
    if data in (b"bt: state=running radio=untouched", b"bt: state=running radio=untouched\n"):
        return data.removesuffix(b"\n").decode("ascii")
    m = len(data) <= 512 and re.fullmatch(
        rb"bt: state=done transport=([012]) files=([0-9]|[1-3][0-9]|4[0-6]) check=(-1|[0-8]) errno=([0-9]{1,3})"
        rb" radio=untouched pins=(skipped|invalid|unmapped|changed|stable)"
        rb"(?: cfg76=([0-9a-f]{8}) cfg77=([0-9a-f]{8}) cfg78=([0-9a-f]{8}) cfg79=([0-9a-f]{8}) cfg81=([0-9a-f]{8})"
        rb" egpio=([01][0-9a-f]) claimed=([01][0-9a-f]) unknown=([01][0-9a-f]))?"
        rb" irq493=(na|[0-7][0-9a-f]) gcc=(skipped|unmapped|changed|invalid|stable)"
        rb"(?: votes=([0-9a-f]{3}) off=([0-9a-f]{3}) pll=[01] dfs=([01]) update=([01]) source=(0|7372800|19200000|51200000)"
        rb"(?: cfg=([0-9a-f]{6}) hwcg=[0-3])?)?\n?", data)
    if not m:
        raise ValueError(error)
    transport, files, check, err = map(int, m.groups()[:4])
    stable = m[5] == b"stable"
    if ((check == 0) != (files == 46) or (check == -1 and files) or (not transport and check != -1)
            or (not err and (check or not transport)) or (err and m[5] != b"skipped")
            or stable != bool(m[6]) or (not stable and m[14] != b"na")
            or (m[15] == b"stable") != bool(m[16])):
        raise ValueError(error)
    if stable:
        masks = [0, 0, 0]
        for i, cfg in enumerate(int(v, 16) for v in m.groups()[5:10]):
            shared = (cfg >> 11) & 3
            if cfg == 0xffffffff:
                raise ValueError(error)
            if cfg & ~0x3bff or shared == 2 or (cfg & 0x2000 and cfg & 3 != 3):
                masks[2] |= 1 << i
            elif shared:
                masks[1 if shared == 3 else 0] |= 1 << i
        if masks != [int(v, 16) for v in m.groups()[10:13]]:
            raise ValueError(error)
    if m[15] != b"skipped":
        if (not stable or m[11] != b"00" or m[13] != b"00"
                or m[14] == b"na" or int(m[14], 16) & 0x2f != 0x20):
            raise ValueError(error)
        if m[16] and ((int(m[16],16) | int(m[17],16)) & ~0x41f or
                      (m[20] != b"0" and b"1" in (m[18], m[19]))):
            raise ValueError(error)
        # A stopped, parked clock can report its nominal crystal frequency.
        # Neither that frequency nor the control bits imply UART ownership.
        if m[21]:
            cfg = int(m[21], 16)
            # Old kernels decoded only CFG=1. Retain their unknown reads
            # for HID=0 or hardware gating, never upgrade raw evidence.
            settled = m[18] == m[19] == b"0"
            crystal = cfg in (0, 1, 0x100000, 0x100001) and settled
            if (cfg & ~0x10371f or (m[20] == b"19200000" and not crystal) or
                    (cfg == 1 and settled and m[20] != b"19200000") or
                    (m[20] in (b"7372800", b"51200000") and cfg != 0x2601)):
                raise ValueError(error)
        elif m[20] == b"19200000":
            raise ValueError(error)
    return data.removesuffix(b"\n").decode("ascii")


def _parse_ages(data):
    if data is None:
        return None
    error = "Invalid manual cache times. Raw output withheld."
    m = re.fullmatch(rb"cache=1 gen=(0|[1-9][0-9]{0,19}) age_ms=([0-9na/]+)", data)
    if not m or int(m[1]) >= 1 << 64:
        raise ValueError(error)
    fields = m[2].split(b"/")
    if len(fields) != 18 or fields[9] != b"na" or any(
            not re.fullmatch(rb"na|0|[1-9][0-9]{0,13}", item) for item in fields):
        raise ValueError(error)
    ages = tuple(None if item == b"na" else int(item) for item in fields)
    if any(ms is not None and (not int(m[1]) or ms > (2**64-1)//1000000) for ms in ages):
        raise ValueError(error)
    return int(m[1]), ages


_CACHE_CHANGED = "Manual cache changed or was busy during read. Raw output withheld."


def _same_cache(before, after):
    if (before is None) != (after is None):
        raise ValueError(_CACHE_CHANGED)
    if before is not None:
        if before[0] != after[0]:
            raise ValueError(_CACHE_CHANGED)
        deltas = []
        for old, new in zip(before[1], after[1]):
            if (old is None) != (new is None):
                raise ValueError(_CACHE_CHANGED)
            if old is not None:
                deltas.append(new-old)
        # Two identical clocks sampled at two instants. Each slot's
        # integer conversion may differ by a single millisecond.
        if deltas and (min(deltas)<0 or max(deltas)-min(deltas)>1):
            raise ValueError(_CACHE_CHANGED)


def _cache_report(data):
    """One SSH exchange. Entries can be sampled at different times."""
    error = "Unexpected cache framing. Raw output withheld."
    if len(data) > 16384 or not data.endswith(b"\n"):
        raise ValueError(error)
    lines = data[:-1].split(b"\n")
    if len(lines) != len(_CACHE_KEYS):
        raise ValueError(error)
    values = []
    for key, line in zip(_CACHE_KEYS, lines):
        parts = line.split(b"|")
        if (len(parts) != 3 or parts[0] != key.encode("ascii") or len(parts[2]) >= 512
                or parts[1] not in (b"ok", b"na") or (parts[1] == b"na" and parts[2])):
            raise ValueError(error)
        values.append(None if parts[1] == b"na" else parts[2])
    before, after = _parse_ages(values[0]), _parse_ages(values[-1])
    _same_cache(before, after)
    rows, missing, invalid = [], [], []
    for (mode, _, slot), value in zip(_CACHE_ROWS, values[1:-1]):
        # macOS sysctl -n may exit successfully with no output for an
        # unsampled slot. A reported age (including zero) still requires
        # a value, and a value still requires an age on a timed kernel.
        ms = None
        if slot and after is not None:
            ms = after[1][slot-1]
            if bool(value) != (ms is not None):
                raise ValueError(_CACHE_CHANGED)
        if not value:
            missing.append(mode)
            continue
        prefix = mode if ms is None else f"{mode} age_ms={ms}"
        try:
            if mode == "temperature":
                display = temperature_report(value)
            elif mode == "input":
                display = battery_report(value, mode)
            else:
                display = hardware_report(value, mode)
        except ValueError:
            # For a legacy or unrecognized ABI, do not print the payload.
            invalid.append(mode)
            continue
        rows.append(f"[{prefix}] {display}")
    meta = "manual_age=unknown" if after is None else f"manual_gen={after[0]}"
    summary = f"cached_only {meta} decoded={len(rows)}/{len(_CACHE_ROWS)}"
    if missing:
        rows.append("unavailable=" + ",".join(missing))
    if invalid:
        rows.append("unrecognized=" + ",".join(invalid))
    return "\n".join([summary, *rows])


def _desktop(data):
    """Report activity separately from old latency and LLCC recovery history."""
    error = "Unexpected desktop counters. Raw output withheld."
    if not data or len(data) > 2048:
        raise ValueError(error)
    row = re.compile(
        rb"nxrot v=1 service=(?P<service>[01]) open=(?P<opened>[01]) ready=(?P<ready>[01]) "
        rb"active=(?P<active>[0-2]) pitch=(?P<pitch>\d+) format=(?P<format>\d+) "
        rb"offer=(?P<offer>\d+) submit=(?P<submit>\d+) gpu=(?P<gpu>\d+) cpu=(?P<cpu>\d+) "
        rb"fail=(?P<fail>\d+) close=(?P<close>\d+) expired=(?P<expired>\d+) "
        rb"last=0x(?P<last>[a-f0-9]{1,8}) us=(?P<us>\d+) max_us=(?P<max_us>\d+)\n"
        rb"display off=(?P<off>[01]) validated=(?P<validated>\d+) copy=(?P<copy>\d+) "
        rb"blank=(?P<blank>\d+) retired=(?P<retired>\d+) transfers=(?P<transfers>\d+) err=(?P<err>-?\d+)\n"
        rb"uptime_us=(?P<uptime>\d+)\nllcc=(?P<llcc>[01]) rep=(?P<rep>\d+)"
        rb"(?:\n\[gpu zap\] stage=(?P<zap>-?\d+) init=(?P<init>-?\d+) setup=(?P<setup>-?\d+) "
        rb"auth=(?P<auth>-?\d+) secure=(?P<secure>-?\d+) irq=(?P<irq>\d+) last=(?P<irq_last>[a-f0-9]{1,8}) "
        rb"seen=(?P<seen>[a-f0-9]{1,8}) hangs=(?P<hangs>\d+) restarts=(?P<restarts>\d+) "
        rb"failed=(?P<restart_fail>\d+) board=(?P<board>\d+) step=(?P<step>\d+))?")
    wide = {"offer", "submit", "gpu", "cpu", "fail", "close", "expired", "us", "max_us", "uptime"}
    signed = {"err", "zap", "init", "setup", "auth", "secure"}
    lines = data.removesuffix(b"\n").split(b"\n")
    if len(lines) not in (8, 10):
        raise ValueError(error)

    def decode(part):
        m = row.fullmatch(b"\n".join(part))
        if not m:
            raise ValueError(error)
        out = {}
        for name, field in m.groupdict().items():
            if field is None:
                continue
            if name in ("last", "irq_last", "seen"):
                out[name] = int(field, 16)
                continue
            x = int(field)
            bits = 64 if name in wide else 32
            valid = -(1 << 31) <= x < (1 << 31) if name in signed else 0 <= x < (1 << bits)
            if not valid or str(x).encode() != field:
                raise ValueError(error)
            out[name] = x
        if "zap" in out and (not -11 <= out["zap"] <= 9 or
                             out["zap"] == 9 and any(out[k] for k in ("init", "setup", "auth", "secure"))):
            raise ValueError(error)
        return out

    half = len(lines) // 2
    a, b = decode(lines[:half]), decode(lines[half:])
    counts = ("offer", "submit", "gpu", "cpu", "fail", "expired", "close", "validated",
              "retired", "transfers", "blank", "rep")
    recovery = ""
    if "zap" in b:
        counts += ("irq", "hangs", "restarts", "restart_fail", "board")
        recovery = (f"gpu zap={b['zap']} init={b['init']} setup={b['setup']} auth={b['auth']} "
                    f"secure={b['secure']} irq={b['irq']} last=0x{b['irq_last']:x} seen=0x{b['seen']:x} "
                    f"hangs={b['hangs']} restarts={b['restarts']} restart_fail={b['restart_fail']} "
                    f"board={b['board']} step={b['step']}\n")
    delta = {k: b[k]-a[k] for k in counts}
    elapsed = b["uptime"]-a["uptime"]
    # The three sysctls are sampled independently. Never equate GPU offers
    # with completed frames or a successful transfer with visible pixels.
    if elapsed <= 0 or a["llcc"] != b["llcc"] or min(delta.values()) < 0:
        raise ValueError(error)
    mode = "transition" if a["off"] != b["off"] else ("off" if b["off"] else "on")
    timings = "updated" if delta["gpu"] else "historical" if b["gpu"] else "unobserved"
    return (f"desktop window_us={elapsed} panel={mode} service={b['service']} open={b['opened']} "
            f"ready={b['ready']} active={b['active']} transfer_status={b['err']} visible=unknown\n"
            f"totals gpu={b['gpu']} cpu={b['cpu']} failed={b['fail']} expired={b['expired']} "
            f"last_status=0x{b['last']:x} last_us={b['us']} max_us={b['max_us']} latency={timings} "
            f"llcc={b['llcc']} reprograms={b['rep']}\n{recovery}"
            "delta " + " ".join(f"{k}={v}" for k, v in delta.items()))


def _prev_desktop(data):
    """Summarize validated slot positions without exposing the kernel log."""
    message = "Unexpected previous desktop counters. Raw output withheld."
    if not data or len(data) > 16384:
        raise ValueError(message)
    rows = data.removesuffix(b"\n").split(b"\n")
    if not 1 <= len(rows) <= 64:
        raise ValueError(message)

    fmt = re.compile(
        rb"seq=(\d{1,10}) t=(\d{1,10}) off=([01]) swap=(\d{1,10})/(\d{1,10}) waits=(\d{1,10}) "
        rb"gpu=(\d{1,10})/(\d{1,10}) cpu=(\d{1,10}) fail=(\d{1,10}) "
        rb"touch=(\d{1,10})/(\d{1,10}) keys=(\d{1,10}) host=([0-6])")
    samples = []
    for line in rows:
        m = fmt.fullmatch(line)
        if not m:
            raise ValueError(message)
        v = tuple(map(int, m.groups()))
        if any(i > 0xffffffff or str(i).encode() != field for i, field in zip(v, m.groups())):
            raise ValueError(message)
        if samples and (v[0] <= samples[-1][0] or v[0]-samples[0][0] >= 64 or v[1] < samples[-1][1]):
            raise ValueError(message)
        samples.append(v)

    first, last = samples[0], samples[-1]
    host = ("idle", "queued", "running", "retryable", "stopped", "enumerated", "retained")
    states = list(dict.fromkeys(host[s[-1]] for s in samples))
    missing = last[0]-first[0]+1-len(samples)
    # No interpolation across invalid slots, sleep or a counter rollover.
    # Report inactivity only as an observation. A still picture is valid.
    active = paused = intervals = 0
    for a, b in zip(samples, samples[1:]):
        if (b[0] != a[0]+1 or b[1] <= a[1] or b[1]-a[1] > 4 or a[2] or b[2] or
                any(x > y for x, y in zip(a[3:-1], b[3:-1]))):
            continue
        intervals += 1
        if b[11] > a[11] or b[12] > a[12]:
            active += 1
            paused += int(b[4] == a[4])
    return (f"previous slots={len(samples)} seq={first[0]}..{last[0]} seconds={first[1]}..{last[1]} "
            f"missing={missing} worker_seen={','.join(states)}\n"
            f"last panel_off={last[2]} validated={last[3]} retired={last[4]} waits={last[5]} "
            f"offers={last[6]} gpu={last[7]} cpu={last[8]} gpu_failed={last[9]} "
            f"contacts={last[10]} sent={last[11]} keys={last[12]} worker={host[last[13]]}\n"
            f"awake_intervals={intervals} input_intervals={active} input_without_retire={paused}")


def _epss_report(data):
    """Only the kernel's last EPSS request and LMh samples, never a speed test."""
    message = "Unexpected EPSS snapshot. Raw output withheld."

    def check(ok):
        if not ok:
            raise ValueError(message)

    def rate(khz):
        return 0 < khz <= 4000000 and (khz == 300000 or not khz % 19200)

    def observed(khz):
        return str(khz) if khz else "na"

    check(data and len(data) < 512)
    parts = data.removesuffix(b"\n").split(b" ")
    check(len(parts) == 24)
    header = re.fullmatch(
        rb"gen=([1-9][0-9]{0,19}) age_ms=(0|[1-9][0-9]{0,19}) epss=(complete|partial) "
        rb"cpu_dc=(-?[0-9]{1,4})/(-?[0-9]{1,4})/(-?[0-9]{1,4}) "
        rb"alarm=([0-9a-f]{1,4})/([0-9a-f]{1,4})/([0-9a-f]{1,3}) writes=0", b" ".join(parts[:6]))
    check(header and int(header[1]) < 1 << 64 and int(header[2]) < 1 << 64 and int(header[9], 16) < 512)
    temps = [int(header[i]) for i in (4, 5, 6)]
    check(all(-400 <= t <= 1500 and str(t).encode() == header[i+4] for i, t in enumerate(temps)))
    alarms = [int(header[i], 16) for i in (7, 8, 9)]
    check(all(format(mask, "x").encode() == header[i+7] for i, mask in enumerate(alarms)))
    summary = [f"epss={header[3].decode()} gen={int(header[1])} cached_ms={int(header[2])} "
               f"alarm_zones={sum(m.bit_count() for m in alarms)} writes=0"]
    received = 0
    for i, (group, cores) in enumerate((("0-2", 3), ("3-6", 4), ("7", 1))):
        start = 6 + 6*i
        row = re.fullmatch(
            rb"d" + str(i).encode() + rb"=(ok|moving|off|na) levels=([0-9]{1,2}) top_khz=([0-9]{1,7}) "
            rb"voters=([0-9]) req_khz=([0-9]{1,7})/([0-9]{1,7}) lmh_khz=([0-9]{1,7})/([0-9]{1,7})",
            b" ".join(parts[start:start+6]))
        check(row and all(n == b"0" or not n.startswith(b"0") for n in row.groups()[1:]))
        status = row[1].decode()
        levels, top, voters, low, high, a, b = map(int, row.groups()[1:])
        received += status != "na"
        if status in ("off", "na"):
            check(not any((levels, top, voters, low, high, a, b)))
        else:
            check(2 <= levels <= 40 and rate(top) and voters in (1, cores) and
                  all(r <= 4000000 and not r % 19200 for r in (a, b)))
            if status == "moving":
                check(not low and not high)
            else:
                check(rate(low) and rate(high) and low <= high <= top and (voters > 1 or low == high))
        summary.append(f"cpu={group} state={status} hottest={temps[i]/10:.1f}C levels={levels} "
                       f"top_khz={observed(top)} voters={voters} req_khz={observed(low)}/{observed(high)} "
                       f"lmh_khz={observed(a)}/{observed(b)}")
    check(received and (received == 3) == (header[3] == b"complete"))
    return "\n".join(summary)


_NATIVE_FIELDS = ("native gen phase err port claims devices active pipes pending requests completed "
                  "aborted denied route_err route speed unsupported setup ports addressed isolated "
                  "selected input lost controls bitmap blocked stale keys mouse").split()
_WATCH_FIELDS = ("watch root input mode port pair rounds stop reason inputs kbd_reports mouse_reports").split()
_WATCH_CAUSE = ("ok", "cancel", "expired", "link", "event", "supply", "change", "pair", "clock",
                "idle", "host", "thermal", "sensor")
_NATIVE_PHASE = ("idle", "reserved", "root", "family", "classes", "power", "controller", "port",
                 "reset", "serving", "retired")
_NATIVE_ERROR = {
    1: "root-not-established", 2: "attach-worker", 3: "usb-family-abi", 4: "class-prepare",
    5: "class-register", 6: "platform", 7: "provider", 8: "provider-start", 9: "provider-power",
    10: "controller-properties", 11: "controller-attach", 12: "completion-worker",
    13: "controller-start", 14: "controller-power", 15: "root-port-power", 16: "root-port-reset",
    21: "root-released", 22: "completion-gate", 23: "root-port-gone", 24: "retire", 25: "object-count",
}


def _usb_hid(data):
    """Correlate kernel transfers with the OS subtree. Never infer what was typed."""
    error = "Inconsistent USB HID counters. Raw output withheld."

    def check(ok):
        if not ok:
            raise ValueError(error)

    def number(v):
        check(re.fullmatch(rb"0|[1-9][0-9]{0,9}", v) and int(v) <= 0xffffffff)
        return int(v)

    def row(text, fields, states):
        parts = text.split(b" ")
        check(len(parts) == len(fields))
        values = {}
        for name, part in zip(fields, parts):
            k, sep, v = part.partition(b"=")
            check(k == name.encode() and sep)
            if name == fields[0]:
                check(v in states)
                values[name] = v.decode("ascii")
            elif name in ("route", "setup"):
                check(len(v) == (8 if name == "route" else 4) and re.fullmatch(rb"[0-9a-f]+", v))
                # Never echo a routing word or a control transfer.
                values[name] = int(v, 16)
            else:
                values[name] = number(v)
        return values

    def snapshot(head, tail):
        n = row(head, _NATIVE_FIELDS, (b"idle", b"running", b"closed", b"failed"))
        check(n["phase"] < len(_NATIVE_PHASE) and n["port"] <= 1 and n["pending"] <= 32 and
              n["claims"] >= n["devices"] >= n["active"] and n["active"] <= 5 and
              n["requests"] == n["completed"] + n["pending"] and
              n["ports"] <= 30 and n["selected"] <= n["addressed"] and n["input"] <= 8)
        if n["native"] == "idle":
            check(not any(n[k] for k in _NATIVE_FIELDS[1:]))
        else:
            check(n["gen"] >= 2 and n["phase"] and (n["native"] == "failed") == bool(n["err"]))
        if tail == b"watch=off":
            return n, dict(watch="off", root=0, input=0, mode=0, rounds=0, inputs=0, stop=0, reason=0)
        w = row(tail, _WATCH_FIELDS, (b"armed", b"live", b"port", b"input", b"closed", b"lost", b"expired"))
        check(w["root"] >= 2 and w["input"] and 1 <= w["mode"] <= 8 and
              w["port"] == w["root"] + w["rounds"] and w["pair"] == w["input"] + w["rounds"] and
              w["stop"] <= 1 and w["reason"] < len(_WATCH_CAUSE) and w["inputs"] <= 8)
        if w["watch"] == "armed":
            check(not any(w[key] for key in ("rounds", "inputs", "kbd_reports", "mouse_reports")))
        return n, w

    check(data and len(data) <= 2200)
    rows = data.removesuffix(b"\n").split(b"\n")
    check(len(rows) == 5)
    first, before = snapshot(rows[0], rows[1])
    last, after = snapshot(rows[3], rows[4])
    values = [number(v) for v in rows[2].split(b" ")]
    check(len(values) == 5 and max(values) <= 65535)
    controllers, ports, devices, interfaces, hid = values
    check(first["gen"] == last["gen"] and
          all(before[k] == after[k] for k in ("root", "input", "mode")) and
          before["rounds"] <= after["rounds"] and
          all(first[k] <= last[k] for k in ("requests", "completed", "devices", "addressed", "isolated",
                                             "selected", "lost", "keys", "mouse")))
    live = ("live", "port", "input")
    paired = all(n["native"] == "running" and n["phase"] == 9 and n["gen"] == w["root"] and
                 w["watch"] in live and w["mode"] in (1, 3, 4, 7) and not (w["stop"] or w["reason"])
                 for n, w in ((first, before), (last, after)))
    stable = (paired and before["rounds"] >= 2 and
              all(first[k] == last[k] for k in ("devices", "active", "addressed", "selected", "input", "lost"))
              and first["input"] == before["inputs"] == after["inputs"])
    matched = (stable and controllers == ports == last["port"] == 1 and 2 <= devices == last["active"] <= 5
               and interfaces >= 2 and hid > 0 and last["selected"] > 0 and last["input"] > 0)
    if last["err"]:
        status = _NATIVE_ERROR.get(last["err"], "controller-error")
    elif last["native"] != "running":
        status = last["native"]
    elif not paired:
        status = "awaiting-live-session"
    elif not stable:
        status = "changing"
    elif not last["input"]:
        status = "no-input-interface"
    elif not matched:
        status = "check-hid-binding"
    else:
        status = "hid-bound"
    keys = last["keys"] - first["keys"] if matched else "na"
    mouse = last["mouse"] - first["mouse"] if matched else "na"
    return "\n".join((
        f"native={last['native']} gen={last['gen']} phase={_NATIVE_PHASE[last['phase']]} "
        f"err={last['err']} result={status}",
        f"watch={after['watch']} mode={after['mode']} rounds={after['rounds']} stop={after['stop']} "
        f"reason={_WATCH_CAUSE[after['reason']]}",
        f"registry controllers={controllers} ports={ports} devices={devices} interfaces={interfaces} hid={hid}",
        f"usb active={last['active']} input={last['input']} isolated={last['isolated']} "
        f"blocked={last['blocked']} lost={last['lost']} route_errors={last['route_err']} "
        f"pending={last['pending']} rejected={last['denied']} unsupported={last['unsupported']}",
        f"reports keyboard={last['keys']} mouse={last['mouse']} keyboard_delta={keys} mouse_delta={mouse}",
    ))


def _usb_contact_agrees(fields, status):
    """Mirror nx_qmp::Contact::matches for a cached connection, not a grant."""
    raw = [fields.get(key, b"") for key in (b"misc", b"sm", b"sink", b"src")]
    if any(not re.fullmatch(rb"[0-9a-f]{2}", value) for value in raw):
        return False
    misc, sm, sink, src = (int(value, 16) for value in raw)
    # PM8550B MISC[7] is observed even on normal attached ports. Bit 2
    # means VCONN_OC. Never require VSAFE5V for passive sink observations.
    source = bool(status & (1 << 20))
    if ((misc & 0x3d) != 0x29 or not sm or sm & 0xc0 or
            bool(misc & 2) != (fields.get(b"cc") == b"cc2") or
            bool(misc & 64) != source):
        return False
    if source:
        return not sink and (src & ~0x20) in (4, 8)
    mode = (status >> 16) & 7
    return (not src and sink in (2, 4, 8) and (mode != 4 or sink == 4) and
            (mode != 5 or sink == 2))


_UCSI_STEPS = ("none", "check", "wait-check", "get", "wait-get", "read", "wait-read",
               "ack", "wait-ack", "verify", "wait-verify", "notify", "wait-notify",
               "notify-read", "wait-notify-read", "notify-ack", "wait-notify-ack",
               "notify-verify", "wait-notify-verify")
_UCSI_TRACE = re.compile(
    rb"step=([0-9]|1[0-8]) elapsed_ms=(0|[1-9][0-9]{0,9}) cci=[0-9a-f]{8} "
    rb"get_rx=[01] ack_rx=[01] reads=(0|[1-9][0-9]{0,9}) notify=(0|[1-9][0-9]{0,9}) "
    rb"bell_type=[0-9a-f]{8} bell_cci=[0-9a-f]{8}")


def _usb_link(data):
    """One passive SSH exchange. Never turn a stored status word into a grant."""
    error = "Inconsistent USB observation. Raw output withheld."
    if not data or len(data) > 2304:
        raise ValueError(error)
    lines = data.removesuffix(b"\n").split(b"\n")
    if len(lines) != 17 or lines[:4] != lines[11:15] or any(
            not re.fullmatch(rb"[0-4]", v) for v in lines[:4]):
        raise ValueError(error)
    pdc, adsp, glink, gate = map(int, lines[:4])
    before, after = _parse_ages(lines[4]), _parse_ages(lines[15])
    _same_cache(before, after)
    age = after[1][1]  # NX_PORT_READ=2
    if bool(lines[6]) != (age is not None):
        raise ValueError(error)
    rows = []
    for name, line in zip(("AppleUSBXHCI", "IOUSBHostController", "IOUSBHostDevice", "IOUSBHostInterface"),
                          lines[7:11]):
        m = re.fullmatch(name.encode() + rb" (0|[1-9][0-9]{0,4})", line)
        if not m:
            raise ValueError(error)
        rows.append(int(m[1]))

    def reply(line):
        m = re.fullmatch(rb"ucsi=(offline|idle|pending|running|ready|expired|failed) "
                         rb"gen=(0|[1-9][0-9]{0,9}) version=(0000|0110|0120) "
                         rb"(?:err=([0-7])|status=([0-9a-f]{8}) age_ms=(0|[1-9][0-9]{0,3})) "
                         rb"window_ms=(0|[1-9][0-9]{0,3})(?: (step=.{1,180}?))?( diagnostic=1)?", line)
        if (not m or int(m[2]) > 0xffffffff or int(m[7]) > (1000 if m[9] else 5000) or
                (m[1] == b"ready") != bool(m[5]) or
                (m[1] == b"failed") != bool(m[4] and m[4] != b"0") or
                (m[5] and (m[3] == b"0000" or not int(m[2]) or int(m[6]) >= 4000))):
            raise ValueError(error)
        if m[8]:
            trace = _UCSI_TRACE.fullmatch(m[8])
            if m[1] != b"failed" or not trace or any(int(n) > 0xffffffff for n in trace.groups()):
                raise ValueError(error)
        return m.groups()

    a, b = reply(lines[5]), reply(lines[16])
    if a[:5] != b[:5] or a[7:] != b[7:] or (b[5] and int(a[5]) > int(b[5])):
        raise ValueError(error)
    phase, gen, version, err, word, reply_age, _, trace, diagnostic = b
    result = [f"stages pdc={pdc} adsp={adsp} glink={glink} ucsi={gate}",
              f"connector={phase.decode()} gen={int(gen)} diagnostic={int(bool(diagnostic))}"]
    if phase == b"failed":
        detail = "trace=unavailable"
        if trace:
            step = int(_UCSI_TRACE.fullmatch(trace)[1])
            detail = f"stage={_UCSI_STEPS[step]} {trace.decode('ascii')}"
        result.append(f"version={version.decode()} err={int(err)} {detail}")
    data_role = "unknown"
    if age is None:
        result.append("typec=unsampled")
    else:
        # Accept older headers too, but never join them by status word alone.
        row = lines[6]
        if len(row) >= 512 or not re.fullmatch(rb"typec st=(?:2|-[1-9])(?: [a-z0-9_]+=[a-z0-9_./+-]+)+", row):
            raise ValueError(error)
        parts = [x.split(b"=", 1) for x in row.split()[1:]]
        fields = dict(parts)
        if len(fields) != len(parts):
            raise ValueError(error)
        result.append(f"typec_cache_ms={age} st={int(fields[b'st'])}")
        if fields[b"st"] == b"2":
            for k, options in ((b"attached", (b"yes",b"no",b"unknown")),
                               (b"cc", (b"cc1",b"cc2",b"none",b"unknown")),
                               (b"power", (b"sink",b"source",b"none",b"unknown")),
                               (b"vbus", (b"present",b"absent",b"error",b"unknown")),
                               (b"data", (b"host",b"device",b"none",b"unknown")),
                               (b"in11", (b"0",b"1",b"na")), (b"cc_match", (b"0",b"1",b"na"))):
                if fields.get(k) not in options:
                    raise ValueError(error)
            result[-1] += " cached_cc=%s cached_power=%s cached_vbus=%s" % (
                fields[b"cc"].decode(),fields[b"power"].decode(),fields[b"vbus"].decode())
            if (pdc == 2 and (adsp,glink,gate) == (3,3,3) and word and not diagnostic and
                    age < 1000 and age <= int(reply_age)+1 and fields.get(b"ucsi_gen") == gen and
                    fields.get(b"ucsi") == b"1/"+word and fields[b"attached"] == b"yes" and
                    fields[b"vbus"] == b"present" and fields[b"cc_match"] == b"1" and
                    (fields[b"cc"],fields[b"in11"]) in ((b"cc1",b"0"),(b"cc2",b"1")) and
                    not fields.keys() & {b"vconn_oc", b"spmi", b"apid", b"ppid", b"reg", b"mismatch", b"untrusted"}
                    and fields.get(b"model") == b"5147" and fields.get(b"kind") == b"02ae"):
                status = int(word, 16)
                source, mode, partner = bool(status & (1 << 20)), (status >> 16) & 7, status >> 29
                direction = b"source" if source else b"sink"
                if (status & (1 << 19) and status & (1 << 21) and
                        1 <= mode <= 5 and fields[b"power"] == direction and _usb_contact_agrees(fields, status)):
                    # The NX729J PPM can retain change bits across independent
                    # completed GETs. Expose the *reported partner* separately.
                    # No status bits are cleared and no role is synthesized.
                    changes = status & 0xffff
                    if (changes == 0x5a44 and status >> 16 in (0x202b, 0x402b) and
                            fields[b"data"] == b"unknown" and fields.get(b"dp") == b"inactive" and
                            fields.get(b"path") == b"blocked"):
                        peer = "dfp" if partner == 1 else "ufp"
                        result.append(f"reported_partner={peer} changes={changes:04x} routing=blocked")
                    if not changes & 0xc980:
                        if partner == 1 and (not source or mode == 3) and fields[b"data"] == b"device":
                            data_role = "device"
                        if partner in (2,4) and (source or mode == 3) and fields[b"data"] == b"host":
                            data_role = "host"
            names = (b"path", b"gate", b"usb2", b"usb3")
            if any(name in fields for name in names):
                path, why, hs, ss = (fields.get(name) for name in names)
                if path == b"blocked":
                    if (why not in (b"pending", b"ucsi", b"changed", b"no-usb", b"partner", b"power",
                                    b"pan", b"pan-ack", b"alt", b"order", b"mux", b"pmic", b"direction", b"cc")
                            or hs != b"0" or ss != b"0"):
                        raise ValueError(error)
                    result.append("cached_path=blocked gate=" + why.decode())
                elif (path not in (b"device", b"pd-host", b"source-host") or why not in (b"ok", b"usb2-only") or
                      hs != b"1" or ss not in (b"0", b"1")):
                    raise ValueError(error)
                elif why == b"usb2-only" and (ss != b"0" or fields.get(b"dp") != b"inactive"):
                    raise ValueError(error)
                elif data_role == "unknown":
                    result.append("path_candidate=unverified")
                else:
                    expected = b"device" if data_role == "device" else b"source-host" if source else b"pd-host"
                    if path != expected or status & 0x1004:
                        raise ValueError(error)
                    if why == b"usb2-only":
                        # No alternate-mode event. Only the D+/D- candidate
                        # exists. Never infer a QMP or DP lane assignment.
                        if status & ((1 << 22) | 0xffff):
                            raise ValueError(error)
                    elif ss == b"0" and (data_role != "host" or mode != 3 or not status & (1 << 22)):
                        raise ValueError(error)
                    result.append(f"path_candidate={path.decode()} usb2=1 usb3={int(ss)}")
    result += [f"matched_data_role={data_role}",
               "registered xhci=%d controllers=%d devices=%d interfaces=%d" % tuple(rows)]
    return "\n".join(result)


def _host_rails(data):
    """Last completed host audit. No sampling, enabling or admission decision."""
    error = "Invalid cached USB supply report. Raw output withheld."
    if re.fullmatch(rb"supplies=(none|busy)\n?", data):
        return data.removesuffix(b"\n").decode("ascii")
    tags = (b"s6g", b"l15b", b"l1e", b"l3e", b"l5b", b"l3f")
    pages = (0x6aa, 0x1cf, 0x4c1, 0x4c3, 0x1c5, 0x5c3)
    unit = rb"=([0-9a-f]{4})/([0-9a-f]{8})/([0-9a-f]{2})/(0|[1-9][0-9]{0,4})/(0|[1-9][0-9]{0,4})"
    m = re.fullmatch(rb"supplies=cached gen=([1-9][0-9]{0,9}) input=([1-9][0-9]{0,9})"
                     rb" rail=(2|-[1-9]) page=([0-9a-f]{3}) verified_step=([01])" +
                     b"".join(b" " + tag + unit for tag in tags) + rb"\n?", data)
    if not m or max(int(m[1]), int(m[2])) >= 1 << 31:
        raise ValueError(error)
    state, page, verified = int(m[3]), int(m[4], 16), int(m[5])
    if page not in (0, *pages) or (not page) != (state in (2, -1)):
        raise ValueError(error)
    rows = []
    for j in range(6, 36, 5):
        kind, flags, enabled = (int(m[k], 16) for k in range(j, j+3))
        req, valid = int(m[j+3]), int(m[j+4])
        if max(req, valid) > 65535:
            raise ValueError(error)
        rows.append((kind, flags, enabled, req, valid))
    full = state in (2, -8, -9) or any(v[3] or v[4] for v in rows)
    if not full and verified:
        raise ValueError(error)
    if full:
        failure = None
        for i, (kind, flags, enabled, req, valid) in enumerate(rows):
            if i == 5 and not any(rows[i]):
                if page == pages[i]:
                    raise ValueError(error)
                continue
            code = kind & 255
            if i == 4:
                kind_ok = kind >> 8 == 4 and (99 <= code <= 102 or 122 <= code <= 125 or
                                               144 <= code <= 147 or code == 179)
            else:
                kind_ok = kind == (0x1c11, 0x04ae, 0x04ad, 0x04ad, 0, 0x04ad)[i]
            status = flags.to_bytes(4, "little")
            buck = i == 0 and set(status) <= {0x87, 0x8f}
            if (not kind_ok or enabled != 0x80 or any(x & 0xe0 != 0x80 for x in status)
                    or (not buck and len(set(status)) != 1)):
                raise ValueError(error)
            step = buck and req == 1860 and valid in (1856, 1864)
            if i == 0 and verified != int(step):
                raise ValueError(error)
            in_range = not (valid & 7) and (1800 <= valid <= 2000, valid == 1800,
                       880 <= valid <= 912, valid == 1200, valid == 3104, 880 <= valid <= 912)[i]
            if failure is None:
                if req != valid and not step:
                    failure = (-9, pages[i])
                elif not in_range:
                    failure = (-8, pages[i])
        # A previous handoff step changed, or DP specifically requires 912 mV.
        if state == -7 and page == pages[0] and failure is None:
            pass
        elif state == -8 and page == pages[5] and failure is None and rows[5][4] != 912:
            pass
        elif (failure or (2, 0)) != (state, page):
            raise ValueError(error)
    return data.removesuffix(b"\n").decode("ascii")


def _dock_report(data):
    """Pair one passive display audit with the measurements it actually used."""
    error = "No consistent, fresh display audit and USB supply pair. Raw output withheld."
    if not data or len(data) > 2200:
        raise ValueError(error)
    rows = data.removesuffix(b"\n").split(b"\n")
    if len(rows) != 7 or rows[0] != rows[6]:
        raise ValueError(error)
    audit = re.fullmatch(
        rb"audit=(observed|blocked) gen=([1-9][0-9]{0,9}) input=([1-9][0-9]{0,9})"
        rb" step=(rails|dock|handoff) rail=(2|-[1-9]) page=([0-9a-f]{3})"
        rb" phy=(0|[1-9][0-9]{0,9}) err=(0|[1-9][0-9]{0,9})"
        rb" reg=[0-9a-f]{8} value=[0-9a-f]{8} writes=0 dma=0 display=(unknown|cc1|cc2)", rows[0])
    if not audit or any(int(audit[k]) >= 1 << 32 for k in (7, 8)):
        raise ValueError(error)
    if audit[1] == b"observed" and (
            (audit[4], audit[5], audit[7], audit[8]) != (b"handoff", b"2", b"3", b"0") or
            audit[9] == b"unknown"):
        raise ValueError(error)
    if audit[5] != b"2" and (audit[4] != b"rails" or audit[1] != b"blocked"):
        raise ValueError(error)
    gen, pair = int(audit[2]), int(audit[3])
    supply = _host_rails(rows[3])
    prefix = f"supplies=cached gen={gen} input={pair} rail={int(audit[5])} page={audit[6].decode()} "
    if gen < 3 or not supply.startswith(prefix):
        raise ValueError(error)

    def read(pd, usb):
        # nxpd_contract requires a fresh port, matching contract generation,
        # no pending PAN ACK and a non-diagnostic UCSI reading. Never infer
        # the measured voltage or negotiated current from the RDO.
        port = re.fullmatch(
            rb"pd_cache=ready gen=([1-9][0-9]{0,9}) version=01[12]0 status=406b0000"
            rb" age_ms=([1-9][0-9]{0,3}) rdo=([a-f0-9]{8}) bc=[0-3]"
            rb" cap_gen=([1-9][0-9]{0,9}) attributes=[0-9a-f]{8} ports=1 features=[0-9a-f]{4}"
            rb" am_count=(0|[1-9][0-9]{0,2}) bc_ver=[0-9a-f]{4} pd_ver=[0-9a-f]{4} typec_ver=[0-9a-f]{4}", pd)
        if (not port or int(port[1]) != gen or int(port[3], 16) == 0 or int(port[4]) > gen or
                int(port[5]) > 255 or int(port[2]) >= 4000):
            raise ValueError(error)
        line = battery_report(usb, "input")
        if not line.startswith(f"usb_input=ready gen={pair} "):
            raise ValueError(error)
        reading = dict(item.split("=") for item in line.split())
        uv, ua, age = (int(reading[k]) for k in ("uv", "ua", "age_ms"))
        if not 4500000 <= uv <= 9500000 or ua < 0 or age >= int(port[2]):
            raise ValueError(error)
        return re.sub(rb" age_ms=[0-9]+", b"", pd), uv, ua, int(port[2]), age

    first, last = read(rows[1], rows[2]), read(rows[5], rows[4])
    # PD read precedes USBIN in the first half, and follows it in the
    # second. The outer elapsed interval must cover the inner interval.
    if first[:3] != last[:3] or not 0 <= last[4] - first[4] <= last[3] - first[3]:
        raise ValueError(error)
    uv, ua = last[1:3]
    band = "low" if uv < 4750000 else "high" if uv > 5250000 else "in-range"
    return (rows[0].decode("ascii") + "\n" + supply + "\n" +
            f"pair=matched uv={uv} ua={ua} port_ms={last[3]} input_ms={last[4]} "
            f"hid_voltage={band} authority=none")


def _usb_rails(data):
    """Cached regulator selectors only. No claim about present voltage or ownership."""
    error = "Invalid pre-claim USB rail snapshot. Raw output withheld."
    rail = rb"([0-9a-f]{4})/([0-9a-f]{2})/([0-9a-f]{2})/(0|[1-9][0-9]{0,4})/(0|[1-9][0-9]{0,4})"
    m = re.fullmatch(rb"rails=preclaim st=(2|-[1-9]) page=(000|1cf|6aa) l15b=" + rail +
                     rb" s6g=" + rail + rb" applied=0"
                     rb"(?: change=(layout|route|status|vset|valid|both) previous=([0-9a-f]{2}))?\n?", data)
    if not m:
        raise ValueError(error)
    state, page = int(m[1]), int(m[2], 16)
    if (page == 0) != (state in (2, -1)):
        raise ValueError(error)
    if m[13]:
        if state != -7:
            raise ValueError(error)
        previous = int(m[14], 16)
        if m[13] == b"status":
            kind = 8 if page == 0x6aa else 3
            expected = 0x1c11 if page == 0x6aa else 0x04ae
            current = int(m[kind+1], 16)
            if (int(m[kind], 16) != expected or int(m[kind+2], 16) != 0x80 or previous == current or
                    previous & 0xe0 != 0x80 or current & 0xe0 != 0x80):
                raise ValueError(error)
        elif previous:
            raise ValueError(error)
        if m[13] in (b"vset", b"valid", b"both"):
            for i, expected in ((8, 0x1c11), (3, 0x04ae)):
                if int(m[i], 16) != expected or int(m[i+1], 16) & 0xe0 != 0x80 or int(m[i+2], 16) != 0x80:
                    raise ValueError(error)
    # The driver copies both selector pairs only after the second
    # stable pass, then checks the parent before checking the child.
    failure = None
    for idx, kind, ppid in ((8, 0x1c11, 0x6aa), (3, 0x04ae, 0x1cf)):
        code, status, enable = (int(m[i], 16) for i in range(idx, idx+3))
        requested, valid = int(m[idx+3]), int(m[idx+4])
        if max(requested, valid) > 65535:
            raise ValueError(error)
        if -7 <= state <= -1:
            if requested or valid or (state in (-1, -2) and (code or status or enable)):
                raise ValueError(error)
            continue
        if code != kind or status & 0xe0 != 0x80 or enable != 0x80:
            raise ValueError(error)
        in_range = valid == 1800 if ppid == 0x1cf else 1800 <= valid <= 2000 and valid % 8 == 0
        if failure is None:
            if requested != valid:
                failure = (-9, ppid)
            elif not in_range:
                failure = (-8, ppid)
    if (state in (2, -8, -9)) and (failure or (2, 0)) != (state, page):
        raise ValueError(error)
    return data.removesuffix(b"\n").decode("ascii") + "\nselectors=" + (
        "stable" if state == 2 else "unverified") + " ownership=unknown"


def _io_preview(data):
    """Decode the read-only RPMh preview, including the original mask-only ABI."""
    error = "Unexpected USB/DP resource preview. Raw output withheld."
    if not data or len(data) > 384:
        raise ValueError(error)
    lines = data.removesuffix(b"\n").split(b"\n")
    corner = rb"(-1|[1-9]|1[0-5])"
    header = re.fullmatch(
        rb"io=preview vrm=([0-3][0-9a-f]) bcm=([0-7][0-9a-f]) xo=([01]) mx=" + corner +
        rb" cx=" + corner + rb" mmcx=" + b"/".join([corner]*4) +
        rb" baseline=unknown applied=0(?: vrm_check=([0-7]{6})"
        rb"(?: l15b_first=((?:ldo|smp|bob)[a-z][1-9][0-9]?|clka[1-46-8]|cross|other)@([0-9a-f])"
        rb"(?: l15b_aux=(na|[0-9a-f:/-]{7,16}/(?:opaque|shared|equal|diff)))?)?)?", lines[0])
    if not header:
        raise ValueError(error)
    vrm, bcm = (int(header[i], 16) for i in (1, 2))
    levels = [int(header[i]) for i in range(6, 10)]
    if any(a == -1 or a > b for a, b in zip(levels, levels[1:]) if b != -1):
        raise ValueError(error)
    checks = header[10]
    if header[11]:
        rail_ids = (b"ldoe1", b"ldoe3", b"ldob15", b"ldob5", b"ldof3", b"ldob16")
        if (checks[2] != ord("5") or header[11] == b"ldob15" or
                (header[11] in rail_ids and checks[rail_ids.index(header[11])] == ord("0"))):
            raise ValueError(error)
    aux = header[13]
    if aux:
        if header[11] == b"cross" or header[12] != b"0":
            raise ValueError(error)
        if aux != b"na":
            entry = rb"(0|[1-9][0-9]{0,4}):([0-9a-f-])"
            meta = re.fullmatch(entry + b"/" + entry + rb"/(opaque|shared|equal|diff)", aux)
            if not meta:
                raise ValueError(error)
            a, b = int(meta[1]), int(meta[3])
            if any(length > 65535 or (length < 4) != (kind == b"-")
                   for length, kind in ((a, meta[2]), (b, meta[4]))):
                raise ValueError(error)
            # Only compare entire records up to eight bytes. Identical
            # offsets in the same table do not need a byte comparison.
            if min(a, b) < 4:
                allowed = (b"opaque",)
            elif a != b:
                allowed = (b"diff",)
            elif a > 8:
                allowed = (b"opaque", b"shared") if meta[2] == meta[4] else (b"opaque",)
            elif meta[2] != meta[4]:
                allowed = (b"diff",)
            else:
                allowed = (b"diff", b"shared", b"equal")
            if meta[5] not in allowed:
                raise ValueError(error)
    labels = ("ok", "missing", "table", "route", "duplicate", "alias", "short", "kind")
    failures = []
    for i, rail in enumerate(("L1E", "L3E", "L15B", "L5B", "L3F", "L16B")):
        passed = bool(vrm & (1 << i))
        if checks and (checks[i] == ord("0")) != passed:
            raise ValueError(error)
        if not passed:
            failures.append(rail + "=" + (labels[checks[i]-48] if checks else "unresolved"))
    if len(lines) != (2 if bcm == 0x7f else 1):
        raise ValueError(error)
    if bcm == 0x7f:
        rows = lines[1].split(b" ")
        names = (b"SN2", b"SN0", b"SH1", b"SH0", b"MC0", b"ACV", b"CN0")
        if len(rows) != len(names):
            raise ValueError(error)
        field = rb"(0|[1-9][0-9]{0,4})"
        fixed = {b"ACV": (0,8,0,8), b"SH1": (0,1,0,1), b"CN0": (1,1,1,1)}
        for name, row in zip(names, rows):
            match = re.fullmatch(name + b"@" + field + b"=" + field + b"/" + field + b"," +
                                 field + b"/" + field, row)
            if not match:
                raise ValueError(error)
            vcd, x, y, sx, sy = map(int, match.groups())
            if (vcd > 255 or max(x,y,sx,sy) > 16383 or x > sx or y > sy or
                    (name in fixed and fixed[name] != (x,y,sx,sy)) or
                    (name not in fixed and not min(x,y,sx,sy))):
                raise ValueError(error)
    # Rail metadata is not the state of a regulator. No fallback to probing.
    suffix = (" ".join(failures) or "all-checked") + " (metadata only, power unknown)"
    return b"\n".join(lines).decode("ascii") + "\nrail_checks " + suffix


def _load_report(data):
    """Validate the one-shot receipt cache. A receipt never implies DSP READY."""
    error = "Unexpected ADSP load report. Raw output withheld."
    if len(data) > 192:
        raise ValueError(error)
    if re.fullmatch(rb"load v=2 mode=[012] receipt=none\n?", data):
        return data.removesuffix(b"\n").decode("ascii")
    m = re.fullmatch(
        rb"load v=2 mode=([12]) receipt=(0|-[1-9]|-1[0-8]) phase=([0-5]) why=([0-8])"
        rb" line=(0|37|261|518) flags=([0-9a-f]|[1-7][0-9a-f]) masked=(0|61|65)"
        rb" reads=([0-3]) wrote=([01]) base=([0-9]{1,10}) posted=([01])"
        rb" irq=([0-9]{1,10}) aop=([0-9]{1,10}) empty=([0-9]{1,10})"
        rb" gate=(pass|stop) post=([0-9a-f]|[1-7][0-9a-f]) delta=([0-7])\n?", data)
    if not m:
        raise ValueError(error)
    mode, rc, phase, why, line, flags, masked, reads, wrote, base, posted, irq, aop, empty = (
        int(v, 16 if i in (5, 6) else 10) for i, v in enumerate(m.groups()[:14]))
    if m[15] == b"pass" and (rc or m[16] != b"63" or (not wrote and m[17] != b"0")):
        raise ValueError(error)
    if max(base, irq, aop, empty) > 0xffffffff or (wrote and reads < 2):
        raise ValueError(error)
    if rc == 0:
        if (phase, why, line, flags) != (5, 0, 261, 0x63) or masked not in (0x61, 0x65) or not aop or not irq:
            raise ValueError(error)
        if masked == 0x61 and (irq != aop or empty):
            raise ValueError(error)
        if wrote:
            if reads != 3:
                raise ValueError(error)
        elif (reads != 2 or masked != 0x61 or base > aop or
              (base == aop and not (mode == 2 and posted))):
            raise ValueError(error)
    return data.removesuffix(b"\n").decode("ascii")


def _sensor_link(data):
    """Distinguish domain state from advertised services and the gated SSC client."""
    error = "Inconsistent ADSP service snapshot. Raw output withheld."
    lines = data.removesuffix(b"\n").split(b"\n")
    if len(data) > 1400 or len(lines) not in (4, 6):
        raise ValueError(error)
    count = (len(lines) - 2) // 2
    first, second = lines[:count], lines[-count:]
    # BootDiagExport copies a 95-byte service list without an atomic
    # router lock. Do not infer absence from truncation or changed links.
    def router(rows):
        match = re.fullmatch(
            rb"qrtr: st=(-1|[0-3]) rx=([0-9]+) data=([0-9]+) bad=([0-9]+) tx=([0-9]+) ref=([0-9]+)"
            rb" req=([0-9]+) ans=([0-9]+) node=(-1|[0-9]+) svc=([0-9]+) up=([0-9]+) dn=([0-9]+)"
            rb" unrt=([0-9]+) last=[0-9a-f]{1,8}", rows[0])
        if not match or any(len(v) > 10 or int(v) > 2147483647 for v in match.groups()):
            raise ValueError(error)
        nums = tuple(map(int, match.groups()))
        state, rx, received, bad, tx, refused, requests, answers, node, n, up, down, _ = nums
        if n > 32 or bool(n) != (len(rows) == 2) or (state == 3 and node <= 0):
            raise ValueError(error)
        items = []
        complete = n < 32
        if n:
            line = rows[1]
            raw = line.removeprefix(b"qrtr-svc: ")
            if raw == line or len(raw) > 95 or not re.fullmatch(rb"[0-9a-f: ]+", raw):
                raise ValueError(error)
            tokens = raw.split(b" ")
            if len(tokens) > n:
                raise ValueError(error)
            complete = complete and len(raw) < 95 and len(tokens) == n
            for i, token in enumerate(tokens):
                if not re.fullmatch(rb"[0-9a-f]{1,8}:[0-9a-f]{1,8}", token):
                    if len(raw) == 95 and i == len(tokens)-1:
                        break
                    raise ValueError(error)
                items.append(tuple(int(v, 16) for v in token.split(b":")))
        key = state, node, n, up, down, tuple(items), complete
        return key, (rx, received, bad, tx, refused, requests, answers, nums[-1])
    left, counters = router(first)
    right, later = router(second)
    if left != right or first[1:] != second[1:] or any(b < a for a, b in zip(counters, later)):
        raise ValueError(error)
    state, _, n, _, _, items, complete = left
    slot = rb"(idle|pending|waiting|up|down|early-down|uninitialized|failed|expired)"
    d = re.fullmatch(rb"pdr=1 sensor=" + slot + rb" audio=" + slot +
                     rb" error=([0-5])/([0-5]) closed=([01])/([01]) window_ms=([0-9]{1,4})", lines[count])
    if not d or int(d[7]) > 5000:
        raise ValueError(error)
    for k in (1, 2):
        if ((d[k] == b"failed") != bool(int(d[k+2])) or
                (d[k] != b"failed" and bool(int(d[k+4])) !=
                 (d[k] in (b"up", b"down", b"early-down", b"uninitialized", b"expired")))):
            raise ValueError(error)
    sensor = _sensor_report(lines[count+1]).split()[0]
    versions = [inst & 255 for service, inst in items if service == 400]
    # No remote port, client collision or ownership information is
    # exported. Even one entry with version 1 is only an advertisement.
    if state != 3:
        ad = "offline"
    elif not complete:
        ad = "incomplete"
    elif not versions:
        ad = "not-listed"
    elif len(versions) != 1:
        ad = "ambiguous"
    else:
        ad = "advertised-v1" if versions == [1] else "other-version"
    return (f"qrtr={state} services={n} ssc400={ad} "
            f"sensor_pd={d[1].decode()} audio_pd={d[2].decode()} {sensor}")


def hardware_report(data, mode):
    """Validate the requested observation before showing any output."""
    if mode == "snapshot":
        return _cache_report(data)
    if mode == "io-plan":
        return _io_preview(data)
    if mode == "host-rails":
        return _host_rails(data)
    if mode == "dock":
        return _dock_report(data)
    if mode == "usb-rails":
        return _usb_rails(data)
    if mode == "usb-link":
        return _usb_link(data)
    if mode == "sensor-link":
        return _sensor_link(data)
    if mode == "previous-desktop":
        return _prev_desktop(data)
    if mode == "desktop":
        return _desktop(data)
    if mode == "epss":
        return _epss_report(data)
    if mode == "usb-hid":
        return _usb_hid(data)
    if mode == "adsp-load":
        return _load_report(data)
    if mode == "ipcc":
        if not re.fullmatch(rb"[0-3]\n?", data):
            raise ValueError("Unexpected IPCC claim state. Raw output withheld.")
        state = int(data)
        names = ("idle", "claiming", "reserved_masked", "quarantined")
        return f"ipcc_claim={state} state={names[state]}"
    if mode == "pdc-parent":
        if not re.fullmatch(rb"[0-4]\n?", data):
            raise ValueError("Unexpected PDC parent result. Raw output withheld.")
        state = int(data)
        names = ("idle", "testing", "spi_all_ones", "spi486_changed", "failed")
        return f"pdc_parent={state} result={names[state]}"
    if mode == "pdc-pin":
        if not re.fullmatch(rb"[0-3]\n?", data):
            raise ValueError("Unexpected PDC pin result. Raw output withheld.")
        state = int(data)
        names = ("idle", "testing", "type_verified_masked", "uncertain")
        return f"pdc_pin={state} result={names[state]}"
    if mode == "pdc-spi":
        if not re.fullmatch(rb"[0-4]\n?", data):
            raise ValueError("Unexpected SPI486 trial result. Raw output withheld.")
        state = int(data)
        names = ("idle", "active", "verified_masked", "uncertain", "refused")
        return f"pdc_spi={state} result={names[state]}"
    if mode in ("pdc-enable", "adsp-start", "glink-start", "ucsi-start"):
        if not re.fullmatch(rb"[0-4]\n?", data):
            raise ValueError("Unexpected staged ADSP state. Raw output withheld.")
        state = int(data)
        labels = {
            "pdc-enable": ("idle", "busy", "enabled_gic_masked", "uncertain", "refused"),
            "adsp-start": ("unavailable", "armed", "starting", "smp2p_ready", "failed"),
            "glink-start": ("unavailable", "armed", "negotiating", "connector_window_seen", "failed"),
            "ucsi-start": ("unavailable", "armed", "querying", "reply_received", "failed"),
        }
        return f"{mode.replace('-', '_')}={state} result={labels[mode][state]}"
    if mode == "sensor-routes":
        error = "Unexpected ADSP FastRPC route report. Raw output withheld."
        if data in (b"rpc=uncertain applied=0", b"rpc=uncertain applied=0\n"):
            return data.removesuffix(b"\n").decode("ascii")
        keys = (b"active", b"inactive", b"bypass", b"fault", b"multiple", b"staged", b"wide", b"peer")
        fields = b" ".join(k + rb"=([0-7][0-9a-f]{3})" for k in keys)
        m = len(data) <= 256 and re.fullmatch(rb"rpc=early passes=4 " + fields +
                            rb" same_cb=([01][0-9a-f]) partial=([01]) applied=0\n?", data)
        if not m:
            raise ValueError(error)
        masks = [int(v, 16) for v in m.groups()]
        active, inactive, _, _, _, staged, wide, peer, same, partial = masks
        if (any(a & b for a, b in combinations(masks[:5], 2))
                or (staged and not partial) or wide & ~sum(masks[:5]) or peer & ~(active | inactive)
                or any((same >> i) & 1 and ((active >> (3*i)) & 7) != 7 for i in range(5))):
            raise ValueError(error)
        return data.removesuffix(b"\n").decode("ascii")
    if mode == "sensors":
        return _sensor_report(data)
    if mode == "sample":
        return _sample_report(data)
    if mode == "bt":
        return _bt_report(data)
    if mode == "fan":
        return _fan_report(data)
    if mode == "bt-runtime":
        m = len(data) <= 96 and re.fullmatch(
            rb"BT staged=([01]) marker_match=([01]) daemon_match=([01]) running=[01] cu_blth=[01]\n?", data)
        if not m or (m[1] == b"0" and b"1" in (m[2], m[3])):
            raise ValueError("Unexpected BT runtime report. Raw output withheld.")
        return data.removesuffix(b"\n").decode("ascii")
    if mode == "charge-flags":
        return _charge_flags(data)
    if mode == "supply":
        return _supply_report(data)
    if mode == "alarms":
        return _alarm_report(data)
    if mode == "charge":
        return _charge_report(data)
    if mode == "adc":
        return _adc_report(data)
    if mode == "bcl":
        return _bcl_report(data)
    if mode == "power":
        return _power_report(data)
    if mode == "soc":
        error = "Unexpected socinfo report. Raw output withheld."
        m = len(data) <= 144 and re.fullmatch(
            rb"SOC fmt=(\d+) id=(\d+) rev=(\d+)\.(\d+) hw=(\d+) ver=(\d+) sub=(\d+) mtp=([01]) applied=0\n?", data)
        if not m or any(len(v)>10 or (len(v)>1 and v.startswith(b"0")) for v in m.groups()):
            raise ValueError(error)
        fmt, chip, major, minor, hw, ver, sub, mtp = map(int, m.groups())
        candidate = chip in (519, 536) and major in (1, 2) and (minor, hw, ver, sub) == (0, 8, 65536, 0)
        if (not 6 <= fmt <= 19 or max(chip, hw, ver, sub)>0xffffffff or max(major, minor)>65535
                or bool(mtp) != candidate):
            raise ValueError(error)
        return data.removesuffix(b"\n").decode("ascii")
    if mode == "pdc":
        if data.startswith(b"PDC6 masked="):
            error = "Unexpected masked PDC6 sample. Raw output withheld."
            masked = len(data) <= 240 and re.fullmatch(
                rb"PDC6 masked=1 type_bits=([46]) enable_bit=[01] wdog=71 "
                rb"spis=(0|[1-9][0-9]{0,2}) gpios=(0|[1-9][0-9]{0,2}) direct=([01]) "
                rb"spi_ones=([0-7])/7 smem=([0-7]) change=(-1|[0-7]) slave=(absent|zero|busy) "
                rb"veto=([01])(?: spi486=(ones|edge) layout=([01]) bank_idle=([01]) guard=([01]) "
                rb"missing=(0|[1-9][0-9]{0,2}) block=(none|layout|veto|bank|route|changed|group|enabled|pending|active))?"
                rb" applied=0\n?", data)
            if not masked:
                raise ValueError(error)
            trigger, spis, gpios, direct, ones, smem, change = map(int, masked.groups()[:7])
            slave, veto, spi, layout, bank, guard, missing, block = masked.groups()[7:]
            enabled = b" enable_bit=1 " in data
            # Legacy masked snapshots required the target word to be all ones.
            if (max(spis, gpios) > 255 or bool(direct) != (17 < spis <= 47 and spis + gpios == 143)
                    or (change > 0 and change & ~smem)
                    or (veto == b"0" and (change or slave == b"busy"))
                    or (enabled and (spi != b"edge" or bank != b"0" or block == b"bank"))
                    or (spi == b"edge" and (trigger != 6 or ones == 7))
                    or (spi != b"edge" and not ones)):
                raise ValueError(error)
            if spi:
                count = int(missing)
                expected_layout = (spis, gpios, count, ones) == (47, 96, 0, 2 if spi == b"edge" else 3)
                if (count > min(111, 32 * (7 - ones - int(spi == b"edge"))) or (layout == b"1") != expected_layout
                        or (guard == b"1") != (block in (b"none", b"layout"))
                        or (guard == b"1") != (veto == b"0")
                        or (block == b"none") != (guard == layout == b"1")
                        or (not enabled and block != b"veto" and (bank == b"0") != (block == b"bank"))
                        or (trigger != 6 and block != b"veto")):
                    raise ValueError(error)
            return data.removesuffix(b"\n").decode("ascii")
        if len(data) <= 112 and re.fullmatch(
                rb"PDC6 (?:error=(?:pdc_map|version_ones|config_ones|bank_ones|reserved) wdog=[2367]0"
                rb"|version=30000 type_bits=[02467] enable_bit=[01] wdog=[2367]0 spi_level=na spi_error=(?:map|ones))"
                rb" applied=0\n?", data):
            return data.removesuffix(b"\n").decode("ascii")
        # Only a visible, inactive and unregistered Group 1 SPI. Boot
        # affinity and edge configuration are independent observations.
        match = len(data) <= 112 and re.fullmatch(
            rb"PDC6 version=(3[0-9a-f]{4}) type_bits=([02467]) enable_bit=([01]) wdog=[2367]0 "
            rb"(?:spi_level=([01]) )?(?:v30_reset=([01]) )?applied=0\n?", data)
        if (not match or (match[4] and (match[1] != b"30000" or not match[5])) or
                (match[5] == b"1" and match.groups()[:3] != (b"30000", b"4", b"0"))):
            raise ValueError("Unexpected PDC6 report. Raw output withheld.")
        return data.removesuffix(b"\n").decode("ascii")
    if mode == "game":
        return _game_report(data)
    if mode in ("accessory", "audio", "dpsw", "buses"):
        return _pin_report(data, mode)
    message = "Unexpected ADSP report. Raw output withheld."
    match = mode == "adsp" and len(data) <= 512 and _ADSP_STATUS.fullmatch(data)
    if not match:
        raise ValueError(message)
    flags = [int(value, 16) for value in match.groups()[:3]]
    # NxAdspAudit.h: registered, enabled, pending or active indicate a
    # conflict. Missing Group1 means ownership is unknown, independently.
    conflict = sum(1 << i for i, value in enumerate(flags) if value & 0x0f)
    unknown = sum(1 << i for i, value in enumerate(flags) if not value & 0x20)
    if (conflict, unknown) != (int(match[4]), int(match[5])):
        raise ValueError(message)
    # Match IrqSurvey::matches(2, 2). Only our masked, boot-routed
    # handler may accompany an ACK observation on a claimed line.
    # A changed or unreadable CONFIG still leaves the route reserved.
    if b" ipcc_held=1" in data:
        if (flags[1], conflict, unknown) != (0x61, 2, 0):
            raise ValueError(message)
    elif (conflict | unknown) & 2 and b" ipcc_ack=" in data:
        raise ValueError(message)
    state = int(match[6])
    issues, enable, status, *wait = (int(value, 16) for value in match.groups()[6:])
    if 0xffffffff in (enable, status, *wait):
        raise ValueError(message)
    # NxWcnDrv2.h publishes only stable samples. The busy mask is the
    # sole summary whose underlying control and status words stay private.
    expected = issues & 0x70
    expected |= sum(1 << i for i, value in enumerate(wait) if value)
    if status:
        expected |= 0x100
    if (enable | status) & ~7:
        expected |= 0x200
    if enable & 4:
        expected |= 0x400
    if not enable & 1:
        expected |= 0x800
    priority = ((0x100, -6), (0x200, -7), (0x70, -8), (7, -9), (0x400, -10), (0x800, -11))
    if expected != issues or state != next((s for mask, s in priority if expected & mask), 2):
        raise ValueError(message)
    return data.removesuffix(b"\n").decode("ascii")


def report_query(wifi, wifi_link, battery, board_report=False, temperature=False, wifi_traffic=False, hardware=None):
    if sum((wifi, wifi_link, battery is not None, board_report, temperature, wifi_traffic, hardware is not None)) > 1:
        raise ValueError("Request one report per connection.")
    if wifi_traffic:
        return WIFI_TRAFFIC_QUERY
    if temperature:
        return TEMPERATURE_QUERY
    if hardware is not None:
        if hardware not in HARDWARE_QUERIES:
            raise ValueError("Unknown hardware report.")
        return HARDWARE_QUERIES[hardware]
    if battery is not None:
        if battery not in BATTERY_QUERIES:
            raise ValueError("Unknown battery report.")
        return BATTERY_QUERIES[battery]
    if board_report:
        return "/usr/sbin/sysctl -n kern.rm8"
    return WIFI_LINK_QUERY if wifi_link else WIFI_QUERY if wifi else None


# WifiProbe.cpp emits these rows in order every 30 s, suppressing repeats.
# Only pass selected numbers to SSH. Other lines can include peer addresses,
# network names and control session identifiers. Keep the last two intervals
# even when the first or last row of an interval was suppressed.
WIFI_LINK_QUERY = r"""/usr/sbin/sysctl -n kern.unixnu_wifi_log 2>/dev/null | LC_ALL=C /usr/bin/awk '
function keep(kind, values) {
    if (!last || kind <= last || $1 < start || $1 - start >= 15000) {
        older = latest
        latest = ""
        start = $1 + 0
    }
    last = kind
    latest = latest kind " " $1 " " values "\n"
}
/^[0-9]+ 6 wifi: [0-9]+ MSIs so far, vectors seen [0-9a-f]+$/ {
    keep(1, $4 " " $10); next
}
/^[0-9]+ 6 wifi: DMA used [0-9]+ peak [0-9]+ total [0-9]+ failures [0-9]+$/ {
    keep(2, $6 " " $8 " " $10 " " $12); next
}
/^[0-9]+ 6 wifi: link freq [0-9]+ rssi -?[0-9]+ tx [0-9]+[.][0-9] Mbps flags [0-9a-f]+ mcs [0-9]+ nss [0-9]+ bw-code [0-9]+ gi [0-9]+$/ {
    keep(3, $6 " " $8 " " $10 " " $13 " " $15 " " $17 " " $19 " " $21); next
}
/^[0-9]+ 6 wifi: worker rounds [0-9]+ active-permille [0-9]+ max-step-us [0-9]+ yields [0-9]+$/ {
    keep(4, $6 " " $8 " " $10 " " $12); next
}
/^[0-9]+ 6 wifi: worker cpu-ms [0-9]+ step-ms [0-9]+ frames [0-9]+ interrupts [0-9]+$/ {
    keep(5, $6 " " $8 " " $10 " " $12); next
}
END {
    if (!last) exit 2
    printf "%s%s", older, latest
}'"""

LINK_ROWS = {
    "1": ("ms", "msis", "vectors"),
    "2": ("ms", "dma_used", "dma_peak", "dma_total", "dma_failures"),
    "3": ("ms", "freq_mhz", "rssi_dbm", "tx_mbps", "flags", "mcs", "nss", "bw_code", "gi"),
    "4": ("ms", "rounds", "active_permille", "max_step_us", "yields"),
    "5": ("ms", "cpu_ms", "step_ms", "frames", "interrupts"),
}


def _link_value(name, value):
    if name == "vectors":
        return re.fullmatch(r"[0-9a-f]{8}", value)
    if name == "flags":
        return re.fullmatch(r"[0-9a-f]{1,8}", value)
    if name == "rssi_dbm":
        return re.fullmatch(r"-?[0-9]{1,3}", value) and -128 <= int(value) <= 127
    if name == "tx_mbps":
        return re.fullmatch(r"[0-9]{1,9}\.[0-9]", value) and int(value.replace(".", "")) < 1 << 32
    if not re.fullmatch(r"[0-9]{1,20}", value):
        return False
    if name == "active_permille":
        return int(value) <= 1000
    if name in ("mcs", "nss", "bw_code", "gi"):
        return int(value) < 256
    if name == "beacon_tu":
        return 0 < int(value) < 65536
    if name == "dtim_period":
        return int(value) < 256
    if name in ("rounds", "max_step_us", "yields", "cpu_ms", "step_ms"):
        return int(value) < 1 << 64
    return int(value) < 1 << 32


def wifi_link_report(data):
    """Validate the entire numeric reply before releasing any fields."""
    message = "Unexpected Wi-Fi link report. Raw output withheld."
    if not data or len(data) > 1120 or not data.isascii():
        raise ValueError(message)
    result = []
    last, start, groups = "", 0, 0
    for line in data.decode("ascii").removesuffix("\n").split("\n"):
        kind, *values = line.split(" ")
        names = LINK_ROWS.get(kind)
        if not names or len(values) != len(names) or not all(
                _link_value(name, value) for name, value in zip(names, values)):
            raise ValueError(message)
        ms = int(values[0])
        if not last or kind <= last or ms < start or ms - start >= 15000:
            groups += 1
            start = ms
        if groups > 2:
            raise ValueError(message)
        last = kind
        result.append(" ".join(f"{name}={value}" for name, value in zip(names, values)))
    return "\n".join(result)


# WifiNet reports every 10 s while joined. WifiProbe and Ath12kWifi use
# independent 30 s timers. The log suppresses repeated text, so preserve
# timestamps and keep two actual observations per kind, in ring order.
# Ignore rows at either truncation limit (100 body bytes or 111 total):
# a clipped trailing number can still look valid. Never copy raw lines.
WIFI_TRAFFIC_QUERY = r"""/usr/sbin/sysctl -n kern.unixnu_wifi_log 2>/dev/null | LC_ALL=C /usr/bin/awk '
function keep(kind, values) {
    gsub(/[,;]/, "", values)
    if (older[kind]) delete rows[older[kind]]
    older[kind] = latest[kind]
    latest[kind] = NR
    rows[NR] = kind " " $1 " " values
}
length($0) >= 111 || length($0) - length($1) - 3 >= 100 { next }
/^[0-9]+ 6 wifi: cached beacon-tu [0-9]+ dtim [0-9]+$/ {
    keep("beacon", $6 " " $8); next
}
/^[0-9]+ 6 wifi-net: input stalls [0-9]+, kicks [0-9]+, cleared after a kick [0-9]+, longest [0-9]+ s$/ {
    keep("stalls", $6 " " $8 " " $13 " " $15); next
}
/^[0-9]+ 6 wifi-net: rx no buffer [0-9]+, chained [0-9]+, longest frame [0-9]+; tx refused [0-9]+$/ {
    keep("buffers", $7 " " $9 " " $12 " " $15); next
}
/^[0-9]+ 6 wifi-net: tcp segments in order [0-9]+, ahead of a gap [0-9]+, late [0-9]+$/ {
    keep("tcp", $8 " " $13 " " $15); next
}
/^[0-9]+ 6 wifi-net: tcp gaps closed after <2ms [0-9]+ <10ms [0-9]+ <50ms [0-9]+ <150ms [0-9]+ more [0-9]+$/ {
    keep("gaps", $9 " " $11 " " $13 " " $15 " " $17); next
}
/^[0-9]+ 6 wifi-net: tx src( [0-9]+)+ fw( [0-9]+)+ tqm( [0-9]+)+$/ && NF == 34 && $11 == "fw" && $19 == "tqm" {
    keep("tqm", $20 " " $24 " " $30 " " $31 " " $32 " " $33 " " $34); next
}
/^[0-9]+ 6 wifi: rx reo [0-9]+ [0-9]+ [0-9]+ [0-9]+ err [0-9]+ push( [0-9]+)*( (dma|reo)[0-9]+=[0-9]+)*$/ {
    keep("reo", $6 " " $7 " " $8 " " $9 " " $11); next
}
/^[0-9]+ 6 wifi: rx rings (refill free -?[0-9]+; waiting( [0-9]+)*; )?(queued [0-9]+, )?dropped [0-9]+$/ {
    keep("drops", $NF); next
}
/^[0-9]+ 6 wifi: worker rounds [0-9]+ active-permille [0-9]+ max-step-us [0-9]+ yields [0-9]+$/ {
    keep("worker", $6 " " $8 " " $10 " " $12); next
}
/^[0-9]+ 6 wifi: worker cpu-ms [0-9]+ step-ms [0-9]+ frames [0-9]+ interrupts [0-9]+$/ {
    keep("irq", $6 " " $8 " " $10 " " $12); next
}
END {
    for (i = 1; i <= NR; ++i) if (i in rows) { print rows[i]; found = 1 }
    if (!found) exit 2
}'"""

# TQM release reasons from ath12k/wifi7/hal_desc.h. Only decode the known
# 5-source, 7-firmware-status, 15-reason layout. TCP gaps are observations
# of out-of-order segments, not a packet-loss percentage.
TRAFFIC_ROWS = {
    "beacon": ("ms", "beacon_tu", "dtim_period"),
    "stalls": ("ms", "input_stalls", "kicks", "cleared_after_kick", "longest_stall_s"),
    "buffers": ("ms", "rx_no_buffer", "rx_chained", "rx_longest_bytes", "tx_refused"),
    "tcp": ("ms", "tcp_in_order", "tcp_ahead", "tcp_late"),
    "gaps": ("ms", "gap_lt2ms", "gap_2_10ms", "gap_10_50ms", "gap_50_150ms", "gap_ge150ms"),
    "tqm": ("ms", "tqm_acked", "tqm_aged", "tqm_drop_threshold", "tqm_drop_no_desc",
            "tqm_drop_invalid", "tqm_drop_multicast", "tqm_drop_vdev"),
    "reo": ("ms", "reo_rx0", "reo_rx1", "reo_rx2", "reo_rx3", "rx_err_ring"),
    "drops": ("ms", "rx_boundary_dropped"),
    "worker": LINK_ROWS["4"],
    "irq": LINK_ROWS["5"],
}


def wifi_traffic_report(data):
    """Only release a complete, checked reply of timestamped driver counters."""
    message = "Unexpected Wi-Fi traffic report. Raw output withheld."
    if not data or len(data) > 2048 or not data.isascii():
        raise ValueError(message)
    result, counts = [], {}
    for line in data.decode("ascii").removesuffix("\n").split("\n"):
        kind, *values = line.split(" ")
        names = TRAFFIC_ROWS.get(kind)
        if (not names or counts.get(kind, 0) >= 2 or len(values) != len(names) or
                not all(_link_value(name, value) for name, value in zip(names, values))):
            raise ValueError(message)
        counts[kind] = counts.get(kind, 0) + 1
        result.append(" ".join(f"{name}={value}" for name, value in zip(names, values)))
    return "\n".join(result)


WIFI_FIELDS = re.compile(
    rb"dma=-?[0-9]{1,10} st=-?[0-9]{1,10} ep=[0-9a-f]{8} bar=-?[0-9]{1,10} "
    rb"mhi=-?[0-9]{1,10} nw=[0-9]{1,10} err=-?[0-9]{1,10} "
    rb"scans=[0-9]{1,10} bss=[0-9]{1,10} frames=[0-9]{1,10}\n"
    rb"clk=[0-9a-f]{1,8} rails=[0-9a-f]{1,8} rsc=-?[0-9]{1,10} "
    rb"gpio3=[0-9a-f]{1,8} enabled=[0-3]?[0-9a-f]"
    rb"(?:\nsmmu cr=[0-9a-f]{8} id=[0-9a-f]{8}/[0-9a-f]{8}/[0-9a-f]{8} "
    rb"pick=(?P<pick>[0-9]{1,3}/[0-9]{1,2}/[0-9]{1,3}/[0-9]{1,3}) "
    rb"fail=(?P<fail>[0-9a-f]{1,5}) diff=[0-9a-f]{1,8} skip=[0-9a-f]{1,8}"
    rb"(?: ctl=[0-9a-f]{8}/[0-9a-f]{8} fsr=[0-9a-f]{8}"
    rb"(?: tcr2=[0-9a-f]{8}\nqmi=[0-9a-f]{8}(?:/[0-9a-f]{8}){3} "
    rb"match=(?:-1|[01]) owner=(?:-1|[01])"
    rb"(?: cap=[0-7]/[0-9a-f]{4} fw=[0-7]/(?P<fwrc>0|-[1-9][0-9]{0,4}) src=[01] sub=[0-9a-f]{8})?)?)?)?\n?")


def wifi_report(data):
    """Release only numeric status fields and optional SMMU and QMI snapshots."""
    message = "Unexpected kern.wcn reply. Raw output withheld."
    match = WIFI_FIELDS.fullmatch(data)
    if not match:
        raise ValueError(message)
    if match["fwrc"] is not None and int(match["fwrc"]) < -32768:
        raise ValueError(message)
    if match["pick"] is not None:
        slot, bank, asid, vmid = map(int, match["pick"].split(b"/"))
        if slot > 104 or bank > 60 or asid > 255 or vmid > 255 or int(match["fail"], 16) > 0xc5fff:
            raise ValueError(message)
    text = data.decode("ascii").rstrip("\n")
    fields = dict(pair.split("=") for pair in text.partition("\nsmmu ")[0].split())
    if any(not -(1 << 31) <= int(fields[k]) < 1 << 31 for k in ("dma", "st", "bar", "mhi", "err", "rsc")):
        raise ValueError(message)
    if any(int(fields[k]) >= 1 << 32 for k in ("nw", "scans", "bss", "frames")):
        raise ValueError(message)
    return text


def command(host):
    if not host:
        if sys.platform != "darwin":
            raise ValueError("provide --ssh with an existing macOS SSH destination")
        return ["/bin/sh", "-s"]
    if not re.fullmatch(r"(?:[a-zA-Z0-9_][\w.-]*@)?[a-zA-Z0-9][a-zA-Z0-9.-]*", host, re.ASCII):
        raise ValueError("use a host name, SSH alias or user@host")
    return ["ssh", "-T", "-o", "BatchMode=yes", "-o", "StrictHostKeyChecking=yes",
            "-o", "ClearAllForwardings=yes", "-o", "ForwardAgent=no", "-o", "ForwardX11=no",
            "-o", "ConnectTimeout=30", host, "/bin/sh -s"]


def collect(host=None, *, wifi=False, wifi_link=False, battery=None, temperature=False, wifi_traffic=False,
            hardware=None):
    query = report_query(wifi, wifi_link, battery, temperature=temperature, wifi_traffic=wifi_traffic, hardware=hardware)
    if hardware and not host:
        raise ValueError("Hardware cache requires --ssh or --connect.")
    if battery == "input" and not host:
        raise ValueError("USB input cache requires --ssh or --connect.")
    if battery == "bandwidth" and not host:
        raise ValueError("Bandwidth preview requires --ssh or --connect.")
    probe = query + "\n" if query else PROBE
    proc = subprocess.run(command(host), input=probe.encode("ascii"), stdout=subprocess.PIPE,
                          stderr=subprocess.DEVNULL if wifi_link or wifi_traffic or battery or temperature or hardware else None,
                          check=True, timeout=90 if host else 30)
    if hardware:
        return hardware_report(proc.stdout, hardware)
    if temperature:
        return temperature_report(proc.stdout)
    if battery:
        return battery_report(proc.stdout, battery)
    if wifi_link:
        return wifi_link_report(proc.stdout)
    if wifi_traffic:
        return wifi_traffic_report(proc.stdout)
    if wifi:
        return wifi_report(proc.stdout)
    lines = proc.stdout.decode("ascii").splitlines()
    if len(lines) != len(FIELDS) or not all(
            re.fullmatch(" ".join(field + r"=[0-9]{1,6}" for field in fields), line)
            for line, fields in zip(lines, FIELDS)):
        raise ValueError("unexpected macOS status report")
    return "\n".join(lines)


# Tailscale uses RFC 6598 space. It is shared with carrier networks and
# never proves device identity. Still pin the exact ED25519 key for each
# explicit destination, without discovery or fallback to a previous IP.
_DIRECT = tuple(map(ipaddress.IPv4Network, ("10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16",
                                           "100.64.0.0/10")))
_GIT_KEYSCAN = Path("C:/Program Files/Git/usr/bin/ssh-keyscan.exe")


def verified_host_line(target, fingerprint, via_usbmux=None):
    """Obtain exactly one ED25519 public key and compare it to the phone display."""
    user, _, host = target.partition("@")
    if not re.fullmatch(r"[a-zA-Z0-9_][\w.-]*", user, re.ASCII):
        raise ValueError("Use the Mac short account name followed by @ and the target IPv4 address.")
    port_args = []
    host_field = host
    if via_usbmux is not None:
        if host != "127.0.0.1":
            raise ValueError("--via-usbmux requires --connect USER@127.0.0.1")
        # OpenSSH treats 22 as the default host entry without a port suffix.
        # Keep the forwarded phone distinct from the local machine's own SSH.
        port = str(via_usbmux)
        if not re.fullmatch(r"[1-9][0-9]{0,4}", port) or int(port) > 65535 or port == "22":
            raise ValueError("Specify the existing local USBMux forward port (1-65535 except 22).")
        host_field = f"[{host}]:{port}"
        port_args = ["-p", port]
    else:
        try:
            address = ipaddress.IPv4Address(host)
        except ipaddress.AddressValueError:
            address = None
        if address is None or not any(address in net for net in _DIRECT) or str(address) != host:
            raise ValueError("Use a single LAN or Tailscale IPv4 address from the phone.")
    if not re.fullmatch(r"SHA256:[a-zA-Z0-9+/]{43}", fingerprint):
        raise ValueError("Copy the full SHA256 fingerprint shown by sh /var/ngpu/net.")
    # Never pass scan output directly to a known_hosts parser. Only one public
    # key for this exact address may be presented to ssh-keygen, with no options.
    # A slow direct Wi-Fi connection can take several 4 s round trips to
    # exchange host keys. Retain the short limits for local USB forwards.
    scan_timeout = 5 if via_usbmux is not None else 30
    args = ["-4", "-T", str(scan_timeout), "-t", "ed25519", *port_args, host]
    def scan(binary):
        return subprocess.run([binary, *args], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, timeout=scan_timeout + 5, check=True)
    try:
        result = scan("ssh-keyscan")
    except subprocess.CalledProcessError as exc:
        # Win32-OpenSSH 9.5 keyscan can fail during negotiation with macOS
        # 27. Only retry this tool error on LAN. The same pin is mandatory.
        if (via_usbmux is not None or sys.platform != "win32" or
                b"choose_kex: unsupported KEX method " not in (exc.stderr or b"") or
                not _GIT_KEYSCAN.is_file()):
            raise
        result = scan(str(_GIT_KEYSCAN))
    row = result.stdout.strip()
    # OpenSSH 10 emits its server identification comment on stdout. Strip
    # at most one matching comment. Never copy that text to known_hosts.
    header, _, rest = row.partition(b"\n")
    if re.fullmatch(rb"# " + re.escape(host.encode()) + rb":" +
                    (b"22" if via_usbmux is None else port.encode()) +
                    rb" SSH-2\.0-[ -~]{1,246}\r?", header):
        row = rest
    if not re.fullmatch(re.escape(host_field.encode()) + rb" ssh-ed25519 [A-Za-z0-9+/]{68}", row):
        raise ValueError("Expected one ED25519 host key from the specified address.")
    result = subprocess.run(["ssh-keygen", "-E", "sha256", "-lf", "-"],
                            input=row.split(b" ", 1)[1] + b" nx729j\n", stdout=subprocess.PIPE,
                            stderr=subprocess.DEVNULL, timeout=5, check=True)
    if result.stdout.split() != [b"256", fingerprint.encode(), b"nx729j", b"(ED25519)"]:
        raise ValueError("Host fingerprint mismatch. Check the ED25519 fingerprint on the phone.")
    return row + b"\n"


def connect(target, fingerprint, via_usbmux=None, *, board_report=False, wifi=False, wifi_link=False, battery=None,
            temperature=False, wifi_traffic=False, hardware=None):
    """Pin one session to the verified key. Reports request one fixed command."""
    query = report_query(wifi, wifi_link, battery, board_report, temperature, wifi_traffic, hardware)
    if board_report and via_usbmux is None:
        raise ValueError("The USB board report requires a local forward.")
    line = verified_host_line(target, fingerprint, via_usbmux)
    with tempfile.TemporaryDirectory(prefix="nx729j-") as directory:
        known = Path(directory).resolve() / "known_hosts"
        known.write_bytes(line)
        # Use a relative path inside the fresh directory so spaces or SSH %
        # expansions in the Windows temp path cannot alter the option value.
        options = ("UserKnownHostsFile=known_hosts", "GlobalKnownHostsFile=none",
                   "StrictHostKeyChecking=yes", "HostKeyAlgorithms=ssh-ed25519",
                   "VerifyHostKeyDNS=no", "UpdateHostKeys=no", "ClearAllForwardings=yes",
                   "ForwardAgent=no", "ForwardX11=no",
                   "ConnectTimeout=10" if via_usbmux is not None else "ConnectTimeout=30")
        report_only = query is not None
        args = ["ssh", "-F", "none", "-4", "-T" if report_only else "-t"]
        if via_usbmux is not None:
            args.extend(["-p", str(via_usbmux), "-o", "NoHostAuthenticationForLocalhost=no"])
        for option in options:
            args.extend(["-o", option])
        if report_only:
            # No shell prompt, PTY, uploaded script or arbitrary command.
            # Leave password prompts to the user's OpenSSH console. Never
            # display raw SSH stdout, even on malformed login banners.
            quiet = {"stderr": subprocess.DEVNULL} if wifi_link or wifi_traffic or battery or temperature or hardware else {}
            result = subprocess.run([*args, "-n", target, query],
                                    cwd=known.parent, stdout=subprocess.PIPE,
                                    timeout=90 if via_usbmux is not None else 120, **quiet)
            if result.returncode:
                return result.returncode
            if hardware:
                print(hardware_report(result.stdout, hardware))
                return 0
            if temperature:
                print(temperature_report(result.stdout))
                return 0
            if battery:
                print(battery_report(result.stdout, battery))
                return 0
            if wifi_traffic:
                print(wifi_traffic_report(result.stdout))
                return 0
            if wifi or wifi_link:
                print(wifi_link_report(result.stdout) if wifi_link else wifi_report(result.stdout))
                return 0
            decoder = runpy.run_path(str(Path(__file__).with_name("nx729j-status.py")))
            try:
                report = decoder["decode"](result.stdout)
            except ValueError:
                raise ValueError("Unexpected kern.rm8 reply. Raw output withheld.") from None
            print(report)
            return 0
        # OpenSSH owns the terminal, including authentication and all I/O.
        return subprocess.run([*args, target], cwd=known.parent).returncode


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--ssh", metavar="USER@HOST", help="status over an existing verified key login")
    mode.add_argument("--connect", metavar="USER@IP", help="OpenSSH over LAN, Tailscale or an existing USBMux forward")
    parser.add_argument("--via-usbmux", metavar="PORT",
                        help="use an existing 127.0.0.1 forward (port 1-65535 except 22) with --connect USER@127.0.0.1. "
                             "Does not create the forward, pair devices or start services. USBMux is unverified on NX729J.")
    parser.add_argument("--fingerprint", metavar="SHA256:...", help="ED25519 fingerprint shown by sh /var/ngpu/net")
    report = parser.add_mutually_exclusive_group()
    report.add_argument("--hardware", choices=tuple(HARDWARE_QUERIES),
                        help="use snapshot to read driver caches in one SSH session, or select a single report")
    report.add_argument("--temperature", action="store_true",
                        help="show the last explicit CPU, GPU and DDR reading in Celsius without touching hardware")
    report.add_argument("--wifi", action="store_true",
                        help="only read WCN7850 counters (kern.wcn) and exit, without opening a shell prompt")
    report.add_argument("--wifi-link", action="store_true",
                        help="read up to two recent numeric link, DMA, interrupt and worker samples")
    report.add_argument("--wifi-traffic", action="store_true",
                        help="read up to two logged samples per Wi-Fi stall, drop, TCP and worker counter")
    report.add_argument("--battery", choices=tuple(BATTERY_QUERIES),
                        help="read battery values, service state, cmd-db inventory/plan, previous boot records "
                             "or remote USB input/bandwidth previews without starting the DSP")
    args = parser.parse_args(argv)
    if (args.connect is None) != (args.fingerprint is None):
        parser.error("--connect and --fingerprint are required together")
    if args.via_usbmux is not None and args.connect is None:
        parser.error("--via-usbmux requires --connect USER@127.0.0.1 and --fingerprint")
    if args.hardware and not (args.ssh or args.connect):
        parser.error("--hardware requires --ssh or --connect")
    if args.battery in ("input", "bandwidth") and not (args.ssh or args.connect):
        parser.error(f"--battery {args.battery} requires --ssh or --connect")
    if args.connect is not None:
        try:
            return connect(args.connect, args.fingerprint, args.via_usbmux,
                           wifi=args.wifi, wifi_link=args.wifi_link, battery=args.battery, temperature=args.temperature,
                           wifi_traffic=args.wifi_traffic, hardware=args.hardware)
        except ValueError as exc:
            raise SystemExit(str(exc)) from None
        except (OSError, subprocess.SubprocessError) as exc:
            link = "USBMux forward" if args.via_usbmux is not None else "LAN or Tailscale route"
            raise SystemExit(f"OpenSSH failed ({type(exc).__name__}). Check the OpenSSH client, {link} and Remote Login.") from None
    try:
        print(collect(args.ssh, wifi=args.wifi, wifi_link=args.wifi_link, battery=args.battery,
                      temperature=args.temperature, wifi_traffic=args.wifi_traffic, hardware=args.hardware))
    except (OSError, ValueError, subprocess.SubprocessError) as exc:
        raise SystemExit(f"Unable to read macOS status ({type(exc).__name__}). Check the SSH host and login.") from None


if __name__ == "__main__":
    raise SystemExit(main())
