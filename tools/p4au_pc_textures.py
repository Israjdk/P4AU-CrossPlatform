#!/usr/bin/env python3
"""Experimental PC -> Switch texture conversion for Persona 4 Arena Ultimax.

P4AU's PC (Steam) asset files use the same FPAC container as the Switch RomFS for character image
archives (`data/char/char_XX_img.pac`), but the PC files are XOR-encrypted on disk and their HIP
images carry an embedded 256-colour palette (the Switch version uses a separate `.hpl` palette and
HIPs without the palette). This tool decrypts a flat PC FPAC archive, converts its modified HIP
entries to the Switch layout and rebuilds the Switch PAC with every untouched entry copied from the
provided Switch base archive, ready to be dropped into a LayeredFS mod.

It is a test tool for flat character image archives (HIP entries); it does not handle palette
(.hpl) changes or arbitrary nested containers yet.

Usage:
  python3 tools/p4au_pc_textures.py list <file>
  python3 tools/p4au_pc_textures.py convert <pc_file> <switch_base.pac> <out.pac>
"""
import argparse
import struct
import sys

PC_KEY = bytes.fromhex(
    "71597aba1022bfbac504089d7390b7fe2995ffe06a013ffbb93a2c6eec1396afffeba473d34e5219e8ad27"
)
FPAC_HEADER = "<4sIIIIIII"
FPAC_HEADER_SIZE = struct.calcsize(FPAC_HEADER)  # 32
HIP_HEADER_SIZE = 0x40
HIP_PALETTE_SIZE = 0x400


def decrypt_pc_file(data: bytes) -> bytes:
    """Decrypt a PC FPAC asset file (or return it unchanged if it is already plain FPAC)."""
    if data[:4] == b"FPAC":
        return data
    for off in range(len(PC_KEY)):
        if all((data[i] ^ PC_KEY[(off + i) % len(PC_KEY)]) == b"FPAC"[i] for i in range(4)):
            return bytes(b ^ PC_KEY[(off + i) % len(PC_KEY)] for i, b in enumerate(data))
    raise ValueError("not a P4AU FPAC file (or unknown PC key offset)")


def parse_fpac(data: bytes, label: str = "file"):
    """Parse a flat FPAC archive into (header dict, [(name, blob), ...])."""
    if len(data) < FPAC_HEADER_SIZE:
        raise ValueError(f"{label}: too small for FPAC")
    magic, data_off, total, count, version, namelen, x, y = struct.unpack_from(FPAC_HEADER, data, 0)
    if magic != b"FPAC":
        raise ValueError(f"{label}: bad FPAC magic {magic!r}")
    if count == 0 or namelen == 0 or data_off < FPAC_HEADER_SIZE:
        raise ValueError(f"{label}: unsupported FPAC header")
    table_len = data_off - FPAC_HEADER_SIZE
    if table_len % count:
        raise ValueError(f"{label}: entry table size is not a multiple of count")
    stride = table_len // count
    if stride < namelen + 12:
        raise ValueError(f"{label}: FPAC entry stride too small for name table")
    entries = []
    for i in range(count):
        eoff = FPAC_HEADER_SIZE + i * stride
        raw_name = data[eoff:eoff + namelen]
        name = raw_name.split(b"\0", 1)[0].decode("latin1")
        idx, foff, size = struct.unpack_from("<III", data, eoff + namelen)
        start = data_off + foff
        end = start + size
        if start < data_off or end > len(data) or end < start:
            raise ValueError(f"{label}: entry {name!r} out of range")
        entries.append((name, data[start:end]))
    header = {
        "magic": magic,
        "data_off": data_off,
        "total": total,
        "count": count,
        "version": version,
        "namelen": namelen,
        "x": x,
        "y": y,
        "stride": stride,
    }
    return header, entries


def build_fpac(template: dict, entries) -> bytes:
    """Rebuild an FPAC with the template's header/table shape and the given [(name, blob), ...]."""
    count = len(entries)
    if count != template["count"]:
        raise ValueError("entry count changed")
    namelen = template["namelen"]
    stride = template["stride"]
    table_len = template["data_off"] - FPAC_HEADER_SIZE
    data = bytearray()
    table = bytearray()
    for i, (name, blob) in enumerate(entries):
        while len(data) % 16:
            data.append(0)
        foff = len(data)
        data += blob
        raw = name.encode("latin1")
        if len(raw) > namelen:
            raise ValueError(f"name too long for FPAC table: {name!r}")
        table += raw + b"\0" * (namelen - len(raw))
        table += struct.pack("<III", i, foff, len(blob))
        table += b"\0" * (stride - namelen - 12)
    if len(table) != table_len:
        raise ValueError("FPAC table layout mismatch")
    total = template["data_off"] + len(data)
    header = struct.pack(
        FPAC_HEADER,
        template["magic"],
        template["data_off"],
        total,
        count,
        template["version"],
        namelen,
        template["x"],
        template["y"],
    )
    return header + bytes(table) + bytes(data)


