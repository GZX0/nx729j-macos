#!/usr/bin/env python3
"""Read a macOS status report or open an interactive, fingerprint-verified SSH session."""
import argparse
import ipaddress
from pathlib import Path
import platform
import re
import runpy
import subprocess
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
        if platform.system() != "Darwin":
            raise ValueError("provide --ssh with an existing macOS SSH destination")
        return ["/bin/sh", "-s"]
    if not re.fullmatch(r"(?:[a-zA-Z0-9_][\w.-]*@)?[a-zA-Z0-9][a-zA-Z0-9.-]*", host, re.ASCII):
        raise ValueError("use a host name, SSH alias or user@host")
    return ["ssh", "-T", "-o", "BatchMode=yes", "-o", "StrictHostKeyChecking=yes",
            "-o", "ClearAllForwardings=yes", "-o", "ForwardAgent=no", "-o", "ForwardX11=no",
            "-o", "ConnectTimeout=10", host, "/bin/sh -s"]


def collect(host=None, *, wifi=False):
    probe = WIFI_QUERY + "\n" if wifi else PROBE
    proc = subprocess.run(command(host), input=probe.encode("ascii"), stdout=subprocess.PIPE,
                          check=True, timeout=30)
    if wifi:
        return wifi_report(proc.stdout)
    lines = proc.stdout.decode("ascii").splitlines()
    if len(lines) != len(FIELDS) or not all(
            re.fullmatch(" ".join(field + r"=[0-9]{1,6}" for field in fields), line)
            for line, fields in zip(lines, FIELDS)):
        raise ValueError("unexpected macOS status report")
    return "\n".join(lines)


_LAN = tuple(map(ipaddress.IPv4Network, ("10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16")))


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
        if address is None or not any(address in net for net in _LAN) or str(address) != host:
            raise ValueError("Use a single private LAN IPv4 address from the phone.")
    if not re.fullmatch(r"SHA256:[a-zA-Z0-9+/]{43}", fingerprint):
        raise ValueError("Copy the full SHA256 fingerprint shown by sh /var/ngpu/net.")
    # Never pass scan output directly to a known_hosts parser. Only one public
    # key for this exact address may be presented to ssh-keygen, with no options.
    result = subprocess.run(["ssh-keyscan", "-4", "-T", "5", "-t", "ed25519", *port_args, host],
                            stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                            timeout=10, check=True)
    row = result.stdout.strip()
    if not re.fullmatch(re.escape(host_field.encode()) + rb" ssh-ed25519 [A-Za-z0-9+/]{68}", row):
        raise ValueError("Expected one ED25519 host key from the specified address.")
    result = subprocess.run(["ssh-keygen", "-E", "sha256", "-lf", "-"],
                            input=row.split(b" ", 1)[1] + b" nx729j\n", stdout=subprocess.PIPE,
                            stderr=subprocess.DEVNULL, timeout=5, check=True)
    if result.stdout.split() != [b"256", fingerprint.encode(), b"nx729j", b"(ED25519)"]:
        raise ValueError("Host fingerprint mismatch. Check the ED25519 fingerprint on the phone.")
    return row + b"\n"


def connect(target, fingerprint, via_usbmux=None, *, board_report=False, wifi=False):
    """Pin one session to the verified key. Reports request one fixed command."""
    if board_report and wifi:
        raise ValueError("Request one report per connection.")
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
                   "ForwardAgent=no", "ForwardX11=no", "ConnectTimeout=10")
        args = ["ssh", "-F", "none", "-4", "-T" if board_report or wifi else "-t"]
        if via_usbmux is not None:
            args.extend(["-p", str(via_usbmux), "-o", "NoHostAuthenticationForLocalhost=no"])
        for option in options:
            args.extend(["-o", option])
        if board_report or wifi:
            # No shell prompt, PTY, uploaded script or arbitrary command.
            # Leave password prompts to the user's OpenSSH console. Never
            # display raw SSH stdout, even on malformed login banners.
            query = WIFI_QUERY if wifi else "/usr/sbin/sysctl -n kern.rm8"
            result = subprocess.run([*args, "-n", target, query],
                                    cwd=known.parent, stdout=subprocess.PIPE, timeout=90)
            if result.returncode:
                return result.returncode
            if wifi:
                print(wifi_report(result.stdout))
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
    mode.add_argument("--connect", metavar="USER@IP", help="interactive OpenSSH over LAN or an existing USBMux forward")
    parser.add_argument("--via-usbmux", metavar="PORT",
                        help="use an existing 127.0.0.1 forward (port 1-65535 except 22) with --connect USER@127.0.0.1. "
                             "Does not create the forward, pair devices or start services. USBMux is unverified on NX729J.")
    parser.add_argument("--fingerprint", metavar="SHA256:...", help="ED25519 fingerprint shown by sh /var/ngpu/net")
    parser.add_argument("--wifi", action="store_true",
                        help="only read WCN7850 counters (kern.wcn) and exit, without opening a shell prompt")
    args = parser.parse_args(argv)
    if (args.connect is None) != (args.fingerprint is None):
        parser.error("--connect and --fingerprint are required together")
    if args.via_usbmux is not None and args.connect is None:
        parser.error("--via-usbmux requires --connect USER@127.0.0.1 and --fingerprint")
    if args.connect is not None:
        try:
            return connect(args.connect, args.fingerprint, args.via_usbmux, wifi=args.wifi)
        except ValueError as exc:
            raise SystemExit(str(exc)) from None
        except (OSError, subprocess.SubprocessError) as exc:
            link = "USBMux forward" if args.via_usbmux is not None else "LAN"
            raise SystemExit(f"OpenSSH failed ({type(exc).__name__}). Check the OpenSSH client, {link} and Remote Login.") from None
    try:
        print(collect(args.ssh, wifi=args.wifi))
    except (OSError, ValueError, subprocess.SubprocessError) as exc:
        raise SystemExit(f"Unable to read macOS status ({type(exc).__name__}). Check the SSH host and login.") from None


if __name__ == "__main__":
    raise SystemExit(main())
