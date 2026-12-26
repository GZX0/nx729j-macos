"""Synthetic Windows ACM endpoints and one loopback listener. Never open a real COM port."""
from contextlib import redirect_stderr, redirect_stdout
import io
from pathlib import Path
import runpy
import socket
import subprocess
import threading
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch


SCRIPT = Path(__file__).resolve().parents[1] / "scripts/nx729j-acm-ssh.py"
USER = "test_user"
PRINT = "SHA256:" + "x" * 43
CLI = [USER, "--port", "com7", "--fingerprint", PRINT]
GREETING = b"SSH-2.0-test\r\n"
KEY = b"ssh-ed25519 " + b"A" * 68


def device(name="COM7", vid=0x1209, pid=1, serial="NX729JACM", location="1-2"):
    return SimpleNamespace(device=name, vid=vid, pid=pid, serial_number=serial,
                           location=location, hwid="private-marker")


class Wire:
    def __init__(self, test, *, port, baudrate, timeout, write_timeout):
        test.assertIsNone(port)
        test.assertEqual(baudrate, 115200)
        test.assertTrue(0 < timeout < 1 and 0 < write_timeout <= 5)
        self.test = test
        self.events = []
        test.sessions.append(self.events)
        self.buffer = bytearray(b"stale data")

    def open(self):
        self.test.assertEqual(self.port, "COM7")
        self.test.assertFalse(self.rts)
        self.events.append("open")
        if self.test.problem == "busy":
            raise OSError("private-marker")

    @property
    def in_waiting(self):
        if self.test.problem == "unplug":
            raise OSError("private-marker")
        return len(self.buffer)

    def reset_input_buffer(self):
        self.events.append("purge")
        self.buffer.clear()

    def set_dtr(self, value):
        self.events.append("high" if value else "low")
        if value and not (self.test.problem == "silent" and len(self.test.sessions) == 2):
            self.buffer.extend(GREETING)

    dtr = property(fset=set_dtr)

    def read(self, count):
        count = min(count, 3)
        chunk = bytes(self.buffer[:count])
        del self.buffer[:count]
        return chunk

    def write(self, chunk):
        if self.test.problem == "short":
            return len(chunk) - 1
        self.buffer.extend(chunk)
        return len(chunk)

    def close(self):
        self.events.append("closed")


def receive(sock, count):
    data = bytearray()
    while len(data) < count:
        chunk = sock.recv(count - len(data))
        if not chunk:
            raise EOFError
        data.extend(chunk)
    return bytes(data)


