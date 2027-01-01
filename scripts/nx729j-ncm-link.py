#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Verify a direct NX729J Windows cable link without login or network edits.

With no arguments, identify the one currently attached NCM interface.
For the two-way test pass one address from 'nx729j-pc.sh network' and
the ED25519 fingerprint independently read on the phone. No discovery,
credential, agent, route, DHCP, firewall or interface configuration.
"""
import argparse
import base64
import hashlib
import hmac
import ipaddress
import json
import os
from pathlib import Path
import re
import socket
import struct
import subprocess
import sys
import uuid

PEER = "024E58729A02"
PHONE = "024E58729A01"
DEVICE = r"USB\VID_1209&PID_0001\NX729JNCM"
V4 = ipaddress.ip_network("169.254.0.0/16")
V6 = ipaddress.ip_network("fe80::/64")
# Query only the test adapter. No display names, serial inventory or other
# adapters' neighbor tables leave this process. MI_xx has a generated
# instance suffix. Always resolve the direct USB parent in that case.
QUERY = r"""
$ErrorActionPreference='Stop'
[Console]::OutputEncoding=[Text.UTF8Encoding]::new($false)
$rows=@()
foreach ($nic in @(Get-NetAdapter -IncludeHidden)) {
    if (([string]$nic.MacAddress -replace '[:-]','') -ne '024E58729A02') { continue }
    if ($nic.Status -ne 'Up' -or $nic.Virtual -or !$nic.ifIndex) { continue }
    $id=[string]$nic.PnPDeviceID
    if ($id -notmatch '^USB\\VID_1209&PID_0001(?:&MI_00)?\\') { continue }
    $live=Get-PnpDevice -PresentOnly -InstanceId $id
    if ($live.Status -ne 'OK' -or $live.Class -ne 'Net') { continue }
    $svc=(Get-PnpDeviceProperty -InstanceId $id -KeyName DEVPKEY_Device_Service).Data
    $parent=$id
    if ($id -match '&MI_00\\') {
        $parent=(Get-PnpDeviceProperty -InstanceId $id -KeyName DEVPKEY_Device_Parent).Data
    }
    $i=[int]$nic.ifIndex
    $ips=@(Get-NetIPAddress -InterfaceIndex $i | Where-Object {
        $_.AddressState -eq 'Preferred' -and !$_.SkipAsSource
    } | ForEach-Object { [string]$_.IPAddress })
    $gw=@(Get-NetRoute -InterfaceIndex $i | Where-Object { $_.DestinationPrefix -in '0.0.0.0/0','::/0' })
    $neighbors=@()
    if ($probe) {
        $neighbors=@(Get-NetNeighbor -InterfaceIndex $i | Where-Object {
            ([string]$_.IPAddress -split '%')[0] -eq $probe
        } | ForEach-Object {
            @{address=[string]$_.IPAddress;mac=[string]$_.LinkLayerAddress;state=[string]$_.State}
        })
    }
    $rows+=@{device=$id;parent=$parent;index=$i;guid=[string]$nic.InterfaceGuid;
             driver=$svc;mac=[string]$nic.MacAddress;addresses=$ips;gateways=$gw.Count;neighbors=$neighbors}
}
ConvertTo-Json -InputObject $rows -Compress -Depth 5
"""


def require(condition, message):
    if not condition:
        raise ValueError(message)


def address(s):
    require(isinstance(s, str) and '%' not in s, "Supply one unscoped link-local address.")
    ip = ipaddress.ip_address(s)
    require((ip in V4 and ip.packed[2] not in (0, 255)) or
            (ip in V6 and ip != V6.network_address), "Address outside the phone USB link.")
    return ip


def query(target=None):
    require(sys.platform == 'win32', "This diagnostic uses Windows NetAdapter and PnP.")
    remote = str(address(str(target))) if target is not None else ''
    code = "$probe='" + remote + "'\n" + QUERY
    exe = Path(os.environ["SystemRoot"]) / 'System32/WindowsPowerShell/v1.0/powershell.exe'
    r = subprocess.run([str(exe), "-NoProfile", "-NonInteractive", "-Command", code],
                       stdin=subprocess.DEVNULL, capture_output=True, timeout=18, check=False)
    require(r.returncode == 0, "Failed to read the Windows interface or PnP properties.")
    return json.loads(r.stdout.decode('utf-8-sig'))


def mac(txt):
    require(isinstance(txt, str) and re.fullmatch(
        r"(?:[0-9A-Fa-f]{2}[:-]){5}[0-9A-Fa-f]{2}|[0-9A-Fa-f]{12}", txt), "Invalid MAC.")
    return re.sub("[:-]", "", txt).upper()


def select(rows, target=None):
    require(type(rows) is list and len(rows) == 1 and type(rows[0]) is dict,
            "Need exactly one active NX729JNCM adapter.")
    r = rows[0]
    i = r.get('index')
    require(type(i) is int and 0 < i < 0x80000000 and type(r.get('gateways')) is int and
            r['gateways'] == 0, "Invalid interface or unexpected default gateway.")
    dev = str(r.get('device')).upper()
    require(str(r.get('parent')).upper() == DEVICE and
            (dev == DEVICE or re.fullmatch(r"USB\\VID_1209&PID_0001&MI_00\\[A-Z0-9_&.-]+", dev))
            and str(r.get('driver')).upper() == 'USBNCM' and mac(r.get('mac')) == PEER,
            "Serial, host MAC or UsbNcm driver mismatch.")
    guid = uuid.UUID(str(r.get("guid")))
    require(guid.int and isinstance(r.get('addresses'), list), "Invalid adapter identity.")
    sources = set()
    for val in r['addresses']:
        require(isinstance(val, str), "Invalid local address.")
        raw, sep, zone = val.partition('%')
        a = address(raw)
        require(not sep or (a.version == 6 and zone == str(i)), "Wrong IPv6 interface.")
        sources.add(a)
    if target is None:
        return i, guid, tuple(sorted(sources, key=lambda x: (x.version, int(x))))
    require(target not in sources, "Refusing a loopback path to the Windows host.")
    local = sorted(x for x in sources if x.version == target.version)
    require(local, "Wait for a matching Windows link-local address.")
    return i, guid, local[0]


def check_neighbor(rows, target, selected):
    require(select(rows, target) == selected, "Cable adapter changed.")
    peers = rows[0].get("neighbors")
    require(type(peers) is list and len(peers) == 1 and type(peers[0]) is dict,
            "No unique neighbor for the phone on the cable.")
    r = peers[0]
    ip, sep, zone = str(r.get("address")).partition("%")
    require(address(ip) == target and (not sep or (target.version == 6 and zone == str(selected[0])))
            and mac(r.get("mac")) == PHONE and r.get("state") in ("Reachable", "Stale", "Delay", "Probe"),
            "Neighbor MAC, address, scope or state mismatch.")


def handshake(sock, expected):
    # No auth calls. Verify only the host key as part of a standard
    # SSH transport negotiation on the already interface-bound socket.
    import paramiko
    session = paramiko.Transport(sock)
    try:
        session.get_security_options().key_types = ('ssh-ed25519',)
        session.banner_timeout = session.handshake_timeout = 6
        session.start_client(timeout=8)
        key = session.get_remote_server_key()
        digest = base64.b64encode(hashlib.sha256(key.asbytes()).digest()).decode('ascii').rstrip('=')
        require(session.is_active() and key.get_name() == 'ssh-ed25519' and
                hmac.compare_digest("SHA256:" + digest, expected), "Phone SSH identity mismatch.")
    finally:
        session.close()


def prove(target, expected):
    require(re.fullmatch(r"SHA256:[a-zA-Z0-9+/]{43}", expected), "Supply the full ED25519 fingerprint.")
    dest = address(target)
    selected = select(query(), dest)
    index, _, src = selected
    v6 = dest.version == 6
    af = socket.AF_INET6 if v6 else socket.AF_INET
    level = socket.IPPROTO_IPV6 if v6 else socket.IPPROTO_IP
    # Winsock IP_UNICAST_IF and IPV6_UNICAST_IF share option 31. Only
    # the IPv4 variant takes a network-order interface index.
    with socket.socket(af, socket.SOCK_STREAM) as wire:
        wire.settimeout(7)
        wire.setsockopt(level, 31, struct.pack('=I' if v6 else '!I', index))
        wire.bind((str(src), 0, 0, index) if v6 else (str(src), 0))
        wire.connect((str(dest), 22, 0, index) if v6 else (str(dest), 22))
        bound = wire.getsockname()
        peer = wire.getpeername()
        require(address(bound[0]) == src and address(peer[0]) == dest and peer[1] == 22 and
                (not v6 or (bound[3] == index and peer[3] == index)), "Wrong socket route.")
        check_neighbor(query(dest), dest, selected)
        handshake(wire, expected)
    check_neighbor(query(dest), dest, selected)
    return index, dest.version


def main(argv=None):
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--address", help="One ipv4 or ipv6 value from the phone (without a zone)")
    cli.add_argument("--fingerprint", help="ED25519 SHA256 value read on the phone")
    a = cli.parse_args(argv)
    if bool(a.address) != bool(a.fingerprint):
        cli.error("Use both --address and --fingerprint or neither.")
    try:
        if a.address:
            i, version = prove(a.address, a.fingerprint)
            print(f"NX729JNCM ifIndex={i} ipv{version} tcp=22 neighbor=matched ed25519=matched login=none")
        else:
            i, _, ips = select(query())
            print(f"NX729JNCM ifIndex={i} windows=" + (",".join(map(str, ips)) or 'pending'))
        return 0
    except (ValueError, subprocess.SubprocessError, OSError, ImportError) as exc:
        print("USB cable check incomplete:", str(exc), file=sys.stderr)
    except Exception as exc:  # Never print remote banner or server-controlled text.
        print("SSH handshake incomplete:", type(exc).__name__, file=sys.stderr)
    return 1


if __name__ == '__main__':
    raise SystemExit(main())
