#!/usr/bin/env python3
"""Build a private WCN7850 boot_a image from the original desktop or R5.

Usage: python scripts/nx729j-wifi-image.py wifi5-io80211-power.img kernel.out out.img
   or: python scripts/nx729j-wifi-image.py wifi-wcn7850.img nx729j.macho out.img
       --ssh-on-boot --native-hidpi --simple-menu
Add --battery online to arm the administrator-only DSP request.
Use --keystore with the two-item menu to test service registration.
Add --screen-settings to require the kernel's optional display-delay writer.
Use --two-finger-scroll and/or --control-center only with the native R5 SSH
two-item menu. Combined online brightness requires a matching kernel.
Booting that test may create or update software KeyStore files on Data.
Omit out.img to check the entire round trip in memory.
Requires uefi_firmware. No USB access or changes to the source image.
"""
import argparse
import gzip
import hashlib
from pathlib import Path
import runpy
import struct
import tomllib
import zlib

ufs = runpy.run_path(str(Path(__file__).with_name("nx729j-ufs-report.py")))
repack = ufs["repack"]
check, efi, require = repack["check"], repack["efi"], repack["require"]
BASE_SHA = "cd537fcb007da22cfff9a48652fa619ac5880606555afdeb81661b2b41fed4ab"
OLD_KERNEL_SHA = "c6aed5847da732818473a09395689f836689bf6e6d5471247076e017dc9b96ca"
# Known working R5, run 52232442591. The original image remains a rollback.
R5_SHA = "cae66f9442fa7cd169236e5904c919a975c15f735ddda673db7f4b239ce5f3f8"
R5_KERNEL_SHA = "d24fc383659d2b02d2f89cc0826927a17947d4c7174cab927e043a3c0a90b4a0"
R5_MENU_SHA = "1c4370141f86f2646784bf5fc74a5e437a0eebe10f2fe8dd23f7c8fd87ac5745"
# NGPUADD2 includes the four linux-firmware files, supplicant, launchd job and net.
R5_ADDON_SHA = "e79786e25dab9824085ed5a196b395fbe177a92ee4daca4f3180bb7af3b2276d"
ADDON = (1067136, b"KERNEL~1GPU ")
FIXED_PAYLOADS = (ADDON, (1067232, b"KERNEL~1TRU "), (1067328, b"SCRATC~1IMG "),
                  (1067456, b"KERNEL~1JSO "), (1067712, b"KERNEL~1VRO "))
KERNEL = (1067616, b"KERNEL~1MAC ")
ADT = (1067552, b"KERNEL~1ADT ")
BASE_ADT_SHA = "fdbfda22981459c191ac2a92cc625569c2528dd7c57d9df96bd18c71b46543b8"
WLAN_ADT_SHA = "d49e80bdcc4c5390d231c65a0c50af9fb28a31acbc1cd1822e45e31e886334fd"
MENU = (1065120, b"UNIXNU~1TOM ")
FAT = (16384, 538624)
DATA = 1060864
CLUSTER = 2048
COUNT = 2 + ((256 << 20) - DATA) // CLUSTER
END = 0x0fffffff
BATTERY_MODES = ("sample", "publish", "online")


def sha(data):
    return hashlib.sha256(data).hexdigest()


def add_wlan(tree):
    """Add the DTS wlan child to the pinned full-screen Apple tree only."""
    require(len(tree) == 18984 and sha(tree) == BASE_ADT_SHA, "unexpected NX729J device tree")
    # Offsets are for this exact input hash. Insert after the third arm-io
    # child. Neither an MMIO region nor a MAC address belongs in this node.
    parent, end = 15844, 16732
    require(struct.unpack_from("<II", tree, parent) == (5, 3) and
            tree[parent+44:parent+51] == b"arm-io\0", "unexpected arm-io parent")
    child = bytearray(struct.pack("<II", 2, 0))
    for key, data in ((b"name", b"wlan\0"), (b"compatible", b"qcom,wcn7850\0")):
        child.extend(struct.pack("<32sI", key, len(data)) + data + bytes(-len(data) % 4))
    result = bytearray(tree)
    struct.pack_into("<I", result, parent + 4, 4)
    result[end:end] = child
    require(len(result) == 19088 and sha(result) == WLAN_ADT_SHA, "unexpected WLAN device tree")
    return result


def tables(raw):
    require(len(raw) == 256 << 20 and struct.unpack_from("<HBHB", raw, 11) == (512, 4, 32, 2)
            and struct.unpack_from("<II", raw, 32) == (524288, 1020), "unexpected FAT32 geometry")
    require(raw[FAT[0]:FAT[1]] == raw[FAT[1]:DATA], "FAT copies differ")
    links = list(struct.unpack_from(f"<{COUNT}I", raw, FAT[0]))
    require(raw[512:516] == b"RRaA" and raw[996:1000] == b"rrAa"
            and struct.unpack_from("<I", raw, 1000)[0] == links[2:].count(0), "bad FAT32 FSInfo")
    return links


