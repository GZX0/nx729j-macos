# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Windows hardware and SSH transport checks without a network connection."""
from contextlib import ExitStack
from importlib.util import spec_from_file_location, module_from_spec
from pathlib import Path
from types import SimpleNamespace
from unittest import TestCase, main, mock
import base64
import hashlib
import json
import os
import socket
import subprocess
import sys

MOD = spec_from_file_location("nx_ncm_link", Path(__file__).resolve().parents[1]/"scripts/nx729j-ncm-link.py")
link = module_from_spec(MOD)
MOD.loader.exec_module(link)
KEY = b"sample host key for a transport fixture"
FP = "SHA256:" + base64.b64encode(hashlib.sha256(KEY).digest()).decode("ascii").rstrip("=")
IP4 = "169.254.24.7"
IP6 = "fe80::6dc3:5"
TAG = "12345678-1234-4abc-9234-56789abcdef0"


def port(target=IP4):
    return dict(index=9, device=link.DEVICE, parent=link.DEVICE, driver="UsbNcm", guid="{"+TAG+"}",
                mac="02-4e-58-72-9a-02", addresses=["169.254.1.7", "fe80::1%9"], gateways=0,
                neighbors=[dict(address=target, mac="02-4E-58-72-9A-01", state="Reachable")])


class Wire:
    def __init__(self, family, kind):
        assert kind == socket.SOCK_STREAM
        self.family = family
        self.closed = False

    def __enter__(self):
        return self

    def __exit__(self, *args):
        self.closed = True

    def settimeout(self, t):
        assert 0 < t < 10

    def setsockopt(self, level, opt, raw):
        assert opt == 31
        if self.family == socket.AF_INET:
            assert level == socket.IPPROTO_IP and raw == bytes([0, 0, 0, 9])
        else:
            assert level == socket.IPPROTO_IPV6 and raw == bytes([9, 0, 0, 0])
        self.routed = True

    def bind(self, value):
        assert self.routed
        assert value == (("169.254.1.7", 0) if self.family == socket.AF_INET else ("fe80::1", 0, 0, 9))
        self.address = value

    def connect(self, value):
        assert self.address
        assert value == ((IP4, 22) if self.family == socket.AF_INET else (IP6, 22, 0, 9))
        self.peer = value

    def getsockname(self):
        return self.address

    def getpeername(self):
        return self.peer


class Transport:
    def __init__(self, wire):
        self.wire = wire
        self.settings = SimpleNamespace()
        self.done = False

    def start_client(self, timeout):
        assert self.settings.key_types == ("ssh-ed25519",)
        assert self.wire.peer[1] == 22 and not self.wire.closed and timeout == 8

    def get_security_options(self):
        return self.settings

    def get_remote_server_key(self):
        return SimpleNamespace(get_name=lambda: "ssh-ed25519", asbytes=lambda: KEY)

    def is_active(self):
        return not self.done

    def close(self):
        assert not self.done
        self.done = True


