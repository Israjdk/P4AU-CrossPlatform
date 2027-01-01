#!/usr/bin/env python3
"""Tests for tools/p4au_pc_textures.py (PC FPAC decryption, HIP conversion and Switch PAC rebuild)."""
from __future__ import annotations

import struct
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
TOOLS = ROOT / "tools"
if str(TOOLS) not in sys.path:
    sys.path.insert(0, str(TOOLS))

import p4au_pc_textures as pct  # noqa: E402


def make_hip(body: bytes, *, switch: bool) -> bytes:
    header = bytearray(0x40)
    header[:4] = b"HIP\0"
    struct.pack_into("<I", header, 0x04, 0x125)
    size = 0x40 + (0 if switch else 0x400) + len(body)
    struct.pack_into("<I", header, 0x08, size)
    struct.pack_into("<I", header, 0x0C, 0 if switch else 0x100)
    struct.pack_into("<I", header, 0x10, 64)
    struct.pack_into("<I", header, 0x14, 64)
    header[0x18:0x1B] = b"\x01\x01\x01"
    header[0x1B] = 0x22 if switch else 0x20
    struct.pack_into("<I", header, 0x1C, 0x20)
    header[0x20:0x28] = struct.pack("<II", 16, 16)
    return bytes(header) + (b"" if switch else bytes(range(256)) * 4) + body


def make_pac(entries, *, version: int, data_off: int = 0x80) -> bytes:
    namelen = 20
    count = len(entries)
    stride = (data_off - 32) // count
    table = bytearray()
    data = bytearray()
    for i, (name, blob) in enumerate(entries):
        while len(data) % 16:
            data.append(0)
        raw = name.encode()
        table += raw + b"\0" * (namelen - len(raw))
        table += struct.pack("<III", i, len(data), len(blob))
        table += b"\0" * (stride - namelen - 12)
        data += blob
    header = struct.pack(
        "<4sIIIIIII", b"FPAC", data_off, data_off + len(data), count, version, namelen, 0, 0
    )
    return header + bytes(table) + bytes(data)


class PcTextureToolTests(unittest.TestCase):
    def test_fpac_roundtrip(self):
        entries = [("a.hip", b"HIP\0" + b"a" * 20), ("b.hip", b"HIP\0" + b"b" * 31)]
        pac = make_pac(entries, version=17)
        header, parsed = pct.parse_fpac(pac)
        self.assertEqual(header["version"], 17)
        self.assertEqual(parsed, entries)
        self.assertEqual(pct.build_fpac(header, parsed), pac)

    def test_decrypt_xor_offset(self):
        plain = make_pac([("a.hip", make_hip(b"pixels", switch=False))], version=1)
        off = 5
        key = pct.PC_KEY
        enc = bytes(b ^ key[(off + i) % len(key)] for i, b in enumerate(plain))
        self.assertNotEqual(enc[:4], b"FPAC")
        self.assertEqual(pct.decrypt_pc_file(enc), plain)
        self.assertEqual(pct.decrypt_pc_file(plain), plain)

    def test_convert_hip_strips_palette_and_flags(self):
        pc = make_hip(b"body", switch=False)
        sw = pct.convert_hip_pc_to_switch(pc)
        body = b"body"
        self.assertEqual(sw[:4], b"HIP\0")
        self.assertEqual(struct.unpack_from("<I", sw, 0x08)[0], 0x40 + len(body))
        self.assertEqual(struct.unpack_from("<I", sw, 0x0C)[0], 0)
        self.assertEqual(sw[0x1B], 0x22)
        self.assertEqual(sw[0x40:], body)
        self.assertEqual(pct.convert_hip_pc_to_switch(sw), sw)

    def test_convert_pac_replaces_only_changed_entries(self):
        body_a = b"same"
        body_b_old = b"old!"
        body_b_new = b"new!"
        sw_entries = [("a.hip", make_hip(body_a, switch=True)), ("b.hip", make_hip(body_b_old, switch=True))]
        pc_entries = [("a.hip", make_hip(body_a, switch=False)), ("b.hip", make_hip(body_b_new, switch=False))]
        sw_pac = make_pac(sw_entries, version=17)
        pc_pac = make_pac(pc_entries, version=1)
        off = 5
        enc = bytes(b ^ pct.PC_KEY[(off + i) % len(pct.PC_KEY)] for i, b in enumerate(pc_pac))
        out, changed = pct.convert_pc_to_switch(enc, sw_pac)
        self.assertEqual(changed, ["b.hip"])
        _, parsed = pct.parse_fpac(out)
        self.assertEqual(parsed[0][1], sw_entries[0][1])  # untouched entry copied from base
        self.assertEqual(parsed[1][1][0x40:], body_b_new)
        self.assertEqual(parsed[1][1][0x1B], 0x22)


if __name__ == "__main__":
    unittest.main(verbosity=2)
