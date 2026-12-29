#!/usr/bin/env python3
"""Protocol tests for the embedded rollback-netplay UDP relay (tools/p4au_dedicated_server.py)."""
from __future__ import annotations

import socket
import struct
import sys
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
TOOLS = ROOT / "tools"
if str(TOOLS) not in sys.path:
    sys.path.insert(0, str(TOOLS))

import p4au_dedicated_server as dedicated  # noqa: E402


MAGIC = 0x524C5901
REG_HOST, REG_JOIN, PAIRED, WAITING, REFUSED, LIST_ROOMS, ROOM_LIST = 1, 2, 3, 4, 5, 6, 7


def hdr(typ, seq=1):
    return struct.pack("<IB3xI", MAGIC, typ, seq)


def room32(name):
    raw = name.encode("utf-8")[:31]
    return raw + b"\0" * (32 - len(raw))


def decode_hdr(raw):
    magic, typ, seq = struct.unpack_from("<IB3xI", raw, 0)
    return magic, typ, seq


class NetplayRelayTests(unittest.TestCase):
    def setUp(self):
        self.relay = dedicated.NetplayRelay("127.0.0.1", 0)
        self.relay.start()
        self.addr = ("127.0.0.1", self.relay.port)
        self.host = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.client = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.other = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        for s in (self.host, self.client, self.other):
            s.bind(("127.0.0.1", 0))
            s.settimeout(1.0)

    def tearDown(self):
        for s in (self.host, self.client, self.other):
            s.close()
        self.relay.stop()

    def test_pairing_forward_and_listing(self):
        h, c = self.host, self.client
        h.sendto(hdr(REG_HOST) + room32("sala1"), self.addr)
        magic, typ, _ = decode_hdr(h.recv(2048))
        self.assertEqual((magic, typ), (MAGIC, WAITING))

        # ListRooms shows the waiting room.
        self.other.sendto(hdr(LIST_ROOMS), self.addr)
        listing = self.other.recv(4096)
        magic, typ, _ = decode_hdr(listing)
        self.assertEqual((magic, typ), (MAGIC, ROOM_LIST))
        self.assertGreaterEqual(listing[12], 1)
        self.assertIn(b"sala1", listing)

        c.sendto(hdr(REG_JOIN) + room32("sala1"), self.addr)
        _m, th, _ = decode_hdr(h.recv(2048))
        _m, tc, _ = decode_hdr(c.recv(2048))
        self.assertEqual((th, tc), (PAIRED, PAIRED))

        # Third peer gets refused as full.
        self.other.sendto(hdr(REG_JOIN) + room32("sala1"), self.addr)
        private_addr = None
        raw = self.other.recv(2048)
        magic, typ, _ = decode_hdr(raw)
        self.assertEqual((magic, typ), (MAGIC, REFUSED))
        self.assertEqual(raw[44], 1)

        # Unknown room is refused with status 2 (no host).
        spare = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        spare.bind(("127.0.0.1", 0))
        spare.settimeout(1.0)
        try:
            spare.sendto(hdr(REG_JOIN) + room32("nope"), self.addr)
            raw = spare.recv(2048)
            self.assertEqual(decode_hdr(raw)[1], REFUSED)
            self.assertEqual(raw[44], 2)
        finally:
            spare.close()

        # Game traffic (any non-RLY magic) is forwarded to the other paired peer.
        game = b"NXNP" + bytes(range(64))
        h.sendto(game, self.addr)
        got, src = c.recvfrom(2048)
        self.assertEqual(got, game)
        self.assertEqual(src, self.addr)
        c.sendto(b"NXNPback", self.addr)
        got, src = h.recvfrom(2048)
        self.assertEqual(got, b"NXNPback")
        del private_addr

    def test_latency_forwarding(self):
        relay = dedicated.NetplayRelay("127.0.0.1", 0, latency_ms=40, jitter_ms=0)
        relay.start()
        try:
            addr = ("127.0.0.1", relay.port)
            h = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            c = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            h.bind(("127.0.0.1", 0))
            c.bind(("127.0.0.1", 0))
            h.settimeout(1.0)
            c.settimeout(1.0)
            try:
                h.sendto(hdr(REG_HOST) + room32("lat"), addr)
                h.recv(2048)
                c.sendto(hdr(REG_JOIN) + room32("lat"), addr)
                h.recv(2048)
                c.recv(2048)
                t0 = time.monotonic()
                h.sendto(b"NXNPping", addr)
                self.assertEqual(c.recv(2048), b"NXNPping")
                dt = time.monotonic() - t0
                self.assertGreaterEqual(dt, 0.025)
            finally:
                h.close()
                c.close()
        finally:
            relay.stop()


if __name__ == "__main__":
    unittest.main(verbosity=2)