class NcmLink(TestCase):
    def test_exact_pnp(self):
        valid = link.select([port()])
        self.assertEqual(valid[0], 9)
        self.assertEqual(tuple(map(str, valid[2])), ("169.254.1.7", "fe80::1"))
        self.assertEqual(link.select([dict(port(), device=r"USB\VID_1209&PID_0001&MI_00\7&1724&0&00")]), valid)
        for rows in ([], [port(), port()], port(), None):
            with self.assertRaises(ValueError):
                link.select(rows)
        for k, bad in dict(index=[0, True, 2**31], device=[link.DEVICE+"X", r"USB\VID_1209&PID_0001&MI_01\7"],
                           parent=[link.DEVICE+"X", link.DEVICE[:-3]+"ACM"], driver=["WinUSB", "usbser", "Remote"],
                           guid=["bad", "0"*32], gateways=[1, "0"], mac=[link.PHONE, "02:4E:58:72:9A:03"],
                           addresses=[["192.168.0.3"], ["fe80::9%7"], ["fe80::"], ["169.254.255.1"]]).items():
            for b in bad:
                with self.subTest(k=k, b=b), self.assertRaises(ValueError):
                    link.select([dict(port(), **{k:b})])

    def test_reject_alias_and_different_interface(self):
        for ip in ("fe80::1", "169.254.1.7"):
            with self.assertRaises(ValueError):
                link.select([port()], link.address(ip))
        peer = link.address(IP6)
        with self.assertRaises(ValueError):
            link.select([dict(port(), addresses=[IP4])], peer)
        tag = link.select([port()], peer)
        for bad in (dict(index=5, addresses=["fe80::1%5"]),
                    dict(guid="1"*32), dict(addresses=["fe80::12%9"]),
                    dict(neighbors=[]), dict(neighbors=port(IP6)["neighbors"]*2)):
            with self.assertRaises(ValueError):
                link.check_neighbor([dict(port(IP6), **bad)], peer, tag)
        for bad in (dict(address=IP6+'%7'), dict(address=IP4), dict(mac=link.PEER), dict(state="Failed")):
            r = port(IP6)
            r["neighbors"][0].update(bad)
            with self.assertRaises(ValueError):
                link.check_neighbor([r], peer, tag)

    def test_scoped_destinations_only(self):
        with mock.patch.object(link, "query") as get:
            for ip in ("", "loopback", "::1", "127.0.0.1", "100.73.16.19", "169.254.0.1",
                       "fe80::1%1", "fe80:1::3", IP6+";echo", IP4+"/16", "169.254.255.254"):
                with self.assertRaises(ValueError):
                    link.prove(ip, FP)
            with self.assertRaises(ValueError):
                link.prove(IP4, FP[1:])
            get.assert_not_called()

    def test_windows_query(self):
        p = SimpleNamespace(returncode=0, stdout=json.dumps([port()]).encode("utf-8-sig"))
        with mock.patch.object(link.sys, "platform", "win32"), \
                mock.patch.dict(os.environ, SystemRoot="C:/Windows"), \
                mock.patch.object(link.subprocess, "run", return_value=p) as run:
            self.assertEqual(link.query(link.address(IP4)), [port()])
            argv = run.call_args[0][0]
            self.assertEqual(argv[-2], "-Command")
            self.assertIn("$probe='"+IP4+"'", argv[-1])
            self.assertNotRegex(argv[-1], r"(?i)\b(?:set|remove|add|new|start|invoke|restart)-\w")
            self.assertIs(run.call_args[1]["stdin"], subprocess.DEVNULL)
            p.returncode = 1
            with self.assertRaises(ValueError):
                link.query()

    def test_socket_and_pinned_transport(self):
        for dest, failure in ((IP4, ""), (IP6, ""), (IP4, "wrong-key"), (IP6, "lost-before"), (IP4, "lost-after")):
            with self.subTest(dest=dest, failure=failure), ExitStack() as s:
                seq = [[port(dest)] for _ in range(3)]
                if failure.startswith("lost"):
                    seq[1 if failure.endswith("before") else 2][0]["neighbors"] = []
                calls = s.enter_context(mock.patch.object(link, "query", side_effect=seq))
                wires, sessions = [], []
                def network(*args):
                    wires.append(Wire(*args))
                    return wires[-1]
                def ssh(wire):
                    sessions.append(Transport(wire))
                    return sessions[-1]
                s.enter_context(mock.patch.object(link.socket, "socket", side_effect=network))
                s.enter_context(mock.patch.dict(sys.modules, paramiko=SimpleNamespace(Transport=ssh)))
                if failure:
                    with self.assertRaises(ValueError):
                        link.prove(dest, FP if failure!="wrong-key" else "SHA256:"+'B'*43)
                else:
                    self.assertEqual(link.prove(dest, FP), (9, 4 if dest==IP4 else 6))
                self.assertEqual(calls.call_count, 2 if failure in ("wrong-key", "lost-before") else 3)
                self.assertEqual(len(wires), 1)
                self.assertTrue(wires[0].closed)
                self.assertEqual(len(sessions), int(failure!="lost-before"))
                if sessions:
                    self.assertTrue(sessions[0].done)


if __name__ == "__main__":
    main()
