#!/usr/bin/env python3
"""Open interactive SSH through the NX729J USB ACM interface on Windows.

Start the foreground ACM bridge on the phone first. It must connect only
to 127.0.0.1:22. Specify its COM port and the ED25519 fingerprint displayed
on the phone. Requires pyserial and OpenSSH. A session closes after 15
minutes without traffic in either direction.
"""
import argparse
from contextlib import closing
from functools import partial
from pathlib import Path
import re
import runpy
import select
import socket
import subprocess
import sys
import threading
import time


ACCEPT_TIMEOUT = 15
SCAN_TIMEOUT = 12
GREETING_TIMEOUT = 10
IDLE_TIMEOUT = 15 * 60
IO_TIMEOUT = 3
DTR_LOW = 0.2


def serial_api():
    if sys.platform != "win32":
        raise ValueError("Use a Windows PC connected directly to the phone.")
    try:
        from serial import Serial
        from serial.tools.list_ports import comports
    except ImportError:
        raise ValueError("Install pyserial in this Python environment.") from None
    return Serial, comports


def identify(comports, port):
    ports = list(comports())
    matches = [p for p in ports if (p.vid, p.pid) == (0x1209, 0x0001)]
    if (len(matches) != 1 or matches[0].device.upper() != port
            or sum(p.device.upper() == port for p in ports) != 1
            or matches[0].serial_number != "NX729JACM"):
        raise ValueError("Specify the one NX729J ACM port (USB 1209:0001, serial NX729JACM).")
    # The descriptor is generic. Only the pinned SSH host key authenticates
    # the phone. Compare Windows' location too when available.
    item = matches[0]
    return port, item.serial_number, item.location, item.hwid


def relay(client, wire, stop, scan):
    """Opaque SSH bytes only. A timed-out serial read is not EOF."""
    client.settimeout(IO_TIMEOUT)
    deadline = time.monotonic() + (SCAN_TIMEOUT if scan else GREETING_TIMEOUT)
    greeted = False
    while not stop.is_set():
        if time.monotonic() >= deadline:
            raise TimeoutError("ACM session timed out.")
        pending = min(wire.in_waiting, 4096)
        # Windows select() accepts sockets only. Check both directions even
        # under a continuous stream, without blocking on an empty COM port.
        ready, _, _ = select.select([client], [], [], 0 if pending else 0.01)
        if ready:
            chunk = client.recv(4096)
            if not chunk:
                return
            if wire.write(chunk) != len(chunk):
                raise OSError("Incomplete serial write.")
            if greeted and not scan:
                deadline = time.monotonic() + IDLE_TIMEOUT
        if pending:
            chunk = wire.read(pending)
            if chunk:
                client.sendall(chunk)
                greeted = True
                if not scan:
                    deadline = time.monotonic() + IDLE_TIMEOUT


def serve(user, fingerprint, port, connect):
    if not re.fullmatch(r"[a-zA-Z0-9_][\w.-]*", user, re.ASCII):
        raise ValueError("Use the macOS account short name.")
    if not re.fullmatch(r"SHA256:[a-zA-Z0-9+/]{43}", fingerprint):
        raise ValueError("Use the full ED25519 fingerprint displayed on the phone.")
    if not re.fullmatch(r"COM[1-9][0-9]{0,3}", port, re.ASCII | re.IGNORECASE):
        raise ValueError("Specify one Windows serial port, such as COM7.")
    port = port.upper()
    serial, comports = serial_api()
    identity = identify(comports, port)
    stop = threading.Event()
    errors = []

    def check_port():
        if identify(comports, port) != identity:
            raise ValueError("ACM device changed. Check the phone and port.")

    def session(client, scan):
        check_port()
        # pyserial opens Windows COM ports exclusively. Configure DTR low
        # before open, drop any stale bytes, then start a fresh SSH stream.
        with closing(serial(port=None, baudrate=115200, timeout=0.05, write_timeout=IO_TIMEOUT)) as wire:
            wire.port = port
            wire.dtr = False
            wire.rts = False
            wire.open()
            if stop.wait(DTR_LOW):
                return
            check_port()
            wire.reset_input_buffer()
            try:
                wire.dtr = True
                try:
                    relay(client, wire, stop, scan)
                except (ConnectionResetError, ConnectionAbortedError, BrokenPipeError):
                    # keyscan may disconnect immediately after reading the key.
                    pass
            finally:
                wire.dtr = False

    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as listener:
        if hasattr(socket, "SO_EXCLUSIVEADDRUSE"):
            listener.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
        listener.bind(("127.0.0.1", 0))
        forward = listener.getsockname()[1]
        listener.listen(1)
        listener.settimeout(0.1)

        def worker():
            try:
                for scan in (True, False):
                    deadline = time.monotonic() + ACCEPT_TIMEOUT
                    while not stop.is_set():
                        if time.monotonic() >= deadline:
                            raise TimeoutError("Timed out waiting for OpenSSH.")
                        try:
                            client, _ = listener.accept()
                        except socket.timeout:
                            continue
                        with client:
                            if not scan:
                                listener.close()
                            session(client, scan)
                        break
                    else:
                        return
            except Exception as exc:
                errors.append(exc)
            finally:
                listener.close()

        thread = threading.Thread(target=worker, daemon=True)
        thread.start()
        try:
            return connect(user + "@127.0.0.1", fingerprint, via_usbmux=forward)
        finally:
            stop.set()
            thread.join(timeout=IO_TIMEOUT + 2)
            if thread.is_alive():
                raise OSError("ACM relay did not stop.")
            if errors:
                raise OSError("ACM relay failed. Check the device, COM port and foreground bridge.") from None


def main(argv=None):
    cli = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    cli.add_argument("user", help="macOS account short name")
    cli.add_argument("--report", action="store_true", help="read and decode only kern.rm8, then disconnect")
    cli.add_argument("--port", action="append", required=True, metavar="COM7", help="one NX729J USB ACM port")
    cli.add_argument("--fingerprint", required=True, help="ED25519 fingerprint from sh /var/ngpu/net")
    args = cli.parse_args(argv)
    if len(args.port) != 1:
        cli.error("Specify --port exactly once.")
    connect = runpy.run_path(str(Path(__file__).with_name("nx729j-live.py")))["connect"]
    if args.report:
        connect = partial(connect, board_report=True)
    try:
        return serve(args.user, args.fingerprint, args.port[0], connect)
    except ValueError as exc:
        raise SystemExit(str(exc)) from None
    except (OSError, subprocess.SubprocessError):
        raise SystemExit("Check the ACM port, foreground bridge, Windows OpenSSH and Remote Login.") from None


if __name__ == "__main__":
    raise SystemExit(main())
