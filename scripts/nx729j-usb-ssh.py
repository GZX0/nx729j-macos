#!/usr/bin/env python3
"""Open SSH over a single USB device already recognized by Windows USBMux.

Requires a working device-mode macOS USB stack, Apple Mobile Device service
and Remote Login. No pairing, service changes, or listening on LAN interfaces.
The two connections are the ED25519 host key check and interactive OpenSSH.
"""
import argparse
import contextlib
from pathlib import Path
import plistlib
import re
import runpy
import select
import socket
import struct
import subprocess
import threading


# libimobiledevice/libusbmuxd: include/usbmuxd-proto.h and src/libusbmuxd.c.
# The message header is little endian. PortNumber alone uses network order.
MUX = ("127.0.0.1", 27015)
HEADER = struct.Struct("<IIII")


def read_exact(sock, size):
    data = bytearray()
    while len(data) < size:
        part = sock.recv(size - len(data))
        if not part:
            raise ValueError("Incomplete USBMux response.")
        data.extend(part)
    return bytes(data)


def request(sock, operation, **fields):
    packet = plistlib.dumps(dict(MessageType=operation, ProgName="nx729j-ssh",
                                 ClientVersionString="nx729j-ssh/1", kLibUSBMuxVersion=3, **fields))
    sock.sendall(HEADER.pack(len(packet) + HEADER.size, 1, 8, 1) + packet)
    size, version, kind, tag = HEADER.unpack(read_exact(sock, HEADER.size))
    if (version, kind, tag) != (1, 8, 1) or not HEADER.size < size <= 1024 * 1024:
        raise ValueError("Unexpected USBMux header.")
    payload = read_exact(sock, size - HEADER.size)
    try:
        response = plistlib.loads(payload)
    except Exception:
        raise ValueError("Malformed USBMux response.") from None
    if not isinstance(response, dict):
        raise ValueError("Unexpected USBMux response.")
    return response


def usb_device():
    with socket.create_connection(MUX, timeout=4) as ctrl:
        devices = request(ctrl, "ListDevices").get("DeviceList")
    if not isinstance(devices, list):
        raise ValueError("No USBMux device list.")
    candidates = []
    for device in devices:
        props = device.get("Properties") if isinstance(device, dict) else None
        if not isinstance(props, dict):
            raise ValueError("Malformed USBMux device entry.")
        if props.get("ConnectionType") == "Network":
            continue
        if props.get("ConnectionType") != "USB":
            raise ValueError("Unexpected USBMux transport.")
        number = device.get("DeviceID")
        serial = props.get("SerialNumber")
        if (type(number) is not int or not 0 < number <= 0xffffffff
                or props.get("DeviceID", number) != number or not isinstance(serial, str)
                or not 1 <= len(serial) <= 256):
            raise ValueError("Invalid USB device information.")
        candidates.append((number, serial))
    if len(candidates) != 1:
        raise ValueError("Connect only the NX729J. USBMux must report exactly one USB device.")
    # Kept in memory only, to reject replug or a different phone mid-session.
    return candidates[0]


def relay(local, remote, stop):
    local.settimeout(10)
    remote.settimeout(10)
    while not stop.is_set():
        ready, _, _ = select.select([local, remote], [], [], 0.2)
        for source in ready:
            data = source.recv(65536)
            if not data:
                return
            (remote if source is local else local).sendall(data)


def serve(user, fingerprint, connect):
    if not re.fullmatch(r"[a-zA-Z0-9_][\w.-]*", user, re.ASCII):
        raise ValueError("Use the local macOS account short name.")
    if not re.fullmatch(r"SHA256:[a-zA-Z0-9+/]{43}", fingerprint):
        raise ValueError("Use the full ED25519 fingerprint displayed on the phone.")
    device = usb_device()
    stop = threading.Event()
    errors = []
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as listener:
        if hasattr(socket, "SO_EXCLUSIVEADDRUSE"):
            listener.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
        listener.bind(("127.0.0.1", 0))
        listener.listen(1)
        listener.settimeout(0.2)
        port = listener.getsockname()[1]

        def worker():
            try:
                for attempt in range(2):
                    while not stop.is_set():
                        try:
                            client, _ = listener.accept()
                        except socket.timeout:
                            continue
                        break
                    else:
                        return
                    if attempt:
                        listener.close()
                    with client:
                        if usb_device() != device:
                            raise ValueError("USB device changed. Verify the connection.")
                        with socket.create_connection(MUX, timeout=4) as tunnel:
                            answer = request(tunnel, "Connect", DeviceID=device[0], PortNumber=socket.htons(22))
                            if (answer.get("MessageType") != "Result" or type(answer.get("Number")) is not int
                                    or answer["Number"] != 0):
                                raise ValueError("USBMux could not reach Remote Login on the phone.")
                            # ssh-keyscan can close immediately after receiving the public key.
                            with contextlib.suppress(ConnectionResetError, ConnectionAbortedError, BrokenPipeError):
                                relay(client, tunnel, stop)
            except (OSError, ValueError) as exc:
                errors.append(exc)
                listener.close()

        thread = threading.Thread(target=worker, daemon=True)
        thread.start()
        try:
            code = connect(user + "@127.0.0.1", fingerprint, port)
        finally:
            stop.set()
            thread.join(timeout=11)
            if errors:
                raise errors[0] from None
            if thread.is_alive():
                raise OSError("USBMux relay did not exit.")
    return code


def main():
    cli = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    cli.add_argument("user", help="macOS account short name")
    cli.add_argument("--fingerprint", required=True, help="ED25519 fingerprint from sh /var/ngpu/net")
    args = cli.parse_args()
    connect = runpy.run_path(str(Path(__file__).with_name("nx729j-live.py")))["connect"]
    try:
        return serve(args.user, args.fingerprint, connect)
    except ValueError as exc:
        raise SystemExit(str(exc)) from None
    except (OSError, subprocess.SubprocessError):
        raise SystemExit("Check Windows USBMux, the USB cable, OpenSSH and Remote Login on the phone.") from None


if __name__ == "__main__":
    raise SystemExit(main())