class AcmClient(unittest.TestCase):
    cycle = ["low", "open", "purge", "high", "low", "closed"]

    def setUp(self):
        script = runpy.run_path(str(SCRIPT))
        self.serve, self.main = script["serve"], script["main"]
        self.problem = None
        self.ports = Mock(return_value=[device(), device("COM8", vid=0x2345)])
        self.sessions = []
        self.api = Mock(return_value=(lambda **kw: Wire(self, **kw), self.ports))
        self.enterContext(patch.dict(self.serve.__globals__, serial_api=self.api, DTR_LOW=0.001))
        self.output = io.StringIO()
        self.enterContext(redirect_stderr(self.output))
        self.enterContext(redirect_stdout(self.output))
        self.enterContext(patch.object(subprocess, "Popen", side_effect=AssertionError))
        self.listeners = []
        bind, dial = socket.socket.bind, socket.socket.connect

        def bind_local(sock, address):
            self.assertEqual(address, ("127.0.0.1", 0))
            bind(sock, address)
            self.listeners.append(sock)

        def dial_local(sock, address):
            self.assertEqual(address, self.listeners[-1].getsockname())
            return dial(sock, address)

        self.enterContext(patch.object(socket.socket, "bind", bind_local))
        self.enterContext(patch.object(socket.socket, "connect", dial_local))
        self.enterContext(patch.object(socket.socket, "connect_ex", side_effect=AssertionError))

    def tearDown(self):
        self.assertNotIn("private-marker", self.output.getvalue())
        for listener in self.listeners:
            self.assertEqual(listener.fileno(), -1)
        for events in self.sessions:
            self.assertEqual(events[-1], "closed")

    def client(self, port):
        self.assertNotIn(port, (0, 22))
        return socket.create_connection(("127.0.0.1", port), timeout=2)

    def exchange(self, port):
        with self.client(port) as client:
            self.assertEqual(receive(client, len(GREETING)), GREETING)
            raw = b"SSH-2.0-client\r\n" + bytes(range(256))
            client.sendall(raw)
            self.assertEqual(receive(client, len(raw)), raw)

    def test_openssh_checks_key_then_opens_one_interactive_session(self):
        calls, ports = [], []

        def simulate(args, **opts):
            calls.append(args[0])
            if args[0] == "ssh-keygen":
                self.assertEqual(opts["input"], KEY + b" nx729j\n")
                return subprocess.CompletedProcess(args, 0, f"256 {PRINT} nx729j (ED25519)\n".encode())
            port = int(args[args.index("-p") + 1])
            ports.append(port)
            self.exchange(port)
            if args[0] == "ssh-keyscan":
                self.assertEqual(args[-1], "127.0.0.1")
                return subprocess.CompletedProcess(args, 0, f"[127.0.0.1]:{port} ".encode() + KEY + b"\n")
            self.assertEqual(args[-1], USER + "@127.0.0.1")
            self.assertEqual(set(opts), {"cwd"})  # Terminal I/O belongs to OpenSSH.
            self.assertIn("StrictHostKeyChecking=yes", args)
            self.assertEqual(self.listeners[-1].fileno(), -1)
            return subprocess.CompletedProcess(args, 17)

        with patch("subprocess.run", side_effect=simulate):
            self.assertEqual(self.main(CLI), 17)
        self.assertEqual(calls, ["ssh-keyscan", "ssh-keygen", "ssh"])
        self.assertEqual(ports[0], ports[1])
        self.assertEqual(self.sessions, [self.cycle, self.cycle])
        self.assertEqual(self.ports.call_count, 5)

    def test_report_runs_only_fixed_sysctl_and_never_prints_raw_stdout(self):
        report = runpy.run_path(str(Path(__file__).with_name("test_nx729j_status.py")))["WIRE_HW"]
        def simulate(args, **opts):
            if args[0] == "ssh-keygen":
                return subprocess.CompletedProcess(args, 0, f"256 {PRINT} nx729j (ED25519)\n".encode())
            port = int(args[args.index("-p") + 1])
            self.exchange(port)
            if args[0] == "ssh-keyscan":
                return subprocess.CompletedProcess(args, 0, f"[127.0.0.1]:{port} ".encode() + KEY + b"\n")
            self.assertIn("StrictHostKeyChecking=yes", args)
            self.assertEqual(args[-3:], ["-n", USER + "@127.0.0.1", "/usr/sbin/sysctl -n kern.rm8"])
            self.assertIn("-T", args)
            self.assertNotIn("-t", args)
            self.assertEqual(opts["stdout"], subprocess.PIPE)
            self.assertEqual(set(opts), {"timeout", "cwd", "stdout"})
            return subprocess.CompletedProcess(args, 0, report)

        with patch("subprocess.run", side_effect=simulate):
            self.assertEqual(self.main(CLI + ["--report"]), 0)
            self.assertIn("S4G status bit 3 changed", self.output.getvalue())
            report = b"private-marker\n" + report
            with self.assertRaisesRegex(SystemExit, "Raw output withheld"):
                self.main(CLI + ["--report"])
        self.assertEqual(self.sessions, [self.cycle] * 4)

    def test_invalid_arguments_never_enumerate(self):
        connect = Mock()
        for port in ("", "COM0", "COM07", "COM7\n", "COM\uff12", "COM7,COM8", r"\\.\COM7", "loop://", "TCP"):
            with self.subTest(port=port), self.assertRaises(ValueError):
                self.serve(USER, PRINT, port, connect)
        for user, fingerprint in (("-bad", PRINT), ("test@localhost", PRINT), (USER, PRINT[:-1])):
            with self.assertRaises(ValueError):
                self.serve(user, fingerprint, "COM7", connect)
        for args in (CLI + ["--port", "COM7"], CLI[:1] + CLI[3:], CLI[:-2], CLI + ["--password", "bad"]):
            with self.assertRaises(SystemExit):
                self.main(args)
        self.api.assert_not_called()
        connect.assert_not_called()

    def test_missing_other_or_ambiguous_ports_never_open(self):
        connect = Mock()
        for devices in ([], [device("COM3")], [device(vid=0x05c6)], [device(pid=2)], [device(serial=None)],
                        [device(serial="NX729JACM_01")], [device(), device("COM8")], [device(), device(pid=3)]):
            self.ports.return_value = devices
            with self.subTest(devices=devices), self.assertRaises(ValueError):
                self.serve(USER, PRINT, "COM7", connect)
        self.assertEqual(self.sessions, [])
        self.assertEqual(self.listeners, [])
        connect.assert_not_called()

    def disconnected(self, port):
        with self.client(port) as client:
            try:
                if self.problem == "short":
                    client.sendall(b"SSH-2.0-client\r\n")
                while client.recv(1024):
                    pass
            except (ConnectionResetError, ConnectionAbortedError):
                pass

    def test_changed_port_stops_before_dtr(self):
        def connect(target, fingerprint, *, via_usbmux):
            self.exchange(via_usbmux)
            self.disconnected(via_usbmux)
            return 0

        for after_open in (False, True):
            self.sessions.clear()
            self.ports.side_effect = [[device()]] * (4 if after_open else 3) + [[device(location="1-3")]]
            with self.assertRaisesRegex(OSError, "ACM relay failed"):
                self.serve(USER, PRINT, "COM7", connect)
            expected = [self.cycle]
            if after_open:
                expected.append(["low", "open", "closed"])
            self.assertEqual(self.sessions, expected)

    def test_scan_failure_closes_listener_without_second_session(self):
        def connect(target, fingerprint, *, via_usbmux):
            self.exchange(via_usbmux)
            raise ValueError("Host fingerprint mismatch.")

        with self.assertRaisesRegex(ValueError, "mismatch"):
            self.serve(USER, PRINT, "COM7", connect)
        self.assertEqual(self.sessions, [self.cycle])
        with self.assertRaises(KeyboardInterrupt):
            self.serve(USER, PRINT, "COM7", Mock(side_effect=KeyboardInterrupt))
        self.assertEqual(self.sessions, [self.cycle])

    def test_failed_writes_unplug_and_timeouts_lower_dtr(self):
        def connect(target, fingerprint, *, via_usbmux):
            if self.problem in ("silent", "idle"):
                self.exchange(via_usbmux)
            self.disconnected(via_usbmux)
            return 0

        for problem in ("short", "unplug", "timeout", "silent", "idle", "busy"):
            self.sessions.clear()
            self.problem = problem
            settings = dict(SCAN_TIMEOUT=0.1 if problem == "timeout" else 12,
                            GREETING_TIMEOUT=0.1 if problem == "silent" else 10, IDLE_TIMEOUT=0.1)
            with self.subTest(problem=problem), patch.dict(self.serve.__globals__, **settings), \
                    self.assertRaisesRegex(OSError, "ACM relay failed") as err:
                self.serve(USER, PRINT, "COM7", connect)
            self.assertNotIn("private-marker", str(err.exception))
            if problem == "busy":
                self.assertEqual(self.sessions, [["low", "open", "closed"]])
            else:
                self.assertEqual(self.sessions, [self.cycle] * (2 if problem in ("silent", "idle") else 1))

    def test_no_local_client_closes_without_opening_com(self):
        closed = threading.Event()
        original = socket.socket.close

        def signal_close(sock):
            original(sock)
            if sock in self.listeners:
                closed.set()

        def absent(*args, **kwargs):
            self.assertTrue(closed.wait(2))
            return 0

        with patch.dict(self.serve.__globals__, ACCEPT_TIMEOUT=0), \
                patch.object(socket.socket, "close", signal_close), self.assertRaisesRegex(OSError, "ACM relay failed"):
            self.serve(USER, PRINT, "COM7", absent)
        self.assertEqual(self.sessions, [])


if __name__ == "__main__":
    unittest.main()