def chain(links, first, size):
    cells = []
    seen = set()
    c = first
    while c < 0x0ffffff8:
        require(2 <= c < len(links) and c not in seen, "invalid FAT chain or loop")
        seen.add(c)
        cells.append(c)
        c = links[c] & END
    require(cells and len(cells) == (size + CLUSTER - 1) // CLUSTER, "wrong FAT chain length")
    for i, link in enumerate(links):
        if link & END in seen:
            require(i in seen and (link & END) != first, "cross-linked FAT chain")
    return cells


def offset(c):
    return DATA + (c - 2) * CLUSTER


def read_file(raw, links, entry):
    pos, name = entry
    require(raw[pos:pos + 12] == name, "wrong FAT directory entry")
    hi, lo, size = struct.unpack_from("<H4xHI", raw, pos + 20)
    cells = chain(links, hi << 16 | lo, size)
    content = bytearray()
    for c in cells:
        start = offset(c)
        content.extend(raw[start:start + CLUSTER])
    del content[size:]
    return cells, content


def fixed_payloads(raw, links, *, addon_sha256=None):
    """Track the extents and bytes, including the persistent Data seed."""
    result = {}
    for entry in FIXED_PAYLOADS:
        cells, content = read_file(raw, links, entry)
        result[entry] = cells, sha(content)
    expected = R5_ADDON_SHA if addon_sha256 is None else addon_sha256
    require(result[ADDON][1] == expected, "wrong R5 GPU/WCN7850 addon")
    return result


def replace_file(raw, links, entry, cells, content):
    needed = (len(content) + CLUSTER - 1) // CLUSTER
    require(needed > 0, "empty replacement")
    tail = cells[needed:]
    new = cells[:needed]
    if needed > len(cells):
        # Only use free, unreferenced clusters. The root policies and menu
        # immediately after the first kernel extent must remain untouched.
        targets = {link & END for link in links}
        for c in range(2, len(links)):
            if links[c] == 0 and c not in targets:
                new.append(c)
                if len(new) == needed:
                    break
        require(len(new) == needed, "no free space for FAT replacement")
    for c in tail:
        links[c] = 0
        raw[offset(c):offset(c) + CLUSTER] = bytes(CLUSTER)
    for i, c in enumerate(new):
        links[c] = new[i + 1] if i + 1 < needed else END
        data = content[i * CLUSTER:(i + 1) * CLUSTER]
        raw[offset(c):offset(c) + CLUSTER] = data.ljust(CLUSTER, b"\0")
    struct.pack_into("<I", raw, entry[0] + 28, len(content))
    for table in FAT:
        struct.pack_into(f"<{len(links)}I", raw, table, *links)
    free = links[2:].count(0)
    struct.pack_into("<II", raw, 1000, free, links.index(0, 2) if free else 0xffffffff)
    return new


def wifi_revision(kernel):
    # Each revision extends the preceding format in place. Match the whole
    # suffix through the NUL so a partial report never gets an older title.
    fmt = b"smmu cr=%08x id=%08x/%08x/%08x pick=%u/%u/%u/%u fail=%x diff=%x skip=%x"
    pos = kernel.find(fmt)
    require((pos >= 0) == (b"_nx_wifi_dma_diag\0" in kernel), "incomplete WCN7850 SMMU report")
    if pos < 0:
        return 1
    end = pos + len(fmt)
    require(kernel.find(fmt, end) < 0, "ambiguous WCN7850 SMMU report")
    r3 = b" ctl=%08x/%08x fsr=%08x"
    r4 = r3 + b" tcr2=%08x\nqmi=%08x/%08x/%08x/%08x match=%d owner=%d"
    r5 = r4 + b" cap=%x/%04x fw=%u/%d src=%u sub=%08x"
    for revision, suffix in ((2, b""), (3, r3), (4, r4), (5, r5)):
        if kernel.startswith(suffix + b"\0", end):
            return revision
    raise ValueError("unknown WCN7850 SMMU report")


def check_battery_kernel(kernel, mode="sample"):
    # The R5 radio ABI also exists on kernels that start the DSP but do
    # not handle battery=2. Do not offer an active entry on those builds.
    require(mode in BATTERY_MODES, "unknown battery mode")
    required = (b"_nx_battery_copy\0", b"_nx_battery_text\0", b"_nx_battery_channel_registered\0",
                b"_nx_power_source_start\0", b"_nx_touch_supply_ready\0", b"nx-batt-ps\0",
                b"NxPowerSource\0", b"nxbat\0", b"_nx_battery_prev_text\0", b"nxprevbat\0",
                b"NX729J requires modem:\0",
                b"NXADSP preflight st=", b"NXBAT registered=", b"_nx_adsp_preflight\0")
    require(all(s in kernel for s in required), "kernel lacks NX729J battery support")
    if mode == "online":
        online = (b"_nx_wifi_adsp_claim\0", b"_nx_battery_request\0", b"nxbat_start\0", b"nx-co\0")
        require(all(s in kernel for s in online), "kernel lacks manual NX729J Wi-Fi and battery support")
        # Earlier kernels reject their own built-in gpu-pool=0 before Wi-Fi
        # can start. A compact menu would leave no networked fallback entry.
        require(b"nx-online-v2:gpu-pool\0" in kernel,
                "kernel lacks the online GPU pool policy fix. Omit --battery online for normal Wi-Fi")


def xnu_defaults(kernel):
    """Extract the XNU fallback absent from kern.bootargs."""
    anchor = b"owner-staged-apps=1 owner-dataprotect=1 uefi-watchdog=1 "
    start = kernel.find(anchor)
    require(start >= 0 and kernel.find(anchor, start + 1) < 0, "missing or ambiguous built-in arguments")
    end = kernel.find(b"\0", start, start + 4096)
    require(end > start, "unterminated built-in arguments")
    return kernel[start:end].decode("ascii")


def check_simple_keystore_kernel(kernel, *, screen_settings=False):
    # Never combine the sole bootable entry with an implicit AKS policy,
    # reset path or battery experiment from an unrecognized XNU fallback.
    blocked = {"aks", "offline-keystore", "offline-key-events", "passcode-reset",
               "data-reset", "autoreset", "setup", "adsp", "adsp-fw", "battery", "nx-co", "nx-batt-ps"}
    keys = {item.partition("=")[0] for item in xnu_defaults(kernel).split()}
    require(blocked.isdisjoint(keys) and not any(key.startswith("aks-") for key in keys),
            "conflicting built-in arguments for simple KeyStore test")
    if screen_settings:
        # The R5 AKS markers also exist on read-only builds. This fileset
        # keeps external C symbols, including the display policy hooks.
        # Require the separate persistence path and the writer entitlement
        # too. This checks build contents only, never a user's settings.
        required = (b"_nx_screen_configure\0", b"_nx_screen_seconds\0", b"_nx_screen_idle_delay\0",
                    b"/private/var/.nx729j-screen-delay-v1\0", b"com.apple.private.admin.writeconfig\0")
        require(all(marker in kernel for marker in required),
                "missing NX729J screen settings support. Build target=kernel with screen_settings=true")


def boot_values(tokens):
    # Each source must be unambiguous on its own. The menu overrides XNU
    # defaults by key, and values like exec-env may themselves contain '='.
    require(tokens.isascii() and tokens.isprintable(), "invalid boot argument text")
    values = {}
    for token in tokens.split():
        key, _, value = token.partition("=")
        require(key and key not in values, "ambiguous boot arguments")
        values[key] = value
    return values


def check_daily_defaults(kernel, menu, *, online=False):
    """Verify the two-item desktop after resolving XNU's hidden fallback."""
    entries = tomllib.loads(menu.decode("ascii"))["entry"]
    require(len(entries) == 2 and entries[0].get("type") == "xnu" and
            entries[1].get("action") == "shutdown", "expected the two-item desktop menu")
    defaults = boot_values(xnu_defaults(kernel))
    explicit = boot_values(entries[0]["args"])
    effective = {**defaults, **explicit}
    # Older bootable kernels include board-clock=7, platform-sleep=1 and
    # the tablet's thermal policy. Keep the explicit overrides intact.
    required = boot_values(
        "board-clock=0 platform-sleep=0 thermal=0 thermal-level=0 cpufreq=0 cpufreq-boost=0 "
        "boot-payload-release=0 usb=0 cam=0 adsp=0 audio=0 sheng-video=0 dpu-scanout=0 fb-gpu=0 "
        "nx-panel=4 nx-touch=2 buttons=2 native-ufs-root=1 data-persist=2 "
        "wifi=5 ethernet=1 nx-dma=1 nx-wcn-power=1")
    if online:
        # Mirror the extended desktop only. The old standalone online
        # entry and multi-entry experiments keep their existing checks.
        check_online_defaults(kernel, menu)
        required.update(boot_values(
            "adsp=2 nx-co=1 battery=2 als=0 nx-wdt=1 uefi-watchdog=1 enable-jobs=com.openssh.sshd"))
        require({"nx-co", "adsp", "battery", "nx-wait", "nx-run", "serial", "vc-text",
                 "enable-jobs"}.isdisjoint(defaults) and "nx-wait" not in explicit and
                effective.get("panel-bias-sleep", "0") == "0" and
                "com.openssh.sshd" not in effective.get("disable-jobs", "").split(","),
                "unexpected implicit online desktop policy")
    for key, value in required.items():
        require(effective.get(key) == value, f"unexpected NX729J desktop setting for {key}")
    # Omission is normal. Only an exact zero can explicitly disable these
    # optional drivers. E.g. keyboard-lone does not start the keyboard.
    for key in ("als fingerprint keyboard keyboard-auth touch touch-hid backlight bluetooth awdl "
                "dp dpu dpu-vblank dpu-ubwc disp-standby nx-acm nx-acm-preflight nx-acm-early "
                "nx-rails nx-kiwi nx-lfw nx-rsc-owner nx-co nx-batt-ps battery charge-auth "
                "charge-thermal usb-sdp-ma native-ufs-probe gpu-pool").split():
        if not (online and key in ("nx-co", "battery")):
            require(effective.get(key, "0") == "0", f"unexpected NX729J desktop driver {key}")
    for key in ("adsp-fw", "data-reset", "autoreset", "setup", "passcode-reset"):
        require(key not in effective, f"unexpected NX729J desktop argument {key}")
    for key in ("nx-scroll", "nx-bl"):
        require(key not in defaults and explicit.get(key, "0") in ("0", "1"),
                f"invalid or implicit NX729J desktop option {key}")


def check_online_defaults(kernel, menu):
    """Verify the effective profile, including the XNU fallback absent from kern.bootargs."""
    defaults = boot_values(xnu_defaults(kernel))
    entries = [e["args"] for e in tomllib.loads(menu.decode("ascii"))["entry"]
               if "nx-co=1" in e.get("args", "").split()]
    require(len(entries) == 1, "expected one online entry")
    explicit = boot_values(entries[0])
    require("gpu-pool" not in explicit and defaults.get("gpu-pool") == "0",
            "requires an unmodified disabled GPU pool default")
    effective = {**defaults, **explicit}
    blocked = set(("nx-batt-ps adsp-fw nx-lfw nx-kiwi nx-rails nx-acm nx-acm-preflight bluetooth "
                   "nx-rsc-owner fingerprint keyboard backlight dp data-reset autoreset native-ufs-probe").split())
    require(blocked.isdisjoint(effective), "conflicting built-in or menu arguments for online battery")
    expected = boot_values(
        "nx-co=1 adsp=2 battery=2 als=0 audio=0 wifi=5 nx-dma=1 nx-wcn-power=1 ethernet=1 "
        "native-ufs-root=1 native-ufs-coherent=0 data-persist=2 nx-touch=2 buttons=2 gpu-addon=1 "
        "usb=0 cam=0 cpufreq=0 cpufreq-boost=0 thermal=0 thermal-level=0 board-clock=0 "
        "platform-sleep=0 dpu-scanout=0 memory-outside=0 sheng-video=0 log=1 log-audio=1")
    require(effective.get("nx-panel") in ("3", "4") and expected.items() <= effective.items(),
            "online boot arguments fail Wi-Fi and ADSP admission")


def battery_entry(record, mode):
    """Derive one opt-in test from the working large landscape profile."""
    require(mode in BATTERY_MODES, "unknown battery mode")
    args = record["args"].split()
    needed = {"log=1", "nx-panel=3", "nx-touch=2", "buttons=2", "data-persist=2",
              "native-ufs-root=1", "native-ufs-coherent=0", "memory-outside=0", "board-clock=0",
              "usb=0", "adsp=0", "audio=0", "cam=0", "cpufreq=0", "platform-sleep=0",
              "dpu-scanout=0", "sheng-video=0", "ethernet=1", "wifi=5", "nx-wcn-power=1",
              "nx-dma=1", "log-wifi=1"}
    forbidden = {"nx-lfw", "nx-acm", "nx-kiwi", "nx-rails", "nx-rsc-owner", "battery", "als", "nx-co",
                 "nx-batt-ps", "adsp-fw", "log-audio", "bluetooth", "keyboard", "fingerprint",
                 "backlight", "gpu-pool", "dp"}
    if mode == "online":
        needed.update(("dpu-ubwc=0", "dpu-vblank=0"))
        forbidden.add("nx-acm-preflight")
    keys = [t.partition("=")[0] for t in args]
    require(needed <= set(args) and forbidden.isdisjoint(keys) and len(keys) == len(set(keys)),
            "incompatible NX729J battery profile")
    args[args.index("adsp=0")] = "adsp=2"
    if mode == "online":
        # dpu-scanout=0 skips UBWC setup. Standby defaults to vblank off.
        # Keep all radio prerequisites and leave the power source unpublished.
        args = [t for t in args if t not in ("dpu-ubwc=0", "dpu-vblank=0", "log-wifi=1")]
        args += ["battery=2", "als=0", "nx-co=1", "log-audio=1"]
        return dict(record, id="battery", title="Battery SSH - manual", args=" ".join(args))
    args = [t for t in args if t not in ("wifi=5", "nx-wcn-power=1", "nx-dma=1", "log-wifi=1")]
    args[args.index("ethernet=1")] = "ethernet=0"
    args += ["wifi=0", "als=0", "battery=2", "log-audio=1"]
    if mode == "publish":
        args.append("nx-batt-ps=1")
    return dict(record, id="battery", title=f"Battery {mode} - Wi-Fi off", args=" ".join(args))


def check_ssh_kernel(kernel):
    # A mismatched build could ignore enable-jobs or consume fb-bgra again.
    require(all(marker in kernel for marker in (
        b"_sheng_boot_watchdog_policy\0", b"enable-jobs\0",
        b"/private/var/db/com.apple.xpc.launchd/disabled.plist\0")) and b"fb-bgra" not in kernel,
        "incompatible SSH boot policy or framebuffer arguments")


def check_r5_kernel(kernel, *, keystore=False):
    # The actual R5 network uses the phone's modem partition. Check the loader
    # and its A17 AMSS, regulatory, default BDF and PHY identities. The separate
    # Linux firmware in NGPUADD2 is only used by the explicit fallback.
    markers = (
        b"_nx_wifi_select\0", b"_nx_wifi_read\0", b"image/kiwi/amss20.bin\0", b"nx-lfw\0",
        b"4f09259944bb6cb41527a41a531bf69b43a7b271dc14d98e2a4208aa5d699117\0",
        b"b7988e3e1c33b1866f6288dd82a9f828fb9fa327407479c43080007cd4730288\0",
        b"455fe7ba35276756cfd146c79d0fe9a0f2e31831da0e80bfc3fd9730e4a24122\0",
        b"a60dc06d1ea3ab393c7b727b19b86897c8b0a6cb0beb49e204c2f5ad54e141e3\0",
    )
    require(all(s in kernel for s in markers), "missing R5 WCN7850 firmware support")
    if keystore:
        require(all(s in kernel for s in (
            b"offline-key-events\0", b"_native_keyevents_allocate\0", b"_native_keyevents_stage\0",
            b"_native_aks_state_enabled\0", b"unixnu_aks_diag\0", b"AppleKeyStore\0")),
            "kernel lacks AppleKeyStore test support")


def ssh_menu(source):
    """Opt in on the R5 desktop and its online test, never on fallback entries."""
    cfg = tomllib.loads(source.decode("ascii"))
    entries = cfg["entry"]
    ids = [e["id"] for e in entries]
    require(ids[:4] == ["xnu", "record", "native", "linuxfw"] and
            ids[4:] in (["shutdown"], ["keystore", "shutdown"], ["battery", "shutdown"],
                        ["battery", "keystore", "shutdown"]) and
            cfg["boot"]["default"] == "shutdown" and entries[-1].get("action") == "shutdown",
            "SSH requires an R5 menu")
    text = source.decode("ascii")
    for e in entries[:-1]:
        tokens = e["args"].split()
        keys = [a.partition("=")[0] for a in tokens]
        require(len(keys) == len(set(keys)) and ("offline-key-events" in keys) == (e["id"] == "keystore")
                and not {"enable-jobs", "disable-jobs", "data-reset", "setup", "autoreset"}.intersection(keys),
                "conflicting boot policy")
        if e["id"] not in ("record", "keystore", "battery"):
            continue
        if e["id"] == "battery" and "wifi=0" in tokens:
            require("nx-co" not in keys, "unexpected offline battery settings")
            continue
        required = {"wifi=5", "ethernet=1", "nx-dma=1", "nx-wcn-power=1", "native-ufs-root=1",
                    "data-persist=2", "nx-touch=2", "nx-panel=3", "fb-gpu=0", "dpu-scanout=0",
                    "fb-half=0", "fb-bgra=1", "uefi-watchdog=1", "nx-wdt=1", "log=1"}
        if e["id"] == "record":
            required.update(("dpu-ubwc=0", "dpu-vblank=0"))
        if e["id"] == "battery":
            required.update(("nx-co=1", "battery=2", "log-audio=1"))
        if e["id"] == "keystore":
            required.add("offline-key-events=1")
        require(required <= set(tokens) and "nx-lfw" not in keys, "unexpected R5 SSH profile")
        # No DPU scanout; vblank defaults off. GopFramebuffer 53f49cd uses
        # linear half-float for both 0 and default 1. Keep the explicit fb-gpu=0
        # required for the landscape display and touch mapping.
        omit = {"dpu-ubwc=0", "dpu-vblank=0", "fb-half=0", "fb-bgra=1"}
        tokens = [a for a in tokens if a not in omit] + ["enable-jobs=com.openssh.sshd"]
        changes = {"args": " ".join(tokens)}
        if e["id"] == "record":
            changes["title"] = "macOS - WCN7850 R5 SSH"
        for key, value in changes.items():
            field = f'{key}="{e[key]}"'
            require(text.count(field) == 1, "ambiguous SSH menu field")
            text = text.replace(field, f'{key}="{value}"')
            e[key] = value
    limit = 4 if len(entries) == 7 else 3
    require(tomllib.loads(text) == cfg and len(text) <= limit * CLUSTER and
            all(len(e["args"]) <= 1000 for e in entries[:-1]), "SSH menu exceeds limits")
    return text.encode("ascii")


def check_native_hidpi_kernel(kernel):
    require(b"NX729J native 2x" in kernel, "kernel lacks NX729J native 2x support")


def native_hidpi_menu(source):
    """Keep native pixels for every landscape entry. Scale alone distinguishes 2 and 3."""
    text = source.decode("ascii")
    cfg = tomllib.loads(text)
    entries = cfg["entry"]
    ids = [e["id"] for e in entries]
    require(ids[:4] == ["xnu", "record", "native", "linuxfw"] and
            ids[4:] in (["shutdown"], ["battery", "shutdown"], ["keystore", "shutdown"],
                        ["battery", "keystore", "shutdown"]) and
            cfg["boot"]["default"] == "shutdown" and entries[-1].get("action") == "shutdown"
            and "nx-panel=2" in entries[0]["args"].split() and "reset" not in text,
            "expected R5 display menu")
    # Entry 3 originally has Wi-Fi off and three extra debug flags. Use
    # entry 2's complete network policy so the 1x comparison fits in 1000
    # bytes and retains exactly the same SSH opt-in, touch and GPU settings.
    desktop = entries[1]["args"]
    require({"wifi=5", "ethernet=1", "nx-wcn-power=1", "nx-dma=1", "adsp=0"} <= set(desktop.split()),
            "missing R5 desktop network")
    for e in entries[1:-1]:
        key = e["id"]
        original = e["args"].split()
        panel = "nx-panel=4" if key == "native" else "nx-panel=3"
        required = {panel, "offline-legacy-unit-scale=2", "offline-legacy-phase=4", "offline-legacy-gop=1",
                    "fb-gpu=0", "dpu-scanout=0", "nx-touch=2", "data-persist=2"}
        require(required <= set(original) and len({a.partition("=")[0] for a in original}) == len(original),
                "unexpected R5 display arguments")
        scale = 1 if key == "native" else 2
        args = (desktop if key == "native" else e["args"]).replace("nx-panel=3", "nx-panel=4")
        args = args.replace("offline-legacy-unit-scale=2", f"offline-legacy-unit-scale={scale}")
        title = f"Native {scale}x"
        if key == "linuxfw":
            title += " Linux Wi-Fi"
        elif key == "keystore":
            title += " KeyStore"
        elif key == "battery":
            title += " Battery" if "nx-co=1" in original else " " + e["title"]
        else:
            title = "macOS - " + title
        if "enable-jobs=com.openssh.sshd" in args.split():
            title += " SSH"
        if key == "battery" and "nx-co=1" in original:
            title += " - manual"
        for name, value in (("title", title), ("args", args)):
            field = f'{name}="{e[name]}"'
            require(text.count(field) == 1, "ambiguous R5 display field")
            text = text.replace(field, f'{name}="{value}"')
            e[name] = value
    require(tomllib.loads(text) == cfg and "nx-panel=3" not in text and
            all(len(e["args"]) <= 1000 for e in entries[:-1]) and
            len(text) <= (4 if len(entries) == 7 else 3) * CLUSTER, "invalid native display menu")
    return text.encode("ascii")


def check_control_kernel(kernel, *, two_finger_scroll, control_center, online=False):
    """Keep the new controls local to this board, independent of tablet backlight."""
    defaults = {t.partition("=")[0] for t in xnu_defaults(kernel).split()}
    blocked = {"nx-scroll", "nx-bl", "backlight", "nx-panel", "nx-touch", "nx-wait",
               "adsp", "adsp-fw", "battery", "nx-co", "nx-batt-ps", "autoreset", "data-reset"}
    require(blocked.isdisjoint(defaults), "conflicting built-in arguments for NX729J controls")
    if two_finger_scroll:
        require(all(m in kernel for m in (b"nx-scroll\0", b"_nx_screen_update\0", b"_nx_screen_rest_release\0")),
                "kernel lacks NX729J two-finger scrolling")
    if control_center:
        require(b"nx-bl\0" in kernel and b"NX729J-DSI-slider-v1\0" in kernel,
                "kernel lacks NX729J Control Center brightness")
        require(not online or b"NX729J-DSI-online-v1\0" in kernel,
                "kernel lacks NX729J online Control Center brightness")


def control_args(args, *, two_finger_scroll, control_center):
    tokens = args.split()
    keys = [t.partition("=")[0] for t in tokens]
    blocked = {"nx-scroll", "nx-bl", "backlight", "battery", "nx-co", "nx-batt-ps", "adsp-fw", "nx-wait"}
    needed = {"nx-panel=4", "offline-legacy-unit-scale=2", "offline-legacy-gop=1", "offline-legacy-phase=4",
              "fb-gpu=0", "dpu-scanout=0", "nx-touch=2", "adsp=0", "uefi-watchdog=1", "nx-wdt=1",
              "log=1", "nx-run=2", "log-wifi=1", "wifi=5", "nx-wcn-power=1", "nx-dma=1",
              "enable-jobs=com.openssh.sshd"}
    require(needed <= set(tokens) and len(keys) == len(set(keys)) and blocked.isdisjoint(keys),
            "unexpected NX729J native controls profile")
    if two_finger_scroll:
        tokens.append("nx-scroll=1")
    if control_center:
        tokens.append("nx-bl=1")
    # With KeyStore enabled the daily entry is already 996 bytes. Drop
    # only diagnostics, and only as needed. nx-wait is excluded above.
    # Keep the watchdog, ordinary boot log and radio configuration intact.
    for diagnostic in ("nx-run=2", "log-wifi=1"):
        if len(" ".join(tokens)) <= 1000:
            break
        tokens.remove(diagnostic)
    return " ".join(tokens)


def online_desktop_args(record, online, *, keystore, two_finger_scroll, control_center):
    # Only combine the two digest-checked profiles after confirming every
    # difference. Keep the manual guard and SSH opt-in within XNU's limit.
    expected = boot_values(record)
    require(expected.pop("log-wifi", None) == "1" and expected.get("adsp") == "0" and
            {"nx-co", "battery", "als", "log-audio", "nx-scroll", "nx-bl", "offline-key-events",
             "nx-wait", "nx-batt-ps", "adsp-fw"}.isdisjoint(expected), "unexpected desktop source")
    expected.update(boot_values("nx-co=1 adsp=2 battery=2 als=0 log-audio=1"))
    require(boot_values(online) == expected, "online test changed desktop arguments")
    tokens = online.split()
    if keystore:
        tokens.append("offline-key-events=1")
    if two_finger_scroll:
        tokens.append("nx-scroll=1")
    if control_center:
        tokens.append("nx-bl=1")
    # The original online entry already occupies 1000 bytes. The kernel
    # fallback is checked for the identical uefi-watchdog=1. Keep nx-wdt,
    # normal boot logging and ADSP logging. Only the largest combination
    # omits the on-screen text console. Never truncate an argument.
    for token in ("nx-run=2", "uefi-watchdog=1", "serial=3", "vc-text=1"):
        if len(" ".join(tokens)) <= 1000:
            break
        require(token in tokens, "missing compact desktop argument")
        tokens.remove(token)
    return " ".join(tokens)


def simple_r5_menu(source, *, online, keystore=False, two_finger_scroll=False, control_center=False):
    """Ship just the selected native macOS entry and the original shutdown action."""
    # Start from the digest-checked R5 base and the same tested boot arguments.
    # 'online' only arms an administrator request. It cannot launch ADSP at boot.
    full = edit_r5_menu(source, battery="online" if online else None, keystore=keystore,
                        ssh_on_boot=True, native_hidpi=True)
    cfg = tomllib.loads(full.decode("ascii"))
    entries = cfg["entry"]
    target = "keystore" if keystore else "battery" if online else "record"
    selected = next(e for e in entries if e["id"] == target)
    desktop = dict(selected, id="xnu", title="macOS")
    if keystore:
        # Reuse the existing R5 test. Apart from the one service switch,
        # the complete entry must be identical to the native daily profile.
        normal = dict(entries[1], id="xnu", title="macOS")
        args = desktop["args"].replace(" offline-key-events=1 ", " ")
        require(dict(desktop, args=args) == normal and "offline-key-events=1" in desktop["args"].split(),
                "KeyStore test changed daily arguments")
    if online and (keystore or two_finger_scroll or control_center):
        battery = next(e for e in entries if e["id"] == "battery")
        require(dict(battery, args=entries[1]["args"], id="xnu", title="macOS") ==
                dict(entries[1], id="xnu", title="macOS"), "unexpected online payload")
        desktop["args"] = online_desktop_args(entries[1]["args"], battery["args"], keystore=keystore,
                                              two_finger_scroll=two_finger_scroll, control_center=control_center)
    elif two_finger_scroll or control_center:
        desktop["args"] = control_args(desktop["args"], two_finger_scroll=two_finger_scroll,
                                       control_center=control_center)
    off = entries[-1]
    required = {"nx-panel=4", "offline-legacy-unit-scale=2", "data-persist=2", "nx-touch=2",
                "wifi=5", "enable-jobs=com.openssh.sshd", "usb=0", "cam=0", "buttons=2"}
    required.update({"adsp=2", "nx-co=1", "battery=2", "als=0"} if online else {"adsp=0"})
    require(desktop["type"] == "xnu" and required <= set(desktop["args"].split()) and
            off == {"id": "shutdown", "title": "Power off", "type": "action", "action": "shutdown"} and
            cfg["boot"] == {"timeout": -1, "fallback_timeout": 120, "default": "shutdown"} and
            cfg["kits"] == {"autoload": False}, "unexpected simple menu profile")
    cfg["entry"] = [desktop, off]
    text = full.split(b"[[entry]]", 1)[0].decode("ascii")
    for entry in cfg["entry"]:
        text += "[[entry]]\n" + "".join(f'{k}="{v}"\n' for k, v in entry.items())
    require(tomllib.loads(text) == cfg and len(text) <= CLUSTER and len(desktop["args"]) <= 1000 and
            "reset" not in text and "nx-batt-ps" not in text and text.count("offline-key-events") == int(keystore),
            "invalid simple menu")
    return text.encode("ascii")


def edit_r5_menu(source, *, battery=None, keystore=False, ssh_on_boot=False, native_hidpi=False):
    """Extend only the original R5 menu, preserving numbering and shutdown."""
    require(sha(source) == R5_MENU_SHA, "unexpected R5 menu")
    text = source.decode("ascii")
    cfg = tomllib.loads(text)
    entries = cfg["entry"]
    record = entries[1]
    extra = []
    if battery is not None:
        extra.append(battery_entry(record, battery))
    if keystore:
        # Match the standalone nx729j-aks-menu.py test without enabling it
        # for the normal login or for the ADSP experiment.
        args = record["args"].replace(" dpu-ubwc=0 dpu-vblank=0", "") + " offline-key-events=1"
        extra.append(dict(record, id="keystore", title="macOS - KeyStore SSH", args=args))
    at = text.rindex("[[entry]]")
    blocks = "".join("[[entry]]\n" + "".join(f'{k}="{v}"\n' for k, v in item.items()) for item in extra)
    entries[-1:-1] = extra
    text = text[:at] + blocks + text[at:]
    limit = 4 if len(extra) == 2 else 3
    require(tomllib.loads(text) == cfg and len(text) <= limit * CLUSTER and
            all(len(e["args"]) <= 1000 for e in entries[:-1]) and "reset" not in text and
            text.count("offline-key-events=") == int(keystore), "unsafe or oversized R5 menu")
    result = text.encode("ascii")
    if ssh_on_boot:
        result = ssh_menu(result)
    return native_hidpi_menu(result) if native_hidpi else result


def edit_menu(source, *, revision=1, battery=None, ssh_on_boot=False, native_hidpi=False):
    text = source.decode("ascii")
    cfg = tomllib.loads(text)
    entries = cfg["entry"]
    require(cfg["boot"] == {"timeout": -1, "fallback_timeout": 120, "default": "shutdown"}
            and [e["id"] for e in entries] == ["xnu", "record", "native", "shutdown"]
            and entries[-1].get("action") == "shutdown", "unexpected boot menu")
    record = entries[1]
    for e in entries[:3]:
        args = e["args"].split()
        require(e["type"] == "xnu" and e["path"] == "Payloads/kernel.macho"
                and e["initrd"] == "Payloads/scratch-data.img"
                and "data-persist=2" in args and "data-reset" not in e["args"]
                and all(a.partition("=")[0] not in ("nx-lfw", "nx-co") for a in args)
                and len({a.split("=")[0] for a in args}) == len(args), "unsafe XNU entry")
        if e is record:
            require("wifi=5" in args and "nx-wcn-power=1" in args and "nx-dma=" not in e["args"]
                    and "log-wifi=" not in e["args"], "expected Wi-Fi power entry")
        else:
            require("wifi=0" in args and "nx-wcn-power=" not in e["args"], "unsafe fallback entry")
    # BacklightProbe requires explicit backlight=1. Keep board-clock=0
    # (built-in default 7) and exclude the VPU as a second SMMU writer.
    args = record["args"].split()
    require(not any(a.startswith("sheng-video=") for a in args), "duplicate video policy")
    if "backlight=0" in args:
        args.remove("backlight=0")
    new_args = " ".join(args) + " sheng-video=0 nx-dma=1 log-wifi=1"
    # Match nx_wcn_dma::prepare before spending time packing a boot that
    # would be rejected with dma=-22. Do not silently override another device.
    tokens = new_args.split()
    keys = [t.partition("=")[0] for t in tokens]
    require(len(keys) == len(set(keys)) and
            {"native-ufs-coherent=0", "ethernet=1", "gpu-addon=1"} <= set(tokens),
            "missing or conflicting WCN7850 prerequisites")
    for key in ("usb", "nx-acm", "nx-kiwi", "adsp", "bluetooth", "dpu-scanout",
                "platform-sleep", "cam", "cpufreq"):
        require(key not in keys or key + "=0" in tokens, f"conflicting WCN7850 switch: {key}")
    require(revision in (1, 2, 3, 4, 5), "unknown WCN7850 revision")
    require(battery is None or revision == 5, "battery entry requires the R5 layout")
    title = "macOS - WCN7850" if revision == 1 else f"macOS - WCN7850 R{revision}"
    for key, value in (("title", title), ("args", new_args)):
        field = f'{key}="{record[key]}"'
        require(text.count(field) == 1, "ambiguous menu field")
        text = text.replace(field, f'{key}="{value}"')
        record[key] = value
    if revision == 5:
        # Keep both Wi-Fi-off display choices. UniXNU reads the full file by
        # size, so the extra firmware choice can occupy a third FAT cluster.
        linux = dict(id="linuxfw", title="macOS - R5 Linux Wi-Fi", type=record["type"],
                     path=record["path"], initrd=record["initrd"], args=new_args + " nx-lfw=1")
        extra = [linux]
        if battery is not None:
            extra.append(battery_entry(record, battery))
        for item in extra:
            before, marker, shutdown = text.rpartition("[[entry]]")
            require(marker and before.endswith("\n"), "missing shutdown entry")
            text = before + marker + "\n" + "".join(f'{k}="{v}"\n' for k, v in item.items()) + marker + shutdown
            entries.insert(-1, item)
    require(tomllib.loads(text) == cfg and all(len(e["args"]) <= 1000 for e in entries[:-1])
            and len(text) <= (3 if revision == 5 else 2) * CLUSTER,
            "menu changed unexpectedly or exceeds limits")
    require(not ssh_on_boot or revision == 5, "SSH requires R5")
    require(not native_hidpi or revision == 5, "native HiDPI requires R5")
    menu = text.encode("ascii")
    if ssh_on_boot:
        menu = ssh_menu(menu)
    return native_hidpi_menu(menu) if native_hidpi else menu


def prepare_kernel(raw, old, kernel, test_only, *, from_r5=False):
    require(sha(old) == (R5_KERNEL_SHA if from_r5 else OLD_KERNEL_SHA), "wrong original kernel")
    uid = ufs["seed_identity"](raw[15802368:15802368 + 21774496]).encode()
    require(kernel[:16] == old[:16] and abs(len(kernel) - len(old)) <= 4 << 20
            and kernel.count(uid) == 1 and all(s in kernel for s in (
                b"NX729J UFS route changed before handoff", b"org.unixnu.nx729j.airport",
                b"unixnu_wifi_diag\0", b"nx-wcn-power\0")), "incompatible kernel or Data identity")
    require(test_only or all(marker in kernel for marker in (
        b"nx-dma\0", b"NX729J Wi-Fi startup state\0", b"_nx729j_wifi_smmu\0",
        b"NXWCN chip=%x family=%x board=%x soc=%x matched=%u")),
        "kernel lacks NX729J DMA or Wi-Fi status support")
    # Stock Actions output contains the tablet ZAP. Reuse the complete
    # board-signed A740 image from the bootable phone kernel.
    zap = bytes(old[15556608:15556608 + ufs["ZAP_BYTES"]])
    require(sha(zap) == ufs["NX729J_ZAP"], "wrong source GPU firmware")
    if zap not in kernel:
        kernel = ufs["with_nx729j_zap"](kernel, zap)
    # A copy in an unrelated section would mask a still-active tablet MBN.
    ufs["nx729j_zap_slot"](kernel, zap, installed=True, desktop=from_r5)
    return kernel


def unpack(payload):
    require(check["check_chunks"](payload) == 256 << 20, "wrong FAT length")
    raw = bytearray()
    for i in range(256):
        off, n = struct.unpack_from("<II", payload, 24 + 8 * i)
        raw.extend(efi.EfiDecompress(payload[off:off + n], n))
    return raw


def encode(header, prefix, dtb, raw):
    payload = bytearray(struct.pack("<8sQII", b"UNXNFAT1", len(raw), 1 << 20, 256) + bytes(8 * 256))
    for i in range(256):
        block = bytes(raw[i << 20:(i + 1) << 20])
        chunk = efi.EfiCompress(block, len(block))
        struct.pack_into("<II", payload, 24 + 8 * i, len(payload), len(chunk))
        payload.extend(chunk)
        payload.extend(bytes(-len(payload) % 8))
    payload.extend(bytes(-len(payload) % 4096))
    arm = bytearray(prefix)
    arm.extend(payload)
    struct.pack_into("<Q", arm, 16, len(arm))
    transport = gzip.compress(arm, compresslevel=9, mtime=0) + dtb
    image = bytearray(header)
    struct.pack_into("<I", image, 8, len(transport))
    # v4 has no v0 SHA-1 id. Remove that stale field from empty cmdline
    # padding and restore the declared signature padding as in the UFS packer.
    require(header[44] == 0 and struct.unpack_from("<I", header, 1580)[0] == 4096,
            "unexpected boot header")
    image[576:608] = bytes(32)
    image.extend(transport)
    image.extend(bytes(-len(transport) % 4096 + 4096))
    check["inspect"](image)
    return image


def build(source, kernel_file, output=None, test_only=False, *, battery=None, ssh_on_boot=False,
          keystore=False, kernel_sha256=None, native_hidpi=False, simple_menu=False, screen_settings=False,
          two_finger_scroll=False, control_center=False, preferred_rotation=None):
    """Optionally pair the verified R5 menu and addon with Metal before a single encoding."""
    if preferred_rotation is not None:
        require(kernel_sha256 and battery == "online" and simple_menu and keystore and screen_settings
                and control_center and ssh_on_boot and native_hidpi and not (test_only or two_finger_scroll),
                "rotation requires the pinned online desktop and a kernel digest")
    require(not screen_settings or (keystore and simple_menu), "--screen-settings requires --keystore --simple-menu")
    controls = two_finger_scroll or control_center
    require(not controls or (simple_menu and native_hidpi and ssh_on_boot and
                             battery in (None, "online") and not test_only),
            "NX729J controls require --simple-menu --native-hidpi --ssh-on-boot with optional --battery online")
    require(output is None or not output.exists(), "refusing to overwrite an existing image")
    require(not test_only or output is None or output.name == "rep-test-only.img",
            "test images require rep-test-only.img")
    require(source.stat().st_size <= check["BOOT_LIMIT"], "oversize boot image")
    from_r5 = sha(source.read_bytes()) == R5_SHA
    require(not simple_menu or (from_r5 and ssh_on_boot and native_hidpi and battery in (None, "online")),
            "simple menu requires native R5 SSH with optional --keystore and --battery online")
    require(not keystore or from_r5, "KeyStore requires the original R5 image")
    require(not (from_r5 and test_only), "R5 requires the full kernel checks")
    header, arm, dtb = repack["read_image"](source, R5_SHA if from_r5 else BASE_SHA)
    prefix = arm[:repack["PREFIX"]]
    raw = unpack(arm[len(prefix):])
    del arm
    links = tables(raw)
    kc, old = read_file(raw, links, KERNEL)
    ac, tree = read_file(raw, links, ADT)
    mc, menu = read_file(raw, links, MENU)
    kernel = kernel_file.read_bytes()
    digest = sha(kernel)
    require(kernel_sha256 is None or digest == kernel_sha256.lower(), "staged kernel SHA256 mismatch")
    revision = wifi_revision(kernel)
    require(revision != 5 or b"nx-lfw\0" in kernel, "missing Linux firmware selector")
    if from_r5:
        require(revision == 5 and sha(tree) == WLAN_ADT_SHA, "expected R5 kernel and WLAN ADT")
        check_r5_kernel(kernel, keystore=keystore)
        fixed = fixed_payloads(raw, links)
    else:
        tree = add_wlan(tree)
    if battery is not None:
        require(not test_only, "battery mode requires the full kernel checks")
        check_battery_kernel(kernel, battery)
    if ssh_on_boot:
        require(not test_only, "SSH requires the full kernel checks")
        check_ssh_kernel(kernel)
    if native_hidpi:
        require(not test_only, "native HiDPI requires the full kernel checks")
        check_native_hidpi_kernel(kernel)
    if simple_menu:
        if keystore:
            check_simple_keystore_kernel(kernel, screen_settings=screen_settings)
            print("KeyStore test only. Booting may create or update software KeyStore files on Data.")
        if controls:
            check_control_kernel(kernel, two_finger_scroll=two_finger_scroll, control_center=control_center,
                                 online=battery == "online")
        menu = simple_r5_menu(menu, online=battery == "online", keystore=keystore,
                              two_finger_scroll=two_finger_scroll, control_center=control_center)
    elif from_r5:
        menu = edit_r5_menu(menu, battery=battery, keystore=keystore, ssh_on_boot=ssh_on_boot,
                            native_hidpi=native_hidpi)
    else:
        menu = edit_menu(menu, revision=revision, battery=battery, ssh_on_boot=ssh_on_boot,
                         native_hidpi=native_hidpi)
    if battery == "online":
        check_online_defaults(kernel, menu)
    print("source kernel SHA256", digest)
    kernel = prepare_kernel(raw, old, kernel, test_only, from_r5=from_r5)
    if simple_menu and battery is None:
        check_daily_defaults(kernel, menu)
    elif simple_menu and battery == "online" and (keystore or controls):
        check_daily_defaults(kernel, menu, online=True)
    del old
    free = links[2:].count(0)
    new_kc = replace_file(raw, links, KERNEL, kc, kernel)
    if not from_r5:
        replace_file(raw, links, ADT, ac, tree)
    new_mc = replace_file(raw, links, MENU, mc, menu)
    expected_free = free + len(kc) + len(mc) - len(new_kc) - len(new_mc)
    if preferred_rotation is not None:
        # Allocate after shrinking the R5 menu, as in the original two-pass build.
        # This preserves the exact cluster order without encoding an intermediate image.
        gc, original = read_file(raw, links, ADDON)
        require((gc, sha(original)) == fixed[ADDON], "R5 addon changed before pairing")
        menu, addon = preferred_rotation(menu, kernel, original)
        updated = replace_file(raw, links, ADDON, gc, addon)
        require(replace_file(raw, links, MENU, new_mc, menu) == new_mc, "unexpected GPU menu allocation")
        expected_free += len(gc) - len(updated)
        fixed[ADDON] = updated, sha(addon)
        del original, addon
    require(links[2:].count(0) == expected_free, "unexpected FAT allocation")
    image = encode(header, prefix, dtb, raw)
    expected = sha(raw)
    del raw
    stream = zlib.decompressobj(31)
    arm = stream.decompress(image[4096:4096 + struct.unpack_from("<I", image, 8)[0]])
    require(stream.eof and stream.unused_data == dtb and arm[:16] == prefix[:16]
            and arm[24:len(prefix)] == prefix[24:], "BootShim, UEFI or DTB changed")
    raw = unpack(arm[len(prefix):])
    require(sha(raw) == expected, "EFI round trip failed")
    links = tables(raw)
    new, recovered = read_file(raw, links, KERNEL)
    require(new == new_kc and sha(recovered) == sha(kernel) and read_file(raw, links, MENU) == (new_mc, menu),
            "kernel or menu FAT readback failed")
    require(read_file(raw, links, ADT) == (ac, tree), "WLAN ADT readback failed")
    if from_r5:
        require(fixed_payloads(raw, links, addon_sha256=fixed[ADDON][1]) == fixed, "R5 payloads changed")
        require(image[:8] == header[:8] and image[12:4096] == header[12:], "R5 boot header changed")
        if preferred_rotation is not None:
            print("Metal rotation paired with original R5 files, addon SHA256", fixed[ADDON][1])
            print("R5 Data seed, trust and root policies verified unchanged")
        else:
            print("R5 GPU/WCN7850 addon, Data seed, trust and root policies verified unchanged")
    digest = sha(image)
    if output is not None:
        with output.open("xb") as f:
            f.write(image)
        require(sha(output.read_bytes()) == digest, "output file mismatch")
    print("kernel FAT readback SHA256", sha(recovered), "clusters", len(kc), "->", len(new))
    print("WLAN ADT SHA256", sha(tree), "clusters", len(ac))
    print("Menu bytes", len(menu), "clusters", len(mc), "->", len(new_mc), "FAT free bytes", expected_free * CLUSTER)
    print("XNU args bytes", [len(e["args"]) for e in tomllib.loads(menu.decode())["entry"][:-1]])
    print("TEST ONLY" if test_only else "WCN7850", output or "In-memory only", len(image), "SHA256", digest)
    if preferred_rotation is not None:
        return digest


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("source", "kernel"):
        parser.add_argument(name, type=Path)
    parser.add_argument("output", type=Path, nargs="?", help="new image path (omit to verify in memory)")
    parser.add_argument("--kernel-sha256", help="expected downloaded kernel digest, before installing phone ZAP")
    parser.add_argument("--test-only", action="store_true", help="exercise packaging with a pre-DMA kernel")
    parser.add_argument("--keystore", action="store_true",
                        help="add an R5 AppleKeyStore test, or select it as the sole macOS entry with --simple-menu")
    parser.add_argument("--screen-settings", action="store_true",
                        help="require a screen_settings kernel with --keystore --simple-menu, without changing boot args")
    parser.add_argument("--native-hidpi", action="store_true",
                        help="use native 2480x1116 landscape with 2x and 1x networked desktops on R5")
    parser.add_argument("--simple-menu", action="store_true",
                        help="only macOS and Power off, with --native-hidpi --ssh-on-boot and optional "
                             "--battery online and/or --keystore")
    parser.add_argument("--ssh-on-boot", action="store_true",
                        help="enable Remote Login on the R5 desktop, online battery and KeyStore entries")
    parser.add_argument("--two-finger-scroll", action="store_true",
                        help="map parallel vertical strokes to a direct drag on the NX729J native SSH simple menu")
    parser.add_argument("--control-center", action="store_true",
                        help="enable NX729J DSI brightness via Control Center on the native SSH simple menu")
    parser.add_argument("--battery", choices=BATTERY_MODES,
                        help="add one optional battery entry. sample/publish disable Wi-Fi. "
                             "online is experimental and requires the updated Wi-Fi/ADSP policy")
    args = parser.parse_args(argv)
    build(args.source, args.kernel, args.output, args.test_only, battery=args.battery,
          ssh_on_boot=args.ssh_on_boot, keystore=args.keystore, kernel_sha256=args.kernel_sha256,
          native_hidpi=args.native_hidpi, simple_menu=args.simple_menu, screen_settings=args.screen_settings,
          two_finger_scroll=args.two_finger_scroll, control_center=args.control_center)


if __name__ == "__main__":
    main()
