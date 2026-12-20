#!/usr/bin/env python3
"""Write a MiniOS partition image into an MBR primary partition or a GPT partition.

Examples (dry-run first, add --write to actually write):
  python3 tools/install_partition.py --disk disk.raw --partition 3
  python3 tools/install_partition.py --disk /dev/sdX --partition 1 --write
  python3 tools/install_partition.py --disk '\\\\.\\PhysicalDrive1' --partition 3 --write

The target partition must be at least 1 GiB (2097152 sectors).  Existing data
on that partition is erased.  Existing partition tables and other partitions
are left untouched; for MBR the partition type is set to 0xEF by default
(--type 0x06 for FAT16).  For GPT the partition type is set to the EFI System
Partition GUID by default (--gpt-type keep to leave it unchanged).
"""

from __future__ import annotations

import argparse
import os
import stat
import struct
import sys
import uuid
import zlib
from pathlib import Path

SECTOR_SIZE = 512
IMAGE_SECTORS = 2097152          # 1 GiB
PART_BASE_FIELD = 0x1B4
PART_MAGIC = 0x54524150
BPB_HIDDEN_OFF = 28
ESP_GUID = uuid.UUID("C12A7328-F81F-11D2-BA4B-00A0C93EC93B")


def read_sectors(fd, offset, size):
    os.lseek(fd, offset, os.SEEK_SET)
    chunks = []
    remaining = size
    while remaining > 0:
        chunk = os.read(fd, min(remaining, 1024 * 1024))
        if not chunk:
            raise SystemExit("unexpected end of disk while reading")
        chunks.append(chunk)
        remaining -= len(chunk)
    return b"".join(chunks)


def write_all(fd, offset, data):
    os.lseek(fd, offset, os.SEEK_SET)
    view = memoryview(data)
    while view:
        n = os.write(fd, view[:4 * 1024 * 1024])
        if n <= 0:
            raise SystemExit("disk write failed")
        view = view[n:]


def crc32(data):
    return zlib.crc32(data) & 0xFFFFFFFF


def parse_gpt(fd):
    hdr = bytearray(read_sectors(fd, SECTOR_SIZE, SECTOR_SIZE))
    if len(hdr) != SECTOR_SIZE or hdr[:8] != b"EFI PART":
        raise SystemExit("GPT header not found at LBA 1")
    hdr_size = struct.unpack_from("<I", hdr, 12)[0]
    if hdr_size < 92 or hdr_size > SECTOR_SIZE:
        raise SystemExit(f"unsupported GPT header size {hdr_size}")
    saved_crc = struct.unpack_from("<I", hdr, 16)[0]
    raw = bytearray(hdr[:hdr_size])
    raw[16:20] = b"\x00\x00\x00\x00"
    if crc32(raw) != saved_crc:
        raise SystemExit("GPT primary header CRC mismatch")
    backup_lba = struct.unpack_from("<Q", hdr, 32)[0]
    entry_lba = struct.unpack_from("<Q", hdr, 72)[0]
    entry_count = struct.unpack_from("<I", hdr, 80)[0]
    entry_size = struct.unpack_from("<I", hdr, 84)[0]
    if entry_size < 128 or entry_count == 0:
        raise SystemExit("unsupported GPT entry geometry")
    entry_bytes = entry_count * entry_size
    entries = bytearray(read_sectors(fd, entry_lba * SECTOR_SIZE, entry_bytes))
    if crc32(entries) != struct.unpack_from("<I", hdr, 88)[0]:
        raise SystemExit("GPT partition entry array CRC mismatch")
    bhdr = bytearray(read_sectors(fd, backup_lba * SECTOR_SIZE, SECTOR_SIZE))
    if bhdr[:8] != b"EFI PART":
        raise SystemExit("GPT backup header missing")
    bhdr_size = struct.unpack_from("<I", bhdr, 12)[0]
    bentry_lba = struct.unpack_from("<Q", bhdr, 72)[0]
    bentry_count = struct.unpack_from("<I", bhdr, 80)[0]
    bentry_size = struct.unpack_from("<I", bhdr, 84)[0]
    if (bentry_count, bentry_size) != (entry_count, entry_size):
        raise SystemExit("GPT primary/backup entry geometry mismatch")
    return {
        "hdr": hdr, "hdr_size": hdr_size, "backup_lba": backup_lba,
        "entry_lba": entry_lba, "entry_count": entry_count,
        "entry_size": entry_size, "entries": entries,
        "bhdr": bhdr, "bhdr_size": bhdr_size, "bentry_lba": bentry_lba,
    }


