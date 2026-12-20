#!/usr/bin/env python3
"""Build a 1 GiB MiniOS partition image (for installing into an MBR disk partition).

Layout (all LBAs relative to the partition start):
  LBA 0                  FAT16 boot sector / VBR (C: filesystem starts here)
  LBA 0..2082815         C: FAT16 (2082816 sectors, same image as standalone C:)
  LBA 2082816..2095103   D: FAT16 (12288 sectors)
  LBA 2095104..2097151   raw kernel image (2048-sector reserve, count in VBR)

The FAT16 boot sector contains MiniOS VBR code from src/vbr.asm at offset
0x3E.  The installer patches the absolute partition start LBA at sector
offset 0x1B4 (and optionally here via --part-base).
"""

from __future__ import annotations

import argparse
import struct
from pathlib import Path

SECTOR_SIZE = 512
C_SECTORS = 2082816
D_SECTORS = 12288
D_START = C_SECTORS
KERNEL_START = C_SECTORS + D_SECTORS
KERNEL_MAX_SECTORS = 2048
TOTAL_SECTORS = C_SECTORS + D_SECTORS + KERNEL_MAX_SECTORS  # 2097152 = 1 GiB

BOOT_CODE_OFF = 0x3E
SECTOR_FIELD = 0x1B0
SECTOR_MAGIC = 0xB07C
PART_BASE_FIELD = 0x1B4
PART_MAGIC_FIELD = 0x1B8
PART_MAGIC = 0x54524150  # "PART"
BPB_HIDDEN_OFF = 28


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--vbr", required=True, type=Path)
    parser.add_argument("--kernel", required=True, type=Path)
    parser.add_argument("--c-image", required=True, type=Path)
    parser.add_argument("--d-image", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--part-base", type=lambda v: int(v, 0), default=0,
                        help="absolute LBA of the partition (patched into VBR)")
    args = parser.parse_args()

    vbr = args.vbr.read_bytes()
    kernel = args.kernel.read_bytes()
    c_image = bytearray(args.c_image.read_bytes())
    d_image = args.d_image.read_bytes()

    if len(c_image) != C_SECTORS * SECTOR_SIZE:
        raise SystemExit(f"C: image is {len(c_image)} bytes, expected {C_SECTORS * SECTOR_SIZE}")
    if len(d_image) != D_SECTORS * SECTOR_SIZE:
        raise SystemExit(f"D: image is {len(d_image)} bytes, expected {D_SECTORS * SECTOR_SIZE}")
    if len(vbr) < (0x1B8 - BOOT_CODE_OFF) + 4:
        raise SystemExit("VBR boot code is too short")
    off_magic = (SECTOR_FIELD - BOOT_CODE_OFF) + 2
    if vbr[off_magic:off_magic + 2] != struct.pack("<H", SECTOR_MAGIC):
        raise SystemExit("VBR magic missing")
    off_pm = PART_MAGIC_FIELD - BOOT_CODE_OFF
    if struct.unpack_from("<I", vbr, off_pm)[0] != PART_MAGIC:
        raise SystemExit("VBR PART magic missing")

    kernel_sectors = (len(kernel) + SECTOR_SIZE - 1) // SECTOR_SIZE
    if kernel_sectors > KERNEL_MAX_SECTORS:
        raise SystemExit(f"kernel is {kernel_sectors} sectors; limit is {KERNEL_MAX_SECTORS}")

    boot = c_image[:SECTOR_SIZE]
    if boot[0:3] != b"\xEB\x3C\x90":
        raise SystemExit("C: boot sector missing EB 3C 90 jump")

    boot[BOOT_CODE_OFF:BOOT_CODE_OFF + len(vbr)] = vbr
    struct.pack_into("<H", boot, SECTOR_FIELD, kernel_sectors)
    struct.pack_into("<H", boot, SECTOR_FIELD + 2, SECTOR_MAGIC)
    struct.pack_into("<I", boot, PART_BASE_FIELD, args.part_base)
    struct.pack_into("<I", boot, 0x1B8, PART_MAGIC)
    struct.pack_into("<I", boot, BPB_HIDDEN_OFF, args.part_base)
    c_image[:SECTOR_SIZE] = boot

    args.out.parent.mkdir(parents=True, exist_ok=True)
    with open(args.out, "wb") as out:
        out.truncate(TOTAL_SECTORS * SECTOR_SIZE)
        out.seek(0)
        out.write(c_image)
        out.seek(D_START * SECTOR_SIZE)
        out.write(d_image)
        out.seek(KERNEL_START * SECTOR_SIZE)
        out.write(kernel)

    print(f"partition image: {args.out} ({TOTAL_SECTORS * SECTOR_SIZE} bytes)")
    print(f"kernel: {len(kernel)} bytes, {kernel_sectors} sectors at partition LBA {KERNEL_START}")
    print(f"C: partition LBA 0, {C_SECTORS} sectors (FAT16 + FAT VBR)")
    print(f"D: partition LBA {D_START}, {D_SECTORS} sectors (FAT16)")
    print(f"VBR partition base field: {args.part_base}")


if __name__ == "__main__":
    main()
