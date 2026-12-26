"""USBMux forwarding integration against a loopback fixture with synthetic IDs only."""
from contextlib import redirect_stderr, redirect_stdout
import io
from pathlib import Path
import plistlib
import runpy
import socket
import socketserver
import struct
import subprocess
import threading
import unittest
from unittest.mock import Mock, patch


SCRIPT = Path(__file__).resolve().parents[1] / "scripts/nx729j-usb-ssh.py"
HEADER = struct.Struct("<IIII")
USER = "test_user"
PRINT = "SHA256:" + "x" * 43
SERIAL = "SYNTHETIC-PRIVATE-ID"


def device(number=37, kind="USB", serial=SERIAL):
    return {"DeviceID": number, "MessageType": "Attached",
            "Properties": {"DeviceID": number, "ConnectionType": kind, "SerialNumber": serial}}


def read_exact(sock, count):
    data = bytearray()
    while len(data) < count:
        block = sock.recv(count - len(data))
        if not block:
            raise EOFError("short fixture request")
        data.extend(block)
    return bytes(data)


class Peer(socketserver.BaseRequestHandler):
    def handle(self):
        sock = self.request
        sock.settimeout(3)
        test = self.server.test
        length, version, code, tag = HEADER.unpack(read_exact(sock, HEADER.size))
        test.assertEqual((version, code), (1, 8))
        test.assertTrue(HEADER.size < length < 65536)
        msg = plistlib.loads(read_exact(sock, length - HEADER.size))
        kind = msg["MessageType"]
        test.events.append(kind)
        if kind == "ListDevices":
            reply = {"DeviceList": test.devices}
        else:
            test.assertEqual(kind, "Connect")
            test.assertEqual(msg["DeviceID"], 37)
            test.assertEqual(msg["PortNumber"], socket.htons(22))
            reply = {"MessageType": "Result", "Number": test.result}
        body = plistlib.dumps(reply)
        if test.bad_reply == "plist":
            body = b"invalid reply"
        if test.bad_reply == "tag":
            tag ^= 1
        frame = HEADER.pack(len(body) + HEADER.size, version, code, tag) + body
        if test.bad_reply == "short":
            frame = frame[:-1]
        if test.bad_reply == "oversized":
            frame = HEADER.pack((1 << 20) + 1, version, code, tag)
        sock.sendall(frame[:7])
        sock.sendall(frame[7:])
        if kind == "Connect" and type(test.result) is int and test.result == 0:
            # Raw bytes after the plist response must reach only this client.
            request = read_exact(sock, 6)
            sock.sendall(b"reply:" + request)


class Mux(socketserver.ThreadingTCPServer):
    def handle_error(self, request, client_address):
        # Make worker-thread failures visible without printing the request.
        self.test.errors.append("unexpected request or disconnect")


