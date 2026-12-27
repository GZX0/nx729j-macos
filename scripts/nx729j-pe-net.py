#!/usr/bin/env python3
"""Query the RAM-only NX729J Linux PE over its fixed USB-ECM link."""
import argparse
import socket
import sys


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("command", nargs="?", default="status",
                        choices=("status", "window", "messages", "slots", "wcn", "touch", "fastboot"))
    parser.add_argument("--host", default="172.16.42.1")
    parser.add_argument("--port", type=int, default=2222)
    args = parser.parse_args()
    with socket.create_connection((args.host, args.port), timeout=5) as sock:
        sock.settimeout(5)
        greeting = sock.recv(256)
        if greeting:
            sys.stdout.buffer.write(greeting)
        sock.sendall((args.command + "\n").encode("ascii"))
        while True:
            try:
                chunk = sock.recv(65536)
            except socket.timeout:
                break
            if not chunk:
                break
            sys.stdout.buffer.write(chunk)
            sys.stdout.buffer.flush()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
