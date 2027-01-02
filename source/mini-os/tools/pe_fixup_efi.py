#!/usr/bin/env python3
"""Minimal PE32+ fixup for the freestanding MiniOS EFI loader.

The GNU PE linker emits an empty .idata import descriptor even when the loader
does not import any DLL.  Some UEFI/Windows boot loaders reject that descriptor
as an invalid image format, so clear the import directory entry and recompute
the PE checksum.  Keep the base relocation placeholder emitted by the linker.
"""
from __future__ import annotations

import argparse
import struct
from pathlib import Path

PE32_MAGIC = 0x020B
IMPORT_DIRECTORY = 1
CHECK_SUM_OFFSET_FROM_OPTIONAL = 0x40


def pe_checksum(data: bytes, checksum_offset: int) -> int:
    size = len(data)
    remainder = size % 4
    dword_count = size // 4 + (1 if remainder else 0)
    checksum = 0

    for index in range(dword_count):
        if index == checksum_offset // 4:
            continue
        offset = index * 4
        chunk = data[offset : offset + 4]
        if index + 1 == dword_count and remainder:
            chunk = chunk + b"\0" * (4 - remainder)
        dword = struct.unpack("<I", chunk)[0]
        checksum += dword
        if checksum >= 2**32:
            checksum = (checksum & 0xFFFFFFFF) + (checksum >> 32)

    checksum = (checksum & 0xFFFF) + (checksum >> 16)
    checksum = checksum + (checksum >> 16)
    checksum = checksum & 0xFFFF
    return checksum + size


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("image", type=Path)
    args = parser.parse_args()

    data = bytearray(args.image.read_bytes())
    pe_offset = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe_offset : pe_offset + 4] != b"PE\0\0":
        raise SystemExit("not a PE image")

    optional_offset = pe_offset + 24
    magic = struct.unpack_from("<H", data, optional_offset)[0]
    if magic != PE32_MAGIC:
        raise SystemExit(f"unsupported PE magic: {magic:#x}")

    directory_offset = optional_offset + 112 + IMPORT_DIRECTORY * 8
    struct.pack_into("<II", data, directory_offset, 0, 0)

    checksum_offset = optional_offset + CHECK_SUM_OFFSET_FROM_OPTIONAL
    struct.pack_into("<I", data, checksum_offset, 0)
    new_checksum = pe_checksum(bytes(data), checksum_offset)
    struct.pack_into("<I", data, checksum_offset, new_checksum)

    args.image.write_bytes(data)
    print(f"PE import directory cleared and checksum updated: {args.image}")


if __name__ == "__main__":
    main()