class UsbMux(unittest.TestCase):
    def setUp(self):
        self.devices = [device()]
        self.events, self.errors = [], []
        self.bad_reply = None
        self.result = 0
        self.output = io.StringIO()
        self.enterContext(redirect_stdout(self.output))
        self.enterContext(redirect_stderr(self.output))
        server = Mux(("127.0.0.1", 0), Peer)
        server.test = self
        thread = threading.Thread(target=server.serve_forever, args=(0.01,), daemon=True)
        thread.start()
        self.addCleanup(self.check_fixture)
        self.addCleanup(server.server_close)
        self.addCleanup(thread.join, 2)
        self.addCleanup(server.shutdown)
        self.mux = server.server_address
        # Even a broken MUX override must never reach a real daemon. The only
        # other permitted socket is a fresh loopback listener from serve().
        allowed = {self.mux}
        bind, dial = socket.socket.bind, socket.socket.connect

        def bind_ephemeral(sock, address):
            self.assertEqual(address, ("127.0.0.1", 0))
            bind(sock, address)
            allowed.add(sock.getsockname())

        def dial_fixture(sock, address):
            self.assertIn(address, allowed)
            return dial(sock, address)

        self.enterContext(patch.object(socket.socket, "bind", bind_ephemeral))
        self.enterContext(patch.object(socket.socket, "connect", dial_fixture))
        self.enterContext(patch.object(socket.socket, "connect_ex", side_effect=AssertionError))
        self.enterContext(patch.object(subprocess, "Popen", side_effect=AssertionError))
        serve = runpy.run_path(str(SCRIPT))["serve"]
        self.enterContext(patch.dict(serve.__globals__, MUX=self.mux))
        self.serve = serve

    def check_fixture(self):
        self.assertEqual(self.errors, [])
        self.assertNotIn(SERIAL, self.output.getvalue())

    def client(self, user, fingerprint, port):
        self.assertEqual((user, fingerprint), (USER + "@127.0.0.1", PRINT))
        self.assertIs(type(port), int)
        self.assertNotIn(port, (0, 22, self.mux[1]))
        return socket.create_connection(("127.0.0.1", port), timeout=3)

    def exchange(self, args, data):
        with self.client(*args) as sock:
            sock.sendall(data)
            self.assertEqual(read_exact(sock, 12), b"reply:" + data)

    def test_both_clients_forward_binary_and_recheck_single_usb(self):
        self.devices.insert(0, device(91, "Network", "OTHER"))

        def connect(*args):
            self.exchange(args, b"key\x00\xff\n")
            self.exchange(args, b"\xfflogin")
            return 17

        self.assertEqual(self.serve(USER, PRINT, connect), 17)
        self.assertEqual(self.events, ["ListDevices", "ListDevices", "Connect", "ListDevices", "Connect"])

    def test_invalid_user_or_fingerprint_rejected_before_first_list(self):
        connect = Mock()
        for user, fingerprint in (("-bad", PRINT), (USER + "@localhost", PRINT), (USER, PRINT[:-1])):
            with self.assertRaises(ValueError):
                self.serve(user, fingerprint, connect)
        connect.assert_not_called()
        self.assertEqual(self.events, [])

    def test_ambiguous_or_missing_usb_never_runs_client(self):
        conflict = device()
        conflict["Properties"]["DeviceID"] = 38
        for devices in ([], [device(91, "Network")], [device(), device(42, serial="OTHER")],
                        [device(0)], [device(True)], [device(serial="")], [conflict], [device(kind="Unknown")]):
            self.devices = devices
            self.events.clear()
            connect = Mock()
            with self.assertRaises((ValueError, OSError)) as err:
                self.serve(USER, PRINT, connect)
            self.assertNotIn(SERIAL, str(err.exception))
            connect.assert_not_called()
            self.assertEqual(self.events, ["ListDevices"])

    def test_bad_response_never_runs_client(self):
        for self.bad_reply in ("plist", "tag", "short", "oversized"):
            connect = Mock()
            with self.assertRaises((ValueError, OSError)) as err:
                self.serve(USER, PRINT, connect)
            self.assertNotIn(SERIAL, str(err.exception))
            connect.assert_not_called()

    def refused_client(self, *args):
        try:
            with self.client(*args) as sock:
                self.assertEqual(sock.recv(1), b"")
        except (ConnectionResetError, ConnectionAbortedError):
            pass
        return 0  # The proxy must surface its own error even on client success.

    def test_target_changed_after_first_client(self):
        def connect(*args):
            self.exchange(args, b"first!")
            self.devices = [replacement]
            return self.refused_client(*args)

        for replacement in (device(38), device(serial="OTHER"), device(kind="Network")):
            self.devices = [device()]
            self.events.clear()
            with self.assertRaises((ValueError, OSError)) as err:
                self.serve(USER, PRINT, connect)
            self.assertNotIn(SERIAL, str(err.exception))
            self.assertEqual(self.events, ["ListDevices", "ListDevices", "Connect", "ListDevices"])

    def test_mux_rejects_connection(self):
        for self.result in (3, False, "0"):
            self.events.clear()
            with self.assertRaises((ValueError, OSError)) as err:
                self.serve(USER, PRINT, self.refused_client)
            self.assertNotIn(SERIAL, str(err.exception))
            self.assertEqual(self.events, ["ListDevices", "ListDevices", "Connect"])


if __name__ == "__main__":
    unittest.main()