def write_gpt_entries(fd, gpt):
    entries = gpt["entries"]
    ecrc = crc32(entries)
    write_all(fd, gpt["entry_lba"] * SECTOR_SIZE, entries)
    write_all(fd, gpt["bentry_lba"] * SECTOR_SIZE, entries)
    for key, hdr_key, size_key in (("hdr", "hdr", "hdr_size"),
                                   ("bhdr", "bhdr", "bhdr_size")):
        hdr = bytearray(gpt[hdr_key])
        struct.pack_into("<I", hdr, 16, 0)
        struct.pack_into("<I", hdr, 88, ecrc)
        struct.pack_into("<I", hdr, 16, crc32(bytes(hdr[:gpt[size_key]])))
        lba = struct.unpack_from("<Q", hdr, 24)[0]
        write_all(fd, lba * SECTOR_SIZE, hdr[:512])


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--disk", required=True, help="disk image or device")
    parser.add_argument("--image", default=None, help="default: build/mini-os-part.img")
    parser.add_argument("--partition", type=int, default=0,
                        help="partition number (MBR primary 1..4 or GPT entry 1..N)")
    parser.add_argument("--start-lba", type=lambda v: int(v, 0), default=None)
    parser.add_argument("--size-sectors", type=lambda v: int(v, 0), default=None)
    parser.add_argument("--type", type=lambda v: int(v, 0), default=0xEF,
                        help="MBR partition type byte to set (default 0xEF; use 0x06 for FAT16)")
    parser.add_argument("--gpt-type", choices=("esp", "keep"), default="esp",
                        help="GPT partition type: set EFI System Partition (default) or keep")
    parser.add_argument("--write", action="store_true", help="actually modify the disk")
    parser.add_argument("--set-active", action="store_true",
                        help="also mark the MBR partition bootable/active (only with --write)")
    args = parser.parse_args()

    here = Path(__file__).resolve().parent
    image_path = Path(args.image) if args.image else here.parent / "build" / "mini-os-part.img"
    image = bytearray(image_path.read_bytes())
    if len(image) != IMAGE_SECTORS * SECTOR_SIZE:
        raise SystemExit(f"partition image has unexpected size {len(image)} (expected {IMAGE_SECTORS * SECTOR_SIZE})")
    if image[510:512] != b"\x55\xAA":
        raise SystemExit("partition image boot sector missing 0x55AA")
    if struct.unpack_from("<I", image, 0x1B8)[0] != PART_MAGIC:
        raise SystemExit("image VBR missing PART magic")

    disk = args.disk
    flags = os.O_RDWR | getattr(os, "O_BINARY", 0)
    try:
        fd = os.open(disk, flags)
    except OSError as exc:
        raise SystemExit(f"cannot open disk {disk!r}: {exc}")

    try:
        mbr = bytearray(read_sectors(fd, 0, 512))
        lba1 = read_sectors(fd, SECTOR_SIZE, 512)
        is_gpt = lba1[:8] == b"EFI PART"

        entry_off = None
        gpt = None
        entry_index = None
        start = args.start_lba
        sectors = args.size_sectors

        if is_gpt:
            gpt = parse_gpt(fd)
            if args.partition:
                idx = args.partition - 1
                if idx < 0 or idx >= gpt["entry_count"]:
                    raise SystemExit(f"--partition must be 1..{gpt['entry_count']}")
                entry_off = idx * gpt["entry_size"]
                entry_index = idx
                type_guid = bytes(gpt["entries"][entry_off:entry_off + 16])
                if type_guid == b"\x00" * 16:
                    raise SystemExit(f"GPT partition {args.partition} is empty")
                pstart, pend = struct.unpack_from("<QQ", gpt["entries"], entry_off + 32)
                if pend < pstart:
                    raise SystemExit(f"GPT partition {args.partition} has invalid bounds")
                plen = pend - pstart + 1
                if start is not None and start != pstart:
                    raise SystemExit(f"--start-lba {start} conflicts with GPT partition start {pstart}")
                if sectors is not None and sectors != plen:
                    raise SystemExit(f"--size-sectors {sectors} conflicts with GPT partition size {plen}")
                start, sectors = pstart, plen
                print(f"GPT partition {args.partition}: start LBA {start}, {sectors} sectors ({sectors / 2048:.1f} MiB), "
                      f"type {uuid.UUID(bytes_le=type_guid)}")
            else:
                if start is None or sectors is None:
                    raise SystemExit("give --partition N or both --start-lba and --size-sectors")
        else:
            if mbr[510:512] != b"\x55\xAA":
                raise SystemExit("target disk has no valid MBR or GPT signature")
            if args.partition:
                if not 1 <= args.partition <= 4:
                    raise SystemExit("--partition must be 1..4 for primary MBR partitions")
                entry_off = 446 + (args.partition - 1) * 16
                ptype = mbr[entry_off + 4]
                pstart = struct.unpack_from("<I", mbr, entry_off + 8)[0]
                plen = struct.unpack_from("<I", mbr, entry_off + 12)[0]
                if ptype in (0x00, 0x05, 0x0F, 0x85, 0xEE):
                    raise SystemExit(f"partition {args.partition} is empty, extended, or protective (type 0x{ptype:02x})")
                if start is not None and start != pstart:
                    raise SystemExit(f"--start-lba {start} conflicts with MBR entry start {pstart}")
                if sectors is not None and sectors != plen:
                    raise SystemExit(f"--size-sectors {sectors} conflicts with MBR entry size {plen}")
                start, sectors = pstart, plen
                print(f"partition {args.partition}: start LBA {start}, {sectors} sectors ({sectors / 2048:.1f} MiB), type 0x{ptype:02x}")
            else:
                if start is None or sectors is None:
                    raise SystemExit("give --partition N or both --start-lba and --size-sectors")

        if start <= 0 or sectors <= 0:
            raise SystemExit("invalid partition start/size")
        if start >= (1 << 32):
            raise SystemExit("partition start LBA exceeds 32-bit limit of the MiniOS BIOS VBR")
        if sectors < IMAGE_SECTORS:
            raise SystemExit(
                f"partition is {sectors} sectors ({sectors * 512 / 1073741824:.2f} GiB); "
                f"MiniOS needs at least {IMAGE_SECTORS} sectors (1.00 GiB)")

        # bounds check for regular files
        try:
            st = os.fstat(fd)
            if stat.S_ISREG(st.st_mode):
                need = (start + IMAGE_SECTORS) * SECTOR_SIZE
                if st.st_size < need:
                    raise SystemExit(f"disk image is too small: needs at least {need} bytes")
        except OSError:
            pass

        # patch VBR metadata inside the image copy
        struct.pack_into("<I", image, PART_BASE_FIELD, start)
        struct.pack_into("<I", image, BPB_HIDDEN_OFF, start)

        print(f"will write MiniOS partition image to LBA {start}..{start + IMAGE_SECTORS - 1}")
        if is_gpt:
            print(f"GPT partition type: {'set to EFI System Partition' if args.gpt_type == 'esp' else 'keep unchanged'}")
        elif entry_off is not None:
            print(f"will set MBR partition {args.partition} type to 0x{args.type:02x}"
                  + (" and mark active" if args.set_active else ""))

        if not args.write:
            print("dry-run only; add --write to apply. THIS ERASES THE TARGET PARTITION.")
            return 0

        write_all(fd, start * SECTOR_SIZE, image)
        if is_gpt:
            if gpt is not None and args.partition and args.gpt_type == "esp":
                gpt["entries"][entry_off:entry_off + 16] = ESP_GUID.bytes_le
                write_gpt_entries(fd, gpt)
        elif entry_off is not None:
            mbr[entry_off + 4] = args.type & 0xFF
            if args.set_active:
                mbr[entry_off] = 0x80
            write_all(fd, 0, bytes(mbr))
        print("done: MiniOS partition installed")
        if is_gpt:
            print("UEFI: add a firmware boot entry for this partition's \\EFI\\BOOT\\BOOTX64.EFI (Secure Boot off).")
            print("BIOS: a GPT disk needs a GPT-aware boot manager (e.g. GRUB) to chainload this partition's VBR.")
        else:
            print("BIOS/MBR: add a chainloader entry in your MBR boot manager for this partition (loads its VBR).")
            print("UEFI: add a firmware boot entry for this partition's \\EFI\\BOOT\\BOOTX64.EFI (Secure Boot off).")
        return 0
    finally:
        os.close(fd)


if __name__ == "__main__":
    sys.exit(main())