def convert_hip_pc_to_switch(data: bytes) -> bytes:
    """Strip the PC embedded palette and switch a HIP header to the Switch layout."""
    if len(data) < HIP_HEADER_SIZE or data[:4] != b"HIP\0":
        raise ValueError("not a HIP image")
    flags = data[0x1B]
    if flags == 0x22:
        return data  # already Switch layout
    if flags != 0x20:
        raise ValueError(f"unsupported HIP flag byte 0x{flags:02x}")
    if len(data) < HIP_HEADER_SIZE + HIP_PALETTE_SIZE:
        raise ValueError("PC HIP too small for its embedded palette")
    body = data[HIP_HEADER_SIZE + HIP_PALETTE_SIZE:]
    header = bytearray(data[:HIP_HEADER_SIZE])
    struct.pack_into("<I", header, 0x08, HIP_HEADER_SIZE + len(body))
    struct.pack_into("<I", header, 0x0C, 0)
    header[0x1B] = 0x22
    return bytes(header) + body


def convert_pc_to_switch(pc_bytes: bytes, switch_base: bytes):
    """Return (new Switch PAC bytes, changed names)."""
    pc_plain = decrypt_pc_file(pc_bytes)
    pc_header, pc_entries = parse_fpac(pc_plain, "PC archive")
    sw_header, sw_entries = parse_fpac(switch_base, "Switch base")
    if sw_header["version"] != 17:
        raise ValueError(f"unexpected Switch FPAC version {sw_header['version']}")
    pc_by_name = dict(pc_entries)
    if len(pc_by_name) != len(pc_entries):
        raise ValueError("duplicate entry names in PC archive")
    missing = [name for name, _ in pc_entries if name not in dict(sw_entries)]
    if missing:
        raise ValueError(f"entries not present in Switch base: {missing[:5]}")
    out_entries = []
    changed = []
    for name, base_blob in sw_entries:
        if name not in pc_by_name:
            out_entries.append((name, base_blob))
            continue
        pc_blob = pc_by_name[name]
        if pc_blob[:4] == b"HIP\0":
            converted = convert_hip_pc_to_switch(pc_blob)
        elif pc_blob == base_blob:
            converted = pc_blob
        else:
            raise ValueError(f"entry {name!r}: unsupported non-HIP change")
        if converted != base_blob:
            changed.append(name)
            out_entries.append((name, converted))
        else:
            out_entries.append((name, base_blob))
    return build_fpac(sw_header, out_entries), changed


def cmd_list(args):
    data = open(args.file, "rb").read()
    header, entries = parse_fpac(decrypt_pc_file(data), args.file)
    print(
        f"FPAC version={header['version']} entries={len(entries)} data_off=0x{header['data_off']:x} "
        f"namelen={header['namelen']}"
    )
    for name, blob in entries:
        kind = "HIP" if blob[:4] == b"HIP\0" else blob[:4].hex()
        print(f"  {name}\t{len(blob)}\t{kind}")


def cmd_convert(args):
    pc_bytes = open(args.pc_file, "rb").read()
    sw_base = open(args.switch_base, "rb").read()
    result, changed = convert_pc_to_switch(pc_bytes, sw_base)
    with open(args.out, "wb") as f:
        f.write(result)
    print(f"wrote {args.out} ({len(result)} bytes, {len(changed)} changed entries)")
    for name in changed[:40]:
        print(f"  changed: {name}")
    if len(changed) > 40:
        print(f"  ... and {len(changed) - 40} more")


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p_list = sub.add_parser("list", help="list the entries of a PC or Switch FPAC/HIP archive")
    p_list.add_argument("file")
    p_list.set_defaults(func=cmd_list)
    p_conv = sub.add_parser("convert", help="build a Switch texture PAC from a PC texture archive")
    p_conv.add_argument("pc_file")
    p_conv.add_argument("switch_base", help="original data/char/char_XX_img.pac from the Switch dump")
    p_conv.add_argument("out")
    p_conv.set_defaults(func=cmd_convert)
    args = ap.parse_args(argv)
    args.func(args)
    return 0


if __name__ == "__main__":
    sys.exit(main())
