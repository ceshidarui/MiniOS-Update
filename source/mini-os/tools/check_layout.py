#!/usr/bin/env python3
"""Fail the build when the kernel would run into the VGA memory hole.

The kernel is linked at 0x100000 and its .bss is zeroed at boot.  The region
above it is owned by the IME data blobs (0x800000 and up), so the kernel image
must stay below KERNEL_LIMIT.
"""
import re
import subprocess
import sys

KERNEL_LIMIT = 0x7FF000
MARGIN = 0x1000


def main() -> int:
    out = subprocess.check_output(
        ["readelf", "-S", "-W", "build/kernel.elf"], text=True
    )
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
            end = max(end, addr + size)
    limit = KERNEL_LIMIT - MARGIN
    status = "ok" if end <= limit else "OVERFLOW"
    print(f"kernel layout: end 0x{end:X}, limit 0x{limit:X} ({status})")
    if end > limit:
        print("kernel would overwrite the IME data area; shrink a buffer", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
