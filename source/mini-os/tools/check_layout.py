#!/usr/bin/env python3
"""Fail the build when the kernel image outgrows its loader reservation.

The kernel is linked at 0x02000000. The UEFI boot loader reserves 1792 pages
(7 MiB) at that address, and the BL/Runtime services occupy memory below it.
The kernel must also stay clear of the IME data blobs at 0x900000..0xA00000.
"""
import re
import subprocess
import sys

KERNEL_RESERVE = 0x700000
IME_START = 0x900000
IME_END = 0xA00000
MARGIN = 0x1000


def main() -> int:
    out = subprocess.check_output(
        ["readelf", "-S", "-W", "build/kernel.elf"], text=True
    )
    start = None
    end = 0
    pattern = re.compile(
        r"^\s*\[\s*\d+\]\s+(\S+)\s+(\S+)\s+([0-9a-fA-F]+)\s+"
        r"([0-9a-fA-F]+)\s+([0-9a-fA-F]+)"
    )
    for line in out.splitlines():
        match = pattern.match(line)
        if not match:
            continue
        name = match.group(1)
        addr = int(match.group(3), 16)
        size = int(match.group(5), 16)
        if name in (".text", ".data", ".bss", ".rodata", ".eh_frame"):
            if start is None or addr < start:
                start = addr
            end = max(end, addr + size)
    base = start or 0
    limit = base + KERNEL_RESERVE - MARGIN
    status = "ok" if end <= limit else "OVERFLOW"
    print(f"kernel layout: base 0x{base:X}, end 0x{end:X}, limit 0x{limit:X} ({status})")
    if end > limit:
        print("kernel exceeds the 7 MiB loader reservation; shrink a buffer", file=sys.stderr)
        return 1
    if base < IME_END and end > IME_START:
        print("kernel overlaps the IME data area 0x900000..0xA00000", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
