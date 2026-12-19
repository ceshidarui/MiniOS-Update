#!/usr/bin/env python3
"""Assemble the MiniOS MBR/raw disk image."""

from __future__ import annotations

import argparse
import struct
from pathlib import Path

SECTOR_SIZE = 512
KERNEL_LBA = 1
KERNEL_SECTORS = 128
SECTOR_FIELD_OFF = 0x1B0  # u16 sector count followed by 0xB07C magic
SECTOR_MAGIC = 0xB07C
DISK_SECTORS = 2097152  # 1 GiB

C_START = 2048
D_START = 2084864
C_SECTORS = D_START - C_START      # 1017 MiB FAT16 C:
D_SECTORS = 12288                 # 6 MiB FAT12 D:

PARTITION_TYPE_FAT12 = 0x01
PARTITION_TYPE_FAT16 = 0x06


def read_bytes(path: Path) -> bytes:
    return path.read_bytes()


def patch_partition_table(mbr: bytearray) -> None:
    if len(mbr) != SECTOR_SIZE:
        raise ValueError("MBR must be exactly 512 bytes")
    if mbr[510:512] != b"\x55\xAA":
        raise ValueError("MBR missing 0x55AA signature")

    entries = [
        (0x80, C_START, C_SECTORS, PARTITION_TYPE_FAT16),
        (0x00, D_START, D_SECTORS, PARTITION_TYPE_FAT16),
    ]

    for index, (status, start_lba, sectors, ptype) in enumerate(entries):
        offset = 446 + index * 16
        entry = bytearray(16)
        entry[0] = status

        # CHS fields are ignored by modern LBA BIOSes, but fill them with
        # conventional values for completeness.
        entry[1] = 0x00
        entry[2] = 0x01
        entry[3] = 0x00
        entry[4] = ptype
        entry[5] = 0xFE
        entry[6] = 0xFF
        entry[7] = 0xFF

        struct.pack_into("<I", entry, 8, start_lba)
        struct.pack_into("<I", entry, 12, sectors)
        mbr[offset:offset + 16] = entry


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--mbr", required=True, type=Path)
    parser.add_argument("--kernel", required=True, type=Path)
    parser.add_argument("--c-image", required=True, type=Path)
    parser.add_argument("--d-image", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()

    mbr = bytearray(read_bytes(args.mbr))
    kernel = read_bytes(args.kernel)
    d_image = read_bytes(args.d_image)

    kernel_sectors = (len(kernel) + SECTOR_SIZE - 1) // SECTOR_SIZE
    max_kernel_sectors = C_START - KERNEL_LBA
    if kernel_sectors > max_kernel_sectors:
        raise SystemExit(
            f"kernel is {kernel_sectors} sectors; the reserved area before "
            f"C: holds only {max_kernel_sectors}"
        )

    # Tell the MBR how many sectors to load.  The field must carry its magic
    # so the in-kernel updater can find and patch it again later.
    if mbr[SECTOR_FIELD_OFF + 2:SECTOR_FIELD_OFF + 4] != struct.pack("<H", SECTOR_MAGIC):
        raise SystemExit("MBR kernel-size field magic missing")
    struct.pack_into("<H", mbr, SECTOR_FIELD_OFF, kernel_sectors)

    if args.c_image.stat().st_size != C_SECTORS * SECTOR_SIZE:
        raise SystemExit("C: FAT16 image has unexpected size")
    if len(d_image) != D_SECTORS * SECTOR_SIZE:
        raise SystemExit("D: FAT16 image has unexpected size")

    patch_partition_table(mbr)

    args.out.parent.mkdir(parents=True, exist_ok=True)
    with open(args.out, "wb") as out:
        out.truncate(DISK_SECTORS * SECTOR_SIZE)
        out.seek(0)
        out.write(mbr)
        out.seek(KERNEL_LBA * SECTOR_SIZE)
        out.write(kernel)
        out.seek(C_START * SECTOR_SIZE)
        with open(args.c_image, "rb") as src:
            while True:
                chunk = src.read(16 * 1024 * 1024)
                if not chunk:
                    break
                out.write(chunk)
        out.seek(D_START * SECTOR_SIZE)
        out.write(d_image)

    print(f"raw image: {args.out} ({DISK_SECTORS * SECTOR_SIZE} bytes)")
    print(f"kernel: {len(kernel)} bytes, {kernel_sectors} sectors")
    print(f"C: LBA {C_START}, {C_SECTORS} sectors (FAT16)")
    print(f"D: LBA {D_START}, {D_SECTORS} sectors (FAT16)")


if __name__ == "__main__":
    main()
