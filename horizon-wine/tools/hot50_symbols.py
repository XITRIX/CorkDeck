#!/usr/bin/env python3
"""Build a compact function index for the exact Switch runtime ELF being installed."""
import argparse
from pathlib import Path
import struct
import subprocess

parser = argparse.ArgumentParser()
parser.add_argument("elf", type=Path)
parser.add_argument("output", type=Path)
parser.add_argument("--nm", default="/opt/devkitpro/devkitA64/bin/aarch64-none-elf-nm")
args = parser.parse_args()
lines = subprocess.check_output([args.nm, "-nS", "--defined-only", str(args.elf)], text=True)
ranges = {}
for line in lines.splitlines():
    fields = line.split(maxsplit=3)
    if len(fields) != 4 or fields[2] not in ("t", "T", "w", "W"):
        continue
    addr, size = (int(x, 16) for x in fields[:2])
    if fields[3] == 'wine_nx_profile_start':
        anchor = addr
    if fields[3] == 'nx_hot_publish':
        second = addr
    if size and size >= ranges.get(addr, (0,))[0]:
        ranges[addr] = size, fields[3]
names = bytearray()
records = bytearray()
for addr, (size, name) in sorted(ranges.items()):
    records += struct.pack("<III", addr, addr+size, len(names))
    names += name.encode()[:160] + b'\0'
assert 0 < len(ranges) <= 150000 and len(names) <= 8 << 20
args.output.write_bytes(struct.pack("<4sIIII", b"H501", anchor, second, len(ranges), len(names)) + records + names)
print(f"{len(ranges)} native functions, {args.output.stat().st_size} bytes")
