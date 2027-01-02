#!/usr/bin/env python3
"""Create a small FAT12 partition image for MiniOS.

This tool is a host-side build utility.  The operating system itself does
not use libc or any host FAT library; the kernel contains its own FAT12
driver.
"""

from __future__ import annotations

import argparse
import struct
import sys
from pathlib import Path

SECTOR_SIZE = 512
SECTORS_PER_CLUSTER = 4
RESERVED_SECTORS = 1
NUM_FATS = 2
ROOT_ENTRIES = 224
FAT_SIZE_SECTORS = 9
TOTAL_SECTORS = 12288
FAT16_TOTAL_SECTORS = 2082816   # 1017 MiB C: partition in the 1 GiB disk
MEDIA = 0xF8

ATTR_READ_ONLY = 0x01
ATTR_HIDDEN = 0x02
ATTR_SYSTEM = 0x04
ATTR_VOLUME_ID = 0x08
ATTR_DIRECTORY = 0x10
ATTR_ARCHIVE = 0x20


def normalize_name(name: str) -> bytes:
    if "." in name:
        base, extension = name.rsplit(".", 1)
    else:
        base, extension = name, ""

    base = base.upper().encode("ascii", "replace")[:8].ljust(8, b" ")
    extension = extension.upper().encode("ascii", "replace")[:3].ljust(3, b" ")
    return base + extension


class Fat12Image:
    def __init__(self, label: str, fat16: bool = False,
                 total_sectors: int | None = None):
        self.fat_bits = 16 if fat16 else 12
        if fat16:
            # Fixed FAT16 geometry for resizable C:/D: partitions: 32 KiB
            # clusters, 512 root entries, two 128-sector FATs (capacity
            # 32768 entries).  Keeping the FAT size fixed means a resize only
            # needs BPB/partition table updates, not data-area relocation.
            self.spc = 64
            self.num_fats = 2
            self.reserved = 1
            self.root_entries = 512
            self.total_sectors = (total_sectors if total_sectors is not None
                                  else FAT16_TOTAL_SECTORS)
            self.fat_size_sectors = 128
            root_sectors = (self.root_entries * 32 + SECTOR_SIZE - 1) // SECTOR_SIZE
            data_sectors = (self.total_sectors - self.reserved -
                            self.num_fats * self.fat_size_sectors - root_sectors)
            clusters = data_sectors // self.spc
            if clusters + 2 > self.fat_size_sectors * SECTOR_SIZE // 2:
                raise ValueError("FAT16 geometry too small for FAT size")
            self.eoc = 0xFFFF
        else:
            self.spc = SECTORS_PER_CLUSTER
            self.num_fats = NUM_FATS
            self.reserved = RESERVED_SECTORS
            self.root_entries = ROOT_ENTRIES
            self.total_sectors = TOTAL_SECTORS
            self.fat_size_sectors = FAT_SIZE_SECTORS
            self.eoc = 0xFFF

        self.data = bytearray(self.total_sectors * SECTOR_SIZE)
        self.fat_start = self.reserved
        self.root_start = self.fat_start + self.num_fats * self.fat_size_sectors
        self.root_sectors = (self.root_entries * 32 + SECTOR_SIZE - 1) // SECTOR_SIZE
        self.data_start = self.root_start + self.root_sectors
        self.data_sectors = self.total_sectors - self.data_start
        self.max_cluster = self.data_sectors // self.spc + 1

        self._write_boot_sector(label)
        self._initialize_fat()

    def write_sector(self, sector: int, data: bytes) -> None:
        if len(data) != SECTOR_SIZE:
            raise ValueError("sector must be 512 bytes")
        start = sector * SECTOR_SIZE
        self.data[start:start + SECTOR_SIZE] = data

    def read_sector(self, sector: int) -> bytes:
        start = sector * SECTOR_SIZE
        return bytes(self.data[start:start + SECTOR_SIZE])

    def _write_boot_sector(self, label: str) -> None:
        boot = bytearray(SECTOR_SIZE)
        boot[0:3] = b"\xEB\x3C\x90"
        boot[3:11] = b"MSDOS5.0"

        struct.pack_into("<H", boot, 11, SECTOR_SIZE)
        boot[13] = self.spc
        struct.pack_into("<H", boot, 14, self.reserved)
        boot[16] = self.num_fats
        struct.pack_into("<H", boot, 17, self.root_entries)
        struct.pack_into("<H", boot, 19,
                         self.total_sectors if self.total_sectors < 65536 else 0)
        boot[21] = MEDIA
        struct.pack_into("<H", boot, 22, self.fat_size_sectors)
        struct.pack_into("<H", boot, 24, 63)
        struct.pack_into("<H", boot, 26, 255)
        struct.pack_into("<I", boot, 28, 0)
        struct.pack_into("<I", boot, 32, self.total_sectors)
        boot[36] = 0x80
        boot[37] = 0
        boot[38] = 0x29
        struct.pack_into("<I", boot, 39, 0x12345678)
        boot[43:54] = label.upper().encode("ascii", "replace")[:11].ljust(11, b" ")
        boot[54:62] = b"FAT16   " if self.fat_bits == 16 else b"FAT12   "

        # Simple VBR halt loop.  The MBR loads the kernel directly.
        boot[62] = 0xEB
        boot[63] = 0xFE
        boot[510] = 0x55
        boot[511] = 0xAA
        self.write_sector(0, bytes(boot))

    def _initialize_fat(self) -> None:
        for fat_index in range(self.num_fats):
            fat_sector = self.fat_start + fat_index * self.fat_size_sectors
            for sector_offset in range(self.fat_size_sectors):
                self.write_sector(fat_sector + sector_offset, bytes(SECTOR_SIZE))

        if self.fat_bits == 16:
            self.set_fat(0, 0xFFF8)
            self.set_fat(1, 0xFFFF)
        else:
            self.set_fat(0, 0xFF8)
            self.set_fat(1, 0xFFF)

    def _read_fat_raw(self, offset: int, length: int) -> bytes:
        sector = self.fat_start + offset // SECTOR_SIZE
        local_offset = offset % SECTOR_SIZE
        data = self.read_sector(sector)
        if local_offset + length > SECTOR_SIZE:
            data += self.read_sector(sector + 1)
        return data[local_offset:local_offset + length]

    def _write_fat_raw(self, offset: int, raw: bytes) -> None:
        sector_index = offset // SECTOR_SIZE
        local_offset = offset % SECTOR_SIZE
        for fat_index in range(self.num_fats):
            base = self.fat_start + fat_index * self.fat_size_sectors
            sector = base + sector_index
            data = bytearray(self.read_sector(sector))
            first_len = min(len(raw), SECTOR_SIZE - local_offset)
            data[local_offset:local_offset + first_len] = raw[:first_len]
            self.write_sector(sector, bytes(data))
            if first_len < len(raw):
                data2 = bytearray(self.read_sector(sector + 1))
                rest = raw[first_len:]
                data2[:len(rest)] = rest
                self.write_sector(sector + 1, bytes(data2))

    def get_fat(self, cluster: int) -> int:
        if self.fat_bits == 16:
            data = self._read_fat_raw(cluster * 2, 2)
            return data[0] | (data[1] << 8)
        offset = cluster * 3
        first, second = self._read_fat_raw(offset, 2)
        if cluster & 1:
            return ((first >> 4) | (second << 4)) & 0xFFF
        return (first | (second << 8)) & 0xFFF

    def set_fat(self, cluster: int, value: int) -> None:
        if self.fat_bits == 16:
            value &= 0xFFFF
            self._write_fat_raw(cluster * 2, bytes((value & 0xFF, value >> 8)))
            return
        offset = cluster * 3
        first, second = self._read_fat_raw(offset, 2)
        if (cluster & 1) == 0:
            first = value & 0xFF
            second = (second & 0xF0) | ((value >> 8) & 0x0F)
        else:
            first = (first & 0x0F) | ((value & 0x0F) << 4)
            second = (value >> 4) & 0xFF
        self._write_fat_raw(offset, bytes((first, second)))

    def allocate_cluster(self) -> int:
        for cluster in range(2, self.max_cluster + 1):
            if self.get_fat(cluster) == 0:
                self.set_fat(cluster, self.eoc)
                return cluster
        raise RuntimeError("FAT partition is full")

    def _directory_sector(self, cluster: int, sector_index: int) -> int:
        if cluster == 0:
            return self.root_start + sector_index

        sectors_per_cluster = self.spc
        target_cluster = sector_index // sectors_per_cluster
        current = cluster
        for _ in range(target_cluster):
            current = self.get_fat(current)

        sector_in_cluster = sector_index % sectors_per_cluster
        return (self.data_start + (current - 2) * sectors_per_cluster +
                sector_in_cluster)

    def write_directory_entry(self, cluster: int, index: int,
                               entry: bytes) -> None:
        sector_index = index // 16
        offset = (index % 16) * 32
        sector_number = self._directory_sector(cluster, sector_index)
        sector = bytearray(self.read_sector(sector_number))
        sector[offset:offset + 32] = entry
        self.write_sector(sector_number, bytes(sector))

    def make_entry(self, name: str, attributes: int, cluster: int,
                   size: int) -> bytes:
        # "." and ".." are special FAT directory entries: their 11-byte name
        # is a leading dot padded with spaces.  They must bypass the normal
        # 8.3 normalizer, which would turn "." into 11 spaces and make the
        # directory look empty to enumeration.
        if name in (".", ".."):
            normalized = name.encode("ascii").ljust(11, b" ")
        else:
            normalized = normalize_name(name)
        return struct.pack(
            "<11sBBBHHHHHHHI",
            normalized,
            attributes,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
            cluster & 0xFFFF,
            size,
        )

    def write_file(self, directory_cluster: int, name: str,
                   data: bytes) -> None:
        cluster_bytes = self.spc * SECTOR_SIZE
        needed = (len(data) + cluster_bytes - 1) // cluster_bytes
        first_cluster = 0
        previous = 0

        for i in range(needed):
            cluster = self.allocate_cluster()
            if i == 0:
                first_cluster = cluster
            else:
                self.set_fat(previous, cluster)
            previous = cluster

        if needed:
            self.set_fat(previous, self.eoc)

        offset = 0
        cluster = first_cluster
        for _ in range(needed):
            for sector_in_cluster in range(self.spc):
                sector = bytearray(SECTOR_SIZE)
                take = min(SECTOR_SIZE, len(data) - offset)
                if take > 0:
                    sector[:take] = data[offset:offset + take]
                absolute_sector = (
                    self.data_start +
                    (cluster - 2) * self.spc +
                    sector_in_cluster
                )
                self.write_sector(absolute_sector, bytes(sector))
                offset += take
            cluster = self.get_fat(cluster)

        entry = self.make_entry(name, ATTR_ARCHIVE, first_cluster, len(data))
        self.write_directory_entry(directory_cluster, self._find_free_entry(
            directory_cluster), entry)

    def _find_free_entry(self, directory_cluster: int) -> int:
        sector_count = self.root_sectors if directory_cluster == 0 else (
            self._directory_cluster_count(directory_cluster) * self.spc
        )

        for sector_index in range(sector_count):
            sector = self.read_sector(
                self._directory_sector(directory_cluster, sector_index)
            )
            for entry_index in range(16):
                first_byte = sector[entry_index * 32]
                if first_byte == 0x00 or first_byte == 0xE5:
                    return sector_index * 16 + entry_index

        raise RuntimeError("no free directory entry")

    def _directory_cluster_count(self, cluster: int) -> int:
        count = 0
        current = cluster
        while 2 <= current < self.eoc:
            count += 1
            current = self.get_fat(current)
        return count

    def make_directory(self, parent_cluster: int, name: str) -> int:
        cluster = self.allocate_cluster()

        dot = self.make_entry(".", ATTR_DIRECTORY, cluster, 0)
        dot_dot = self.make_entry("..", ATTR_DIRECTORY, parent_cluster, 0)
        self.write_directory_entry(cluster, 0, dot)
        self.write_directory_entry(cluster, 1, dot_dot)

        entry = self.make_entry(name, ATTR_DIRECTORY, cluster, 0)
        self.write_directory_entry(parent_cluster,
                                   self._find_free_entry(parent_cluster),
                                   entry)
        return cluster

    def add_volume_label(self, label: str) -> None:
        entry = self.make_entry(label, ATTR_VOLUME_ID, 0, 0)
        self.write_directory_entry(0, 0, entry)

    def save(self, path: Path) -> None:
        view = memoryview(self.data)
        chunk = 16 * 1024 * 1024
        with open(path, "wb") as handle:
            for offset in range(0, len(view), chunk):
                handle.write(view[offset:offset + chunk])


def build_drive(drive: str, output: Path, lang: str = "en",
                extra=None, efi_files=None, win_efi=None) -> None:
    total = FAT16_TOTAL_SECTORS if drive == "C" else TOTAL_SECTORS
    image = Fat12Image(f"MINIOS_{drive}", fat16=True, total_sectors=total)
    image.add_volume_label(f"MINIOS_{drive}")

    if drive == "C":
        if lang == "zh":
            # Pre-seed the language preference so the image boots in
            # Chinese without typing `lang zh`.
            image.write_file(0, "LANG.CFG", b"zh\r\n")
        image.write_file(
            0,
            "README.TXT",
            (
                "MiniOS C: drive\r\n"
                "Try: dir, read HELLO.TXT, write NOTE.TXT hello\r\n"
                "Use CD DIR and CD .. to test directories.\r\n"
            ).encode("ascii"),
        )
        image.write_file(
            0,
            "HELLO.TXT",
            b"Hello from MiniOS FAT16 C: drive!\r\n",
        )
        directory = image.make_directory(0, "DIR")
        image.write_file(
            directory,
            "NOTE.TXT",
            b"This file is inside C:\\DIR.\r\n",
        )
        # C:\Desktop is the desktop's own folder.  Files created with the
        # desktop right-click menu live here, and the bottom of the desktop
        # lists the first 12 entries of this directory.
        desktop_dir = image.make_directory(0, "DESKTOP")
        image.write_file(
            desktop_dir,
            "README.TXT",
            (
                "C:\\Desktop is the desktop folder.\r\n"
                "Right-click the desktop and choose New Text Document / New Folder.\r\n"
                "New files and folders are created here.\r\n"
            ).encode("ascii"),
        )
        image.write_file(
            desktop_dir,
            "HELLO.PY",
            (
                "# MiniOS MicroPython demo: click HELLO.PY on the desktop\r\n"
                "# or run: app PY.BIN DESKTOP/HELLO.PY\r\n"
                "print(\"Hello from MicroPython on MiniOS!\")\r\n"
                "for i in range(1, 6):\r\n"
                "    print(\"i =\", i, \"square =\", i * i)\r\n"
            ).encode("ascii"),
        )
        # DIR/ is the prebuilt demo directory (NOTE.TXT inside).  The
        # temporary DIRTEST.PY end-to-end regression script was removed before
        # the release image was rebuilt; the path/directory behaviour is
        # covered by the documented QEMU regression in README section 26.3.
        image.write_file(
            0,
            "HELLO.C",
            (
                "/* MiniOS C demo: run it with  cc HELLO.C */\r\n"
                "int g = 7;\r\n"
                "\r\n"
                "int fib(int n) {\r\n"
                "    if (n < 2) return n;\r\n"
                "    return fib(n - 1) + fib(n - 2);\r\n"
                "}\r\n"
                "\r\n"
                "int main() {\r\n"
                "    int i;\r\n"
                "    int sum = 0;\r\n"
                "    printf(\"Hello from the MiniOS C interpreter!\\n\");\r\n"
                "    printf(\"g = %d, 2 + 3 * 4 = %d\\n\", g, 2 + 3 * 4);\r\n"
                "    for (i = 1; i <= 100; i++) {\r\n"
                "        sum = sum + i;\r\n"
                "    }\r\n"
                "    printf(\"sum 1..100 = %d\\n\", sum);\r\n"
                "    for (i = 0; i <= 10; i++) {\r\n"
                "        printf(\"fib(%d) = %d\\n\", i, fib(i));\r\n"
                "    }\r\n"
                "    printf(\"%s\\n\", sum > 1000 ? \"big sum\" : \"small sum\");\r\n"
                "    return 0;\r\n"
                "}\r\n"
            ).encode("ascii"),
        )
        image.write_file(
            0,
            "DOUBLE.C",
            (
                "/* DOUBLE.C -- v3.1 floating point demo: double vars, literals, mixing */\r\n"
                "int main() {\r\n"
                "    double a = 1.5;\r\n"
                "    double b = 2.25;\r\n"
                "    double c = a * b + 1.0;\r\n"
                "\r\n"
                "    printf(\"a=%f b=%f c=%f\\n\", a, b, c);\r\n"
                "    printf(\"7.0/2.0 = %f\\n\", 7.0 / 2.0);\r\n"
                "    printf(\"7/2 = %d\\n\", 7 / 2);\r\n"
                "    printf(\"mix 1+2.5*2 = %f\\n\", 1 + 2.5 * 2);\r\n"
                "\r\n"
                "    double s = 0.0;\r\n"
                "    int i;\r\n"
                "    for (i = 1; i <= 10; i++) {\r\n"
                "        s = s + 1.0 / i;\r\n"
                "    }\r\n"
                "    printf(\"harmonic(10) = %.4f\\n\", s);\r\n"
                "\r\n"
                "    double p = 1.0;\r\n"
                "    for (i = 0; i < 10; i++) {\r\n"
                "        p = p * 2.0;\r\n"
                "    }\r\n"
                "    printf(\"2^10 = %f\\n\", p);\r\n"
                "    printf(\"compare: %.4f < %.4f -> %d\\n\", a, c, a < c);\r\n"
                "    return 0;\r\n"
                "}\r\n"
            ).encode("ascii"),
        )
        image.write_file(
            0,
            "ARRAY.C",
            (
                "/* ARRAY.C -- v3.1 array demo: int array, double array, bubble sort */\r\n"
                "int main() {\r\n"
                "    int a[10];\r\n"
                "    int i;\r\n"
                "    int total = 0;\r\n"
                "\r\n"
                "    for (i = 0; i < 10; i++) {\r\n"
                "        a[i] = i * i;\r\n"
                "    }\r\n"
                "    for (i = 0; i < 10; i++) {\r\n"
                "        total = total + a[i];\r\n"
                "    }\r\n"
                "    printf(\"sum of squares 0..9 = %d\\n\", total);\r\n"
                "    printf(\"a[3] = %d, a[9] = %d\\n\", a[3], a[9]);\r\n"
                "\r\n"
                "    double d[4];\r\n"
                "    d[0] = 1.5;\r\n"
                "    d[1] = 2.5;\r\n"
                "    d[2] = 3.5;\r\n"
                "    d[3] = 4.5;\r\n"
                "    double ds = 0.0;\r\n"
                "    for (i = 0; i < 4; i++) {\r\n"
                "        ds = ds + d[i];\r\n"
                "    }\r\n"
                "    printf(\"double array sum = %f\\n\", ds);\r\n"
                "\r\n"
                "    int b[6];\r\n"
                "    b[0] = 5;\r\n"
                "    b[1] = 2;\r\n"
                "    b[2] = 9;\r\n"
                "    b[3] = 1;\r\n"
                "    b[4] = 7;\r\n"
                "    b[5] = 3;\r\n"
                "    int x;\r\n"
                "    int y;\r\n"
                "    for (x = 0; x < 5; x++) {\r\n"
                "        for (y = 0; y < 5 - x; y++) {\r\n"
                "            if (b[y] > b[y + 1]) {\r\n"
                "                int t = b[y];\r\n"
                "                b[y] = b[y + 1];\r\n"
                "                b[y + 1] = t;\r\n"
                "            }\r\n"
                "        }\r\n"
                "    }\r\n"
                "    printf(\"sorted:\");\r\n"
                "    for (i = 0; i < 6; i++) {\r\n"
                "        printf(\" %d\", b[i]);\r\n"
                "    }\r\n"
                "    printf(\"\\n\");\r\n"
                "    return 0;\r\n"
                "}\r\n"
            ).encode("ascii"),
        )
        image.write_file(
            0,
            "EDGE.C",
            (
                "/* EDGE.C -- v3.1 error handling and type rules */\r\n"
                "int main() {\r\n"
                "    int a[3];\r\n"
                "    int i;\r\n"
                "    for (i = 0; i < 3; i++) {\r\n"
                "        a[i] = i + 1;\r\n"
                "    }\r\n"
                "    printf(\"a = %d %d %d\\n\", a[0], a[1], a[2]);\r\n"
                "\r\n"
                "    /* integer division keeps truncating */\r\n"
                "    printf(\"1/3 = %d, 1.0/3 = %f\\n\", 1 / 3, 1.0 / 3);\r\n"
                "\r\n"
                "    /* a double stored into an int slot loses the fraction */\r\n"
                "    int n = 3.99;\r\n"
                "    printf(\"int n = 3.99 -> %d\\n\", n);\r\n"
                "\r\n"
                "    /* %d on a double truncates */\r\n"
                "    printf(\"%d\\n\", 2.75);\r\n"
                "\r\n"
                "    /* out of range subscript is caught, not a crash */\r\n"
                "    a[5] = 1;\r\n"
                "    printf(\"never printed\\n\");\r\n"
                "    return 0;\r\n"
                "}\r\n"
            ).encode("ascii"),
        )
        image.write_file(
            0,
            "VLA.C",
            (
                "/* VLA.C -- array size taken from a variable, C99 style */\r\n"
                "int main() {\r\n"
                "    int n = 6;\r\n"
                "    int a[n];\r\n"
                "    int i;\r\n"
                "    int sum = 0;\r\n"
                "\r\n"
                "    for (i = 0; i < n; i++) {\r\n"
                "        a[i] = i * i;\r\n"
                "    }\r\n"
                "    for (i = 0; i < n; i++) {\r\n"
                "        sum = sum + a[i];\r\n"
                "    }\r\n"
                "    printf(\"n=%d sum=%d\\n\", n, sum);\r\n"
                "\r\n"
                "    /* the size may be any expression, arrays included */\r\n"
                "    int lens[3];\r\n"
                "    lens[0] = 2;\r\n"
                "    lens[1] = 4;\r\n"
                "    lens[2] = 6;\r\n"
                "    int b[lens[2]];\r\n"
                "    for (i = 0; i < 6; i++) {\r\n"
                "        b[i] = 10 + i;\r\n"
                "    }\r\n"
                "    printf(\"b = %d %d %d %d\\n\", b[0], b[1], b[2], b[5]);\r\n"
                "\r\n"
                "    double d[n];\r\n"
                "    for (i = 0; i < n; i++) {\r\n"
                "        d[i] = 0.5 * i;\r\n"
                "    }\r\n"
                "    printf(\"d[3]=%f d[5]=%f\\n\", d[3], d[5]);\r\n"
                "\r\n"
                "    /* declared in a loop: freed and taken again every pass */\r\n"
                "    for (i = 1; i <= 3; i++) {\r\n"
                "        int t[i * 2];\r\n"
                "        int j;\r\n"
                "        for (j = 0; j < i * 2; j++) {\r\n"
                "            t[j] = j;\r\n"
                "        }\r\n"
                "        printf(\"pass %d len %d last %d\\n\", i, i * 2, t[i * 2 - 1]);\r\n"
                "    }\r\n"
                "    printf(\"done\\n\");\r\n"
                "    return 0;\r\n"
                "}\r\n"
            ).encode("ascii"),
        )
        image.write_file(
            0,
            "VLAREC.C",
            (
                "/* VLAREC.C -- every recursion level gets its own array */\r\n"
                "int walk(int k) {\r\n"
                "    int buf[k];\r\n"
                "    int i;\r\n"
                "\r\n"
                "    for (i = 0; i < k; i++) {\r\n"
                "        buf[i] = k * 100 + i;\r\n"
                "    }\r\n"
                "    if (k > 1) {\r\n"
                "        return walk(k - 1) + buf[k - 1];\r\n"
                "    }\r\n"
                "    printf(\"bottom k=%d buf[0]=%d\\n\", k, buf[0]);\r\n"
                "    return buf[0];\r\n"
                "}\r\n"
                "\r\n"
                "int main() {\r\n"
                "    printf(\"walk(4)=%d\\n\", walk(4));\r\n"
                "    return 0;\r\n"
                "}\r\n"
            ).encode("ascii"),
        )
        image.write_file(
            0,
            'PTR.C',
            (
                '/* PTR.C -- address of, dereference, pointer arithmetic */\r\n'
                'int main() {\r\n'
                '    int x = 41;\r\n'
                '    int *p = &x;\r\n'
                '    int a[5];\r\n'
                '    int i;\r\n'
                '    int *q;\r\n'
                '\r\n'
                '    printf("x=%d *p=%d\\n", x, *p);\r\n'
                '    *p = *p + 1;\r\n'
                '    printf("after *p=x+1: x=%d\\n", x);\r\n'
                '\r\n'
                '    for (i = 0; i < 5; i++) {\r\n'
                '        a[i] = i * 10;\r\n'
                '    }\r\n'
                '    q = a;\r\n'
                '    printf("q[2]=%d *(q+3)=%d\\n", q[2], *(q + 3));\r\n'
                '    q = q + 4;\r\n'
                '    printf("after q=q+4: *q=%d\\n", *q);\r\n'
                '\r\n'
                '    double d[3];\r\n'
                '    double *dp = d;\r\n'
                '    dp[1] = 2.5;\r\n'
                '    printf("dp[1]=%f d[1]=%f\\n", dp[1], d[1]);\r\n'
                '\r\n'
                '    int *nul = 0;\r\n'
                '    if (nul == 0) {\r\n'
                '        printf("null pointer equals 0\\n");\r\n'
                '    }\r\n'
                '    printf("sizeof(int *) = %d\\n", sizeof(int *));\r\n'
                '    return 0;\r\n'
                '}\r\n'
            ).encode("ascii"),
        )
        image.write_file(
            0,
            'STRUCT.C',
            (
                '/* STRUCT.C -- struct types, members, copying, pointers to structs */\r\n'
                'struct point {\r\n'
                '    int x;\r\n'
                '    int y;\r\n'
                '};\r\n'
                '\r\n'
                'struct box {\r\n'
                '    struct point lo;\r\n'
                '    struct point hi;\r\n'
                '};\r\n'
                '\r\n'
                'int rect_area(struct box *b) {\r\n'
                '    int w = b->hi.x - b->lo.x;\r\n'
                '    int h = b->hi.y - b->lo.y;\r\n'
                '    return w * h;\r\n'
                '}\r\n'
                '\r\n'
                'int main() {\r\n'
                '    struct point p;\r\n'
                '    struct point q;\r\n'
                '    struct box b;\r\n'
                '\r\n'
                '    p.x = 3;\r\n'
                '    p.y = 4;\r\n'
                '    printf("p = (%d, %d)\\n", p.x, p.y);\r\n'
                '\r\n'
                '    q = p;\r\n'
                '    q.x = 10;\r\n'
                '    printf("after q=p and q.x=10: p.x=%d q.x=%d\\n", p.x, q.x);\r\n'
                '\r\n'
                '    b.lo.x = 1;\r\n'
                '    b.lo.y = 2;\r\n'
                '    b.hi.x = 8;\r\n'
                '    b.hi.y = 6;\r\n'
                '    printf("box area = %d\\n", rect_area(&b));\r\n'
                '\r\n'
                '    struct point *pp = &p;\r\n'
                '    pp->y = 40;\r\n'
                '    printf("pp->y=%d p.y=%d\\n", pp->y, p.y);\r\n'
                '\r\n'
                '    printf("sizeof(struct point)=%d sizeof(struct box)=%d\\n",\r\n'
                '           sizeof(struct point), sizeof(struct box));\r\n'
                '    return 0;\r\n'
                '}\r\n'
            ).encode("ascii"),
        )
        image.write_file(
            0,
            'MATRIX.C',
            (
                '/* MATRIX.C -- two dimensional arrays and row pointers */\r\n'
                'int main() {\r\n'
                '    int m[3][4];\r\n'
                '    int i;\r\n'
                '    int j;\r\n'
                '    int sum = 0;\r\n'
                '\r\n'
                '    for (i = 0; i < 3; i++) {\r\n'
                '        for (j = 0; j < 4; j++) {\r\n'
                '            m[i][j] = i * 10 + j;\r\n'
                '        }\r\n'
                '    }\r\n'
                '    printf("m[0][0]=%d m[2][3]=%d\\n", m[0][0], m[2][3]);\r\n'
                '\r\n'
                '    for (i = 0; i < 3; i++) {\r\n'
                '        for (j = 0; j < 4; j++) {\r\n'
                '            sum = sum + m[i][j];\r\n'
                '        }\r\n'
                '    }\r\n'
                '    printf("sum=%d\\n", sum);\r\n'
                '\r\n'
                '    int *row = m[1];\r\n'
                '    printf("row[2]=%d\\n", row[2]);\r\n'
                '\r\n'
                '    double grid[2][2];\r\n'
                '    grid[0][0] = 1.5;\r\n'
                '    grid[1][1] = 2.5;\r\n'
                '    printf("grid[0][0]=%f grid[1][1]=%f\\n", grid[0][0], grid[1][1]);\r\n'
                '    printf("sizeof(m)=%d\\n", sizeof(m));\r\n'
                '    return 0;\r\n'
                '}\r\n'
            ).encode("ascii"),
        )
        image.write_file(
            0,
            'INIT.C',
            (
                '/* INIT.C -- initialiser lists, nested and global */\r\n'
                'int g[3] = {7, 8, 9};\r\n'
                '\r\n'
                'int main() {\r\n'
                '    int a[5] = {1, 2, 3};\r\n'
                '    double d[3] = {1.5, 2.5, 3.5};\r\n'
                '    int m[2][3] = {{1, 2, 3}, {4, 5, 6}};\r\n'
                '\r\n'
                '    printf("g = %d %d %d\\n", g[0], g[1], g[2]);\r\n'
                '    printf("a = %d %d %d %d %d\\n", a[0], a[1], a[2], a[3], a[4]);\r\n'
                '    printf("d[1]=%f\\n", d[1]);\r\n'
                '    printf("m[0][2]=%d m[1][2]=%d\\n", m[0][2], m[1][2]);\r\n'
                '    return 0;\r\n'
                '}\r\n'
            ).encode("ascii"),
        )
        image.write_file(
            0,
            'HEAP.C',
            (
                '/* HEAP.C -- malloc, free, pointer indexing */\r\n'
                'int main() {\r\n'
                '    int *p = malloc(10 * 4);\r\n'
                '    int *q;\r\n'
                '    int i;\r\n'
                '\r\n'
                '    for (i = 0; i < 10; i++) {\r\n'
                '        p[i] = i * i;\r\n'
                '    }\r\n'
                '    printf("p[4]=%d p[9]=%d\\n", p[4], p[9]);\r\n'
                '\r\n'
                '    q = malloc(3 * 4);\r\n'
                '    q[0] = 100;\r\n'
                '    q[1] = 200;\r\n'
                '    q[2] = 300;\r\n'
                '    printf("q = %d %d %d\\n", q[0], q[1], q[2]);\r\n'
                '\r\n'
                '    free(p);\r\n'
                '    p = malloc(5 * 4);\r\n'
                '    for (i = 0; i < 5; i++) {\r\n'
                '        p[i] = i + 7;\r\n'
                '    }\r\n'
                '    printf("after free+malloc: %d .. %d\\n", p[0], p[4]);\r\n'
                '\r\n'
                '    double *d = malloc(4 * 8);\r\n'
                '    d[2] = 3.25;\r\n'
                '    printf("d[2]=%f\\n", d[2]);\r\n'
                '    printf("sizeof(double)=%d\\n", sizeof(double));\r\n'
                '\r\n'
                '    free(q);\r\n'
                '    free(d);\r\n'
                '    printf("heap still works: %d\\n", 6 * 7);\r\n'
                '    return 0;\r\n'
                '}\r\n'
            ).encode("ascii"),
        )
        image.write_file(
            0,
            'SARR.C',
            (
                '/* SARR.C -- array of structs, pointer to struct, member access */\r\n'
                'struct pt {\r\n'
                '    int x;\r\n'
                '    int y;\r\n'
                '};\r\n'
                '\r\n'
                'int main() {\r\n'
                '    struct pt a[3];\r\n'
                '    int i;\r\n'
                '\r\n'
                '    for (i = 0; i < 3; i++) {\r\n'
                '        a[i].x = i;\r\n'
                '        a[i].y = i * 10;\r\n'
                '    }\r\n'
                '    printf("a[0].y=%d a[1].y=%d a[2].y=%d\\n", a[0].y, a[1].y, a[2].y);\r\n'
                '\r\n'
                '    struct pt *p = a;\r\n'
                '    printf("p[2].x=%d (p+1)->y=%d\\n", p[2].x, (p + 1)->y);\r\n'
                '\r\n'
                '    printf("sizeof(a)=%d sizeof(struct pt)=%d\\n",\r\n'
                '           sizeof(a), sizeof(struct pt));\r\n'
                '    return 0;\r\n'
                '}\r\n'
            ).encode("ascii"),
        )
        image.write_file(
            0,
            'RETS.C',
            (
                '/* RETS.C -- functions that return a struct */\r\n'
                'struct point {\r\n'
                '    int x;\r\n'
                '    int y;\r\n'
                '};\r\n'
                '\r\n'
                'struct point make(int x, int y) {\r\n'
                '    struct point p;\r\n'
                '    p.x = x;\r\n'
                '    p.y = y;\r\n'
                '    return p;\r\n'
                '}\r\n'
                '\r\n'
                'struct point swap(struct point v) {\r\n'
                '    struct point r;\r\n'
                '    r.x = v.y;\r\n'
                '    r.y = v.x;\r\n'
                '    return r;\r\n'
                '}\r\n'
                '\r\n'
                'int main() {\r\n'
                '    struct point p = make(3, 4);\r\n'
                '    printf("p = (%d, %d)\\n", p.x, p.y);\r\n'
                '\r\n'
                '    struct point q;\r\n'
                '    q = make(7, 8);\r\n'
                '    printf("q = (%d, %d)\\n", q.x, q.y);\r\n'
                '\r\n'
                '    printf("direct: %d %d\\n", make(5, 6).x, make(5, 6).y);\r\n'
                '\r\n'
                '    struct point r = swap(q);\r\n'
                '    printf("after swap(q): (%d, %d)\\n", r.x, r.y);\r\n'
                '    printf("q untouched: (%d, %d)\\n", q.x, q.y);\r\n'
                '    return 0;\r\n'
                '}\r\n'
            ).encode("ascii"),
        )
        image.write_file(
            0,
            'PTR2.C',
            (
                '/* PTR2.C -- pointers to pointers, array of pointers */\r\n'
                'int main() {\r\n'
                '    int x = 7;\r\n'
                '    int *p = &x;\r\n'
                '    int **pp = &p;\r\n'
                '    int ***ppp = &pp;\r\n'
                '\r\n'
                '    printf("x=%d *p=%d **pp=%d ***ppp=%d\\n", x, *p, **pp, ***ppp);\r\n'
                '\r\n'
                '    **pp = 42;\r\n'
                '    printf("after **pp=42: x=%d\\n", x);\r\n'
                '\r\n'
                '    int *q = *pp;\r\n'
                '    *q = *q + 1;\r\n'
                '    printf("through *pp: x=%d\\n", x);\r\n'
                '\r\n'
                '    int a = 10;\r\n'
                '    int b = 20;\r\n'
                '    int *tbl[2];\r\n'
                '    tbl[0] = &a;\r\n'
                '    tbl[1] = &b;\r\n'
                '    printf("array of pointers: %d %d\\n", *tbl[0], *tbl[1]);\r\n'
                '\r\n'
                '    printf("sizeof(int*)=%d sizeof(int**)=%d\\n", sizeof(int *), sizeof(int **));\r\n'
                '    printf("pp == &p: %d\\n", pp == &p);\r\n'
                '    return 0;\r\n'
                '}\r\n'
            ).encode("ascii"),
        )
        image.write_file(
            0,
            'MATH.H',
            (
                '/* MATH.H -- math functions are built into the cc interpreter.\r\n'
                ' * Just #include "MATH.H" and call:\r\n'
                ' *   sqrt(x)  pow(x,y)  fabs(x)  floor(x)  ceil(x)\r\n'
                ' *   exp(x)   log(x)    sin(x)  cos(x)    abs(i)\r\n'
                ' * No declarations are needed: the interpreter knows them.\r\n'
                ' */\r\n'
            ).encode("ascii"),
        )
        image.write_file(
            0,
            'TYPEDEF.C',
            (
                '/* TYPEDEF.C -- type aliases */\r\n'
                'typedef int MyInt;\r\n'
                'typedef int *PInt;\r\n'
                'typedef struct point {\r\n'
                '    int x;\r\n'
                '    int y;\r\n'
                '} Point;\r\n'
                '\r\n'
                'int main() {\r\n'
                '    MyInt a = 42;\r\n'
                '    PInt p = &a;\r\n'
                '    Point q;\r\n'
                '    q.x = 3;\r\n'
                '    q.y = 4;\r\n'
                '    printf("a=%d *p=%d qsum=%d\\n", a, *p, q.x + q.y);\r\n'
                '\r\n'
                '    typedef double Real;\r\n'
                '    Real r = 2.5;\r\n'
                '    printf("r=%.2f\\n", r);\r\n'
                '    return 0;\r\n'
                '}\r\n'
            ).encode("ascii"),
        )
        image.write_file(
            0,
            'MATH.C',
            (
                '/* MATH.C -- built-in math library */\r\n'
                '#include "MATH.H"\r\n'
                '\r\n'
                'int main() {\r\n'
                '    printf("sqrt(2)=%.6f\\n", sqrt(2.0));\r\n'
                '    printf("sqrt(144)=%.1f\\n", sqrt(144.0));\r\n'
                '    printf("pow(2,10)=%.0f\\n", pow(2.0, 10.0));\r\n'
                '    printf("pow(2.5,2)=%.2f\\n", pow(2.5, 2.0));\r\n'
                '    printf("floor(3.7)=%.0f ceil(3.2)=%.0f\\n", floor(3.7), ceil(3.2));\r\n'
                '    printf("fabs(-4.5)=%.1f abs(-9)=%d\\n", fabs(-4.5), abs(-9));\r\n'
                '    printf("sin(0)=%.4f cos(0)=%.4f\\n", sin(0.0), cos(0.0));\r\n'
                '    printf("sin(pi/2)=%.4f cos(pi)=%.4f\\n", sin(1.5707963), cos(3.14159265));\r\n'
                '    return 0;\r\n'
                '}\r\n'
            ).encode("ascii"),
        )
        image.write_file(
            0,
            'PTRFMT.C',
            (
                '/* PTRFMT.C -- %p pointer formatting */\r\n'
                'int main() {\r\n'
                '    int x = 1;\r\n'
                '    int *p = &x;\r\n'
                '    int **pp = &p;\r\n'
                '    printf("p=%p pp=%p x=%d\\n", p, pp, x);\r\n'
                '    return 0;\r\n'
                '}\r\n'
            ).encode("ascii"),
        )
        image.write_file(
            0,
            'ENUM.C',
            (
                '/* ENUM.C -- enumeration constants */\r\n'
                'enum color { RED, GREEN, BLUE };\r\n'
                'enum mode { OFF = 0, ON = 10, AUTO };\r\n'
                'int main(void) {\r\n'
                '    int c = GREEN;\r\n'
                '    printf("RED=%d GREEN=%d BLUE=%d\\n", RED, GREEN, BLUE);\r\n'
                '    printf("OFF=%d ON=%d AUTO=%d\\n", OFF, ON, AUTO);\r\n'
                '    printf("c=%d\\n", c);\r\n'
                '    if (c == GREEN) {\r\n'
                '        printf("green ok\\n");\r\n'
                '    }\r\n'
                '    return 0;\r\n'
                '}\r\n'
            ).encode("ascii"),
        )
        image.write_file(
            0,
            'UNION.C',
            (
                '/* UNION.C -- shared-storage union */\r\n'
                'union data {\r\n'
                '    int i;\r\n'
                '    double d;\r\n'
                '    char c;\r\n'
                '};\r\n'
                'int main(void) {\r\n'
                '    union data u;\r\n'
                '    u.i = 0x41424344;\r\n'
                '    printf("union size=%d\\n", sizeof(u));\r\n'
                '    printf("i=%x\\n", u.i);\r\n'
                '    u.d = 3.5;\r\n'
                '    printf("d=%f\\n", u.d);\r\n'
                '    u.c = 65;\r\n'
                '    printf("c=%d i=%x\\n", u.c, u.i);\r\n'
                '    return 0;\r\n'
                '}\r\n'
            ).encode("ascii"),
        )
        image.write_file(
            0,
            'BITFIELD.C',
            (
                '/* BITFIELD.C -- packed bit fields */\r\n'
                'struct flags {\r\n'
                '    int a : 3;\r\n'
                '    int b : 5;\r\n'
                '    int c : 1;\r\n'
                '    int d : 4;\r\n'
                '};\r\n'
                'int main(void) {\r\n'
                '    struct flags f;\r\n'
                '    f.a = 3;\r\n'
                '    f.b = 15;\r\n'
                '    f.c = 0;\r\n'
                '    f.d = 7;\r\n'
                '    printf("sizeof=%d\\n", sizeof(f));\r\n'
                '    printf("a=%d b=%d c=%d d=%d\\n", f.a, f.b, f.c, f.d);\r\n'
                '    f.a = 7;\r\n'
                '    printf("a7=%d\\n", f.a);\r\n'
                '    f.b = 31;\r\n'
                '    printf("b31=%d\\n", f.b);\r\n'
                '    f.a = 10;\r\n'
                '    printf("a10=%d\\n", f.a);\r\n'
                '    f.a = -1;\r\n'
                '    printf("a-1=%d\\n", f.a);\r\n'
                '    return 0;\r\n'
                '}\r\n'
            ).encode("ascii"),
        )
        image.write_file(
            0,
            'FUNCPTR.C',
            (
                '/* FUNCPTR.C -- function pointers */\r\n'
                'int add(int a, int b) { return a + b; }\r\n'
                'int mul(int a, int b) { return a * b; }\r\n'
                'int main(void) {\r\n'
                '    int (*fp)(int, int);\r\n'
                '    fp = add;\r\n'
                '    printf("add(3,4)=%d\\n", fp(3, 4));\r\n'
                '    fp = mul;\r\n'
                '    printf("mul(3,4)=%d\\n", fp(3, 4));\r\n'
                '    int (*fp2)(int, int) = add;\r\n'
                '    printf("fp2(10,20)=%d\\n", fp2(10, 20));\r\n'
                '    return 0;\r\n'
                '}\r\n'
            ).encode("ascii"),
        )
        image.write_file(
            0,
            'ERRPTR.C',
            (
                '/* ERRPTR.C -- wild pointers are caught, not followed */\r\n'
                'int main() {\r\n'
                '    int *p = 0;\r\n'
                '    printf("about to dereference NULL\\n");\r\n'
                '    *p = 1;\r\n'
                '    printf("never printed\\n");\r\n'
                '    return 0;\r\n'
                '}\r\n'
            ).encode("ascii"),
        )
        image.write_file(
            0,
            "MYLIB.H",
            (
                "/* MiniOS C library: pulled in with #include \"MYLIB.H\" */\r\n"
                "int square(int v) {\r\n"
                "    return v * v;\r\n"
                "}\r\n"
                "\r\n"
                "int triple(int v) {\r\n"
                "    return v * 3;\r\n"
                "}\r\n"
            ).encode("ascii"),
        )
        image.write_file(
            0,
            "USEH.C",
            (
                "/* cc USEH.C -- demonstrates #include \"LIB.H\" */\r\n"
                "#include \"MYLIB.H\"\r\n"
                "\r\n"
                "int main() {\r\n"
                "    int i;\r\n"
                "    printf(\"including MYLIB.H worked\\n\");\r\n"
                "    for (i = 1; i <= 5; i++) {\r\n"
                "        printf(\"%d squared=%d tripled=%d\\n\", i, square(i), triple(i));\r\n"
                "    }\r\n"
                "    return 0;\r\n"
                "}\r\n"
            ).encode("ascii"),
        )
        image.write_file(
            0,
            "REN.BAT",
            (
                "@echo off\r\n"
                "REM rename + extension rename demo\r\n"
                "echo hello > A.TXT\r\n"
                "dir\r\n"
                "ren A.TXT B.TXT\r\n"
                "ren B.TXT .BAK\r\n"
                "dir\r\n"
                "del B.BAK\r\n"
                "echo === REN DEMO DONE ===\r\n"
            ).encode("ascii"),
        )
        image.write_file(
            0,
            "DEMO.BAT",
            (
                "@echo off\r\n"
                "REM MiniOS batch + rd/rmdir demo\r\n"
                "echo === STAGE1 mkdir/write/dir ===\r\n"
                "mkdir TESTDIR\r\n"
                "cd TESTDIR\r\n"
                "echo hello-from-bat > A.TXT\r\n"
                "dir\r\n"
                "cd ..\r\n"
                "echo.\r\n"
                "echo === STAGE2 rd non-empty fails ===\r\n"
                "rd TESTDIR\r\n"
                "pause\r\n"
                "echo.\r\n"
                "echo === STAGE3 del then rd ===\r\n"
                "cd TESTDIR\r\n"
                "del A.TXT\r\n"
                "cd ..\r\n"
                "rd TESTDIR\r\n"
                "mkdir EMPTYDIR\r\n"
                "rd EMPTYDIR\r\n"
                "echo.\r\n"
                "echo === FINAL DIR ===\r\n"
                "dir\r\n"
                "pause\r\n"
                "echo === DEMO DONE ===\r\n"
            ).encode("ascii"),
        )
        # Windows-CMD-style batch demo / self-test (goto, set, if, for,
        # call, parameters).  Run it with:  winbat.bat alpha beta gamma
        image.write_file(
            0,
            "WINBAT.BAT",
            (
                """@echo off
echo ==== WINBAT START ====
echo [T1] set and expand
set NAME=MiniOS
set NUM=42
echo name=%NAME% num=%NUM%
echo cd=%CD%
set TMP=delete-me
echo tmp-before=%TMP%
set TMP=
echo tmp-after=[%TMP%]
echo random=%RANDOM%
echo [T2] arguments
echo a0=%0
echo a1=%1
echo a2=%2
echo a3=%3
echo all=%*
echo [T3] goto and label
goto skipbad
echo THIS-LINE-SHOULD-NOT-APPEAR
:skipbad
echo goto-skip-OK
set X=go
if "%X%"=="go" goto target
echo conditional-goto-FAIL
:target
echo conditional-goto-OK
echo [T4] if
if exist README.TXT echo exist-file-OK
if exist DIR echo exist-dir-OK
if not exist NOPE.TXT echo not-exist-OK
if defined NAME echo defined-OK
if not defined MISSINGVAR echo not-defined-OK
set A=hello
set B=hello
if "%A%"=="%B%" echo string-eq-OK
if not "%A%"=="world" echo string-neq-OK
if exist README.TXT if "%A%"=="hello" echo nested-if-OK
echo [T5] for list
for %%i in (a b c) do echo item-%%i
echo [T6] for wildcard
for %%f in (*.TXT) do echo txt-%%f
echo [T7] call sub with args
call WINSUB.BAT sub1 sub2
echo back-from-sub
echo [T8] call sub without args
call WINSUB.BAT
echo after-second-call
echo [T9] for-l
for /l %%i in (1,1,3) do echo num-%%i
for /l %%i in (3,-1,1) do echo down-%%i
echo [T10] for-d
for /d %%d in (*) do echo dir-%%d
for /d %%d in (DIR) do echo dir-literal-%%d
echo [T11] errorlevel
call WINSUB.BAT
echo el-after-sub=%ERRORLEVEL%
if errorlevel 7 echo el-ge7-OK
if not errorlevel 8 echo el-lt8-OK
echo ==== WINBAT END ====
"""
            ).replace("\n", "\r\n").encode("ascii"),
        )
        image.write_file(
            0,
            "WINSUB.BAT",
            (
                """@echo off
echo --- SUB start ---
echo sub0=%0
echo sub1=%1
echo sub2=%2
echo suball=%*
shift
echo shift1: sub1=%1 sub2=%2
shift
echo shift2: sub1=%1
echo --- SUB end ---
exit /b 7
echo sub-after-exit-SHOULD-NOT-PRINT
"""
            ).replace("\n", "\r\n").encode("ascii"),
        )
        image.write_file(
            0,
            "EOFTEST.BAT",
            (
                """@echo off
echo eoftest-before
goto :eof
echo eoftest-after-SHOULD-NOT-PRINT
"""
            ).replace("\n", "\r\n").encode("ascii"),
        )

        # ---- cc 3.0-dev: new language features -------------------------
        image.write_file(
            0,
            "FEAT.C",
            r'''/* FEAT.C -- char constants, do-while, switch, unsigned, array
 * parameters, function-pointer arrays, object-like macros, new formats. */
#include <stdio.h>

#define STEP 7
#define GREET "hi"

int sum_arr(int a[], int n) {
    int i;
    int s;
    s = 0;
    for (i = 0; i < n; i++) {
        s = s + a[i];
    }
    return s;
}

int add2(int x) {
    return x + 2;
}

int mul3(int x) {
    return x * 3;
}

int main() {
    int arr[5] = {10, 20, 30, 40, 50};
    int (*fps[2])(int);
    unsigned int u;
    int sw;
    int r;
    int i;

    printf("char A=%d nl=%d zero=%d\n", 'A', '\n', '\0');
    printf("macro STEP=%d GREET=%s\n", STEP, GREET);

    i = 0;
    do {
        i = i + 1;
    } while (i < 3);
    printf("dowhile=%d want3\n", i);

    sw = 2;
    switch (sw) {
        case 1:
            printf("sw1\n");
            break;
        case 2:
            printf("sw2\n");
            break;
        case 3:
            printf("sw3\n");
            break;
        default:
            printf("swd\n");
            break;
    }
    sw = 9;
    switch (sw) {
        case 1:
            printf("x1\n");
            break;
        default:
            printf("swdefault\n");
            break;
    }

    u = 300;
    printf("u=%u oct=%o hex=%x\n", u, u, u);
    u = 10;
    printf("udiv=%u umod=%u\n", u / 3, u % 3);

    r = sum_arr(arr, 5);
    printf("sum=%d want150\n", r);

    fps[0] = add2;
    fps[1] = mul3;
    printf("fp0=%d want5\n", fps[0](3));
    printf("fp1=%d want12\n", fps[1](4));

    printf("e=%e g=%g\n", 123.456, 123.456);
    printf("gint=%g\n", 100.0);
    printf("ld=%ld\n", 1234567);
    return 0;
}
'''.replace("\n", "\r\n").encode("ascii"),
        )

        # ---- cc 3.0-dev: string/memory/convert/sprintf ----------------
        image.write_file(
            0,
            "STRLIB.C",
            r'''/* STRLIB.C -- string/memory/convert/sprintf/calloc builtins. */
#include <string.h>
#include <stdlib.h>

int main() {
    char buf[64];
    char dst[32];
    char a[32];
    int n;
    int *p;

    strcpy(dst, "Hello");
    strcat(dst, " World");
    printf("dst=%s len=%d\n", dst, strlen(dst));
    printf("cmp=%d want0\n", strcmp(dst, "Hello World"));
    printf("cmp2=%d\n", strcmp("abc", "abd"));

    strncpy(a, "abcdef", 3);
    a[3] = '\0';
    printf("ncpy=%s wantabc\n", a);

    memset(buf, 0, 64);
    memcpy(buf, "12345", 6);
    printf("mem=%s\n", buf);
    printf("memcmp=%d want0\n", memcmp(buf, "12345", 6));

    printf("atoi=%d want-42\n", atoi("  -42x"));
    printf("atof=%f\n", atof("3.5"));
    printf("rand=%d %d\n", rand(), rand());

    n = sprintf(buf, "num=%d hex=%x str=%s", 255, 255, "ok");
    printf("sprintf len=%d text=%s\n", n, buf);

    n = snprintf(buf, 8, "abcdefghijklmnop");
    printf("snprintf n=%d buf=%s\n", n, buf);

    p = calloc(4, 4);
    p[0] = 11;
    p[1] = 22;
    printf("calloc=%d %d zero=%d\n", p[0], p[1], p[2]);
    free(p);
    return 0;
}
'''.replace("\n", "\r\n").encode("ascii"),
        )

        # ---- cc 3.0-dev: FAT12 file IO --------------------------------
        image.write_file(
            0,
            "FILEIO.C",
            r'''/* FILEIO.C -- fopen/fputs/fputc/fread/fgets/fclose on FAT12. */
#include <stdio.h>

int main() {
    FILE *f;
    char buf[128];
    int n;

    f = fopen("CCIO.TXT", "w");
    if (f == 0) {
        printf("open-write FAIL\n");
        return 1;
    }
    fputs("Hello file IO!\n", f);
    fputc('X', f);
    fputc('\n', f);
    fclose(f);

    f = fopen("CCIO.TXT", "r");
    if (f == 0) {
        printf("open-read FAIL\n");
        return 1;
    }
    n = fread(buf, 1, 127, f);
    buf[n] = '\0';
    printf("read %d bytes: [%s]\n", n, buf);
    fclose(f);

    f = fopen("CCIO.TXT", "r");
    while (!feof(f)) {
        if (fgets(buf, 64, f) == 0) {
            break;
        }
        printf("line: %s", buf);
    }
    fclose(f);
    printf("FILEIO DONE\n");
    return 0;
}
'''.replace("\n", "\r\n").encode("ascii"),
        )

        # ---- cc long long / int64 demo --------------------------------
        image.write_file(
            0,
            "LL.C",
            r'''#include <stdio.h>
#include <stdint.h>
#include <limits.h>
#include <stdbool.h>
typedef struct Q { long long a; unsigned long long b; } Q;
long long sum3(long long a, long long b, long long c) { return a + b + c; }
int main(void) {
    Q q = {.a = -5000000000LL, .b = UINT64_MAX};
    long long arr[3] = {10000000000LL, -3, 5};
    uint64_t u = UINT64_MAX;
    int64_t i = INT64_MIN;
    bool ok = (LLONG_MAX == INT64_MAX) && (u == ULLONG_MAX);
    _Static_assert(sizeof(long long) == 8, "ll 8");
    printf("q=%lld,%llu arr=%lld,%lld u=%llu i=%lld ok=%d\n",
           q.a, q.b, arr[0], arr[1], u, i, (int)ok);
    printf("sum=%lld cast=%lld dbl=%.1f\n", sum3(1LL, 2LL, 3LL),
           (long long)arr[1] * 7LL, (double)arr[0]);
    return 0;
}
'''.replace("\n", "\r\n").encode("ascii"),
        )

        # ---- cc C23 attrs / binary literals / elifdef demo -------------
        image.write_file(
            0,
            "C23B.C",
            r'''#include <stdio.h>
#include <stdbool.h>
#define FEAT 1
[[nodiscard]] int add1(int x) { return x + 1; }
int main(void) {
    bool b = 5;
    int a = 0b1010'1010;
    long long big = 0b1'00000000'00000000'00000000'00000000LL;
    int sep = 1'000'000;
    int x = 0;
    [[maybe_unused]] int t = 0;
#if 0
    x = 1;
#elifdef FEAT
    x = 2;
#elifndef NOPE
    x = 3;
#endif
    b = 2;
    printf("a=%d b=%d big=%lld sep=%d x=%d add=%d\n",
           a, (int)b, big, sep, x, add1(41));
    printf("boolcast=%d\n", (int)(bool)42);
    return 0;
}
'''.replace("\n", "\r\n").encode("ascii"),
        )

        # ---- cc C23 keywords demo --------------------------------------
        image.write_file(
            0,
            "C23.C",
            r'''#include <stdio.h>
#include <stdbool.h>
#include <assert.h>
#include <stdalign.h>
#include <stdnoreturn.h>
typedef struct P { int x; int y; } P;
static int fact(int n) {
    int r = 1;
    int i = 2;
again:
    if (i > n) goto done;
    r *= i;
    i++;
    goto again;
done:
    return r;
}
int main(void) {
    int x = _Generic(1, int: 11, double: 22, default: 33);
    int y = _Generic(1.0, int: 11, double: 22, default: 33);
    const char *tag = _Generic((char *)0, char *: "ptr", int: "int", default: "?");
    bool b = true;
    int *np = nullptr;
    typeof(x) z = 7;
    alignas(16) int aa = 9;
    _Static_assert(sizeof(int) == 4, "int must be 4");
    static_assert(__STDC_VERSION__ >= 202311L, "C23 required");
    printf("g=%d,%d,%s fact=%d b=%d np=%d z=%d aa=%d al=%d,%d\n",
           x, y, tag, fact(5), (int)b, np == 0, z, aa,
           (int)alignof(int), (int)alignof(double));
    int i = 0, s = 0;
loop:
    s += i;
    i++;
    if (i <= 4) goto loop;
    printf("s=%d sizeof_bool=%d ver=%ld\n", s, (int)sizeof(bool),
           (long)__STDC_VERSION__);
    return 0;
}
'''.replace("\n", "\r\n").encode("ascii"),
        )

        # ---- cc standard C demo ---------------------------------------
        image.write_file(
            0,
            "STD.C",
            r'''#include <stdio.h>
#include <stdint.h>
#include <stddef.h>
#include <assert.h>
#define SQR(x) ((x)*(x))
#define VER 3
#define XSTR(x) #x
#define STR(x) XSTR(x)
typedef struct Pair { int x; int y; } Pair;
enum Color { RED=1, GREEN, BLUE=7 };
static int add8(int a, int b, int c, int d, int e, int f, int g, int h);
int add8(int a, int b, int c, int d, int e, int f, int g, int h) {
    return a + b + c + d + e + f + g + h;
}
int main(void) {
    Pair p = {.y=9, .x=4};
    int a[5] = {[1]=10, [3]=30};
    uint32_t u = UINT32_MAX;
    const char *s = "ab" "cd";
    int z = 0;
    assert(p.x + p.y == 13);
    z += p.x; z *= 3; z |= 8; z <<= 1;
    printf("STD8=%d pair=%d arr=%d off=%d\n",
           add8(1,2,3,4,5,6,7,8), p.x+p.y, a[1]+a[3],
           (int)offsetof(Pair, y));
    printf("u=%u c=%d s=%s sq=%d ver=%s z=%d\n",
           u, GREEN, s, SQR(5), STR(VER), z);
    printf("STD OK\n");
    return 0;
}
'''.replace("\n", "\r\n").encode("ascii"),
        )

        # ---- cc 3.0-dev: compile-to-bin demo source -------------------
        image.write_file(
            0,
            "BINDEMO.C",
            r'''/* BINDEMO.C -- compile with: cc -c BINDEMO.C BINDEMO.BIN
 * then run with: cc BINDEMO.BIN  or  app BINDEMO.BIN. */
#include <stdio.h>

int main() {
    int i;
    int s;
    s = 0;
    for (i = 1; i <= 10; i++) {
        s = s + i;
    }
    printf("BINDEMO sum1..10=%d want55\n", s);
    printf("BINDEMO OK\n");
    return 0;
}
'''.replace("\n", "\r\n").encode("ascii"),
        )

        # ---- cc 3.0-dev: char is a real 1-byte type ------------------
        image.write_file(
            0,
            "CHAR.C",
            r'''/* CHAR.C -- char is 1 byte: byte indexing, char* stepping,
 * signed/unsigned extension.  This is the byte-buffer model used by
 * file IO, strings and (later) image conversion. */
#include <stdio.h>
#include <string.h>

int main() {
    char b[8];
    char *p;
    unsigned char uc;
    char sc;
    int i;

    printf("sizeof(char)=%d want1\n", sizeof(char));

    b[0] = 'A';
    b[1] = 'B';
    b[2] = 'C';
    b[3] = '\0';
    printf("bytes=%s wantABC\n", b);

    strcpy(b, "XYZ");
    p = b;
    printf("p0=%c p1=%c p2=%c\n", *p, *(p + 1), *(p + 2));

    uc = 200;
    sc = 200;
    printf("uc=%d want200 sc=%d want-56\n", uc, sc);

    printf("sizeof(b)=%d want8\n", sizeof(b));

    for (i = 0; i < 5; i++) {
        b[i] = 'a' + i;
    }
    b[5] = '\0';
    printf("loop=%s wantabcde\n", b);
    return 0;
}
'''.replace("\n", "\r\n").encode("ascii"),
        )

        # ---- cc 3.0-dev: edge-case probe batch 1 (language/format/lib) --
        image.write_file(
            0,
            "EDGE2.C",
            r'''/* EDGE2.C -- boundary probes: strchr literal, puts array,
 * width/sign, %s precision, %g, unsigned compare, recursion,
 * overlapping memmove, strncpy padding, switch fallthrough, macros. */
#include <stdio.h>
#include <string.h>

#define A 2
#define B A + 3

int fib(int n) {
    if (n <= 1) return n;
    return fib(n - 1) + fib(n - 2);
}

int sum3(int a[], int n) {
    int s = 0;
    int i;
    for (i = 0; i < n; i++) s = s + a[i];
    return s;
}

int main() {
    char b[24];
    char m[16];
    int arr[5];
    int x;
    int i;
    unsigned int u;
    unsigned int ui;
    int *p;
    char *q;

    arr[0] = 1; arr[1] = 2; arr[2] = 3; arr[3] = 4; arr[4] = 5;
    printf("arrparam=%d want15\n", sum3(arr, 5));
    printf("fib10=%d want55\n", fib(10));

    p = strchr("hello", 'l');
    printf("strchr1=%d want1\n", p != 0);
    p = strchr("hello", 'z');
    printf("strchr2=%d want0\n", p != 0);
    printf("strchr3=%c wantl\n", *strchr("hello", 'l'));

    strcpy(b, "PUTSOK");
    puts(b);

    printf("negw=[%5d][%05d]\n", -123, -123);
    printf("prec=[%.3s]\n", "abcdef");
    printf("g=[%g][%.2g][%.6g]\n", 12345.678, 12345.678, 12345.678);

    u = 0;
    i = -1;
    ui = i;
    printf("ucmp=%d want0\n", u > i);
    printf("ucmp2=%d want1\n", ui > u);

    strcpy(m, "abcdefgh");
    q = m + 2;
    printf("arradd=%c%c wantcd\n", q[0], q[1]);
    memmove(m + 2, m, 4);
    printf("move=%s wantababcdgh\n", m);

    memset(b, 'X', 8);
    strncpy(b, "abc", 3);
    printf("ncpy=%s wantabcXXXXX\n", b);

    x = 0;
    switch (2) {
        case 1: x = 1; break;
        case 2: x = 2;
        case 3: x = 3; break;
    }
    printf("sw=%d want3\n", x);

    printf("macro=%d want5\n", B);
    printf("charconst=%d want65\n", 'A');
    return 0;
}
'''.replace("\n", "\r\n").encode("ascii"),
        )

        # ---- cc 3.0-dev: file IO boundary probes ----------------------
        image.write_file(
            0,
            "EDGE3.C",
            r'''/* EDGE3.C -- file IO: basic r/w, append mode, seek/tell, fgets without
 * trailing newline, feof, partial-element fread. */
#include <stdio.h>
#include <string.h>

int main() {
    int f;
    int n;
    int i;
    int ok;
    char buf[512];
    char line[32];

    f = fopen("T1.TXT", "w");
    fputs("HELLO", f);
    fclose(f);
    f = fopen("T1.TXT", "r");
    n = fread(buf, 1, 5, f);
    buf[n] = 0;
    printf("basic n=%d want5 data=%s wantHELLO\n", n, buf);
    fclose(f);

    f = fopen("T2.TXT", "w");
    fputs("AAA", f);
    fclose(f);
    f = fopen("T2.TXT", "a");
    fputs("BBB", f);
    fclose(f);
    f = fopen("T2.TXT", "r");
    n = fread(buf, 1, 16, f);
    buf[n] = 0;
    printf("append n=%d want6 data=%s wantAAABBB\n", n, buf);
    fclose(f);

    f = fopen("T3.TXT", "w");
    fputs("0123456789", f);
    fclose(f);
    f = fopen("T3.TXT", "r");
    fseek(f, 3, 0);
    printf("tell=%d want3\n", ftell(f));
    n = fread(buf, 1, 4, f);
    buf[n] = 0;
    printf("seekread=%s want3456\n", buf);
    fclose(f);

    f = fopen("T4.TXT", "w");
    fputs("LINE1\nLINE2", f);
    fclose(f);
    f = fopen("T4.TXT", "r");
    fgets(line, 32, f);
    printf("l1len=%d want6\n", strlen(line));
    printf("l1=[%s]\n", line);
    fgets(line, 32, f);
    printf("l2len=%d want5\n", strlen(line));
    printf("l2=[%s]\n", line);
    printf("eof=%d want1\n", feof(f));
    fclose(f);

    f = fopen("T5.TXT", "w");
    fputs("0123456789", f);
    fclose(f);
    f = fopen("T5.TXT", "r");
    n = fread(buf, 4, 3, f);
    printf("partial=%d want2\n", n);
    fclose(f);

    /* Cross-sector append: 600 A's then 600 B's. The first file ends 88
     * bytes into sector 1; append must continue there, not overwrite it. */
    f = fopen("T6.TXT", "w");
    for (i = 0; i < 600; i++) fputc(65, f);
    fclose(f);
    f = fopen("T6.TXT", "a");
    for (i = 0; i < 600; i++) fputc(66, f);
    fclose(f);
    f = fopen("T6.TXT", "r");
    n = fread(buf, 1, 512, f);
    ok = 1;
    for (i = 0; i < n; i++) {
        if (buf[i] != 65) ok = 0;
    }
    printf("cross1 n=%d want512 allA=%d want1\n", n, ok);
    n = fread(buf, 1, 512, f);
    ok = 1;
    for (i = 0; i < n; i++) {
        if (i < 88) {
            if (buf[i] != 65) ok = 0;
        } else {
            if (buf[i] != 66) ok = 0;
        }
    }
    printf("cross2 n=%d want512 boundary=%d want1\n", n, ok);
    n = fread(buf, 1, 512, f);
    ok = 1;
    for (i = 0; i < n; i++) {
        if (buf[i] != 66) ok = 0;
    }
    printf("cross3 n=%d want176 allB=%d want1\n", n, ok);
    fclose(f);

    printf("EDGE3 DONE\n");
    return 0;
}
'''.replace("\n", "\r\n").encode("ascii"),
        )

        # ---- cc 3.0-dev: dangerous integer ops must be caught, not crash
        image.write_file(
            0,
            "DZ.C",
            r'''/* DZ.C -- divide by zero must be a cc runtime error, not a CPU fault. */
#include <stdio.h>
int main() {
    int z;
    int r;
    z = 0;
    r = 10 / z;
    printf("DZ reached after divide (bad) r=%d\n", r);
    return 0;
}
'''.replace("\n", "\r\n").encode("ascii"),
        )
        image.write_file(
            0,
            "OV.C",
            r'''/* OV.C -- INT_MIN / -1 overflows idiv; must be caught in software. */
#include <stdio.h>
int main() {
    int a;
    int r;
    a = -2147483647 - 1;
    r = a / -1;
    printf("OV reached after overflow (bad) r=%d\n", r);
    return 0;
}
'''.replace("\n", "\r\n").encode("ascii"),
        )
        image.write_file(
            0,
            "OVM.C",
            r'''/* OVM.C -- INT_MIN % -1 overflows idiv; must be caught in software. */
#include <stdio.h>
int main() {
    int a;
    int r;
    a = -2147483647 - 1;
    r = a % -1;
    printf("OVM reached after overflow (bad) r=%d\n", r);
    return 0;
}
'''.replace("\n", "\r\n").encode("ascii"),
        )

        # ---- cc 3.0-dev: deeper language/format probes (EDGE5) --------
        image.write_file(
            0,
            "EDGE5.C",
            r'''/* EDGE5.C -- 2D arrays, pointer subtraction/compare, multi-level ptr,
 * malloc, structs, %p, %.0g and INT_MIN printing. */
#include <stdio.h>
#include <stdlib.h>

struct Pt {
    int x;
    int y;
};

int main() {
    int m[2][3];
    int i;
    int j;
    char s[8];
    char *pc1;
    char *pc2;
    int a[6];
    int *pi1;
    int *pi2;
    int x;
    int *px;
    int **ppx;
    int *h;
    int k;
    int hs;
    struct Pt p;
    struct Pt arr[2];
    struct Pt *sp;
    int mn;

    for (i = 0; i < 2; i++) {
        for (j = 0; j < 3; j++) {
            m[i][j] = i * 10 + j;
        }
    }
    printf("m12=%d want12\n", m[1][2]);
    printf("m00=%d want0\n", m[0][0]);
    printf("m10=%d want10\n", m[1][0]);

    s[0] = 'a';
    s[1] = 'b';
    s[2] = 'c';
    s[3] = 'd';
    s[4] = 'e';
    s[5] = 'f';
    s[6] = 0;
    pc1 = s + 2;
    pc2 = s + 5;
    printf("pcsub=%d want3\n", pc2 - pc1);
    printf("pclt=%d want1\n", pc1 < pc2);
    printf("pceq=%d want0\n", pc1 == pc2);
    printf("pcval=%c wantc\n", *pc1);

    for (i = 0; i < 6; i++) {
        a[i] = i;
    }
    pi1 = a;
    pi2 = a + 4;
    printf("pisub=%d want4\n", pi2 - pi1);
    printf("pi2val=%d want4\n", *pi2);

    x = 42;
    px = &x;
    ppx = &px;
    printf("ppx=%d want42\n", **ppx);
    printf("ppxeq=%d want1\n", *ppx == px);

    h = malloc(10 * 4);
    for (k = 0; k < 10; k++) {
        h[k] = k;
    }
    hs = 0;
    for (k = 0; k < 10; k++) {
        hs = hs + h[k];
    }
    printf("mallocsum=%d want45\n", hs);
    free(h);

    p.x = 3;
    p.y = 4;
    printf("struct=%d want7\n", p.x + p.y);
    arr[0].x = 10;
    arr[0].y = 20;
    arr[1].x = 30;
    arr[1].y = 40;
    printf("structarr=%d want100\n",
           arr[0].x + arr[0].y + arr[1].x + arr[1].y);
    sp = &p;
    printf("arrow=%d want3\n", sp->x);

    printf("ptr=%p\n", &x);
    printf("g0=[%.0g]\n", 123.456);
    printf("g0b=[%.0g]\n", 0.00123);

    mn = -2147483647 - 1;
    printf("mn=%d want-2147483648\n", mn);

    printf("EDGE5 DONE\n");
    return 0;
}
'''.replace("\n", "\r\n").encode("ascii"),
        )
    else:
        image.write_file(
            0,
            "DATA.TXT",
            b"MiniOS D: drive data file.\r\n",
        )
        image.write_file(
            0,
            "README.TXT",
            b"D: is the second FAT16 partition.\r\n",
        )

    if extra:
        for name, data in extra:
            image.write_file(0, name, data)

    efi_dir = None
    if efi_files or win_efi is not None:
        efi_dir = image.make_directory(0, "EFI")

    if efi_files:
        boot_dir = image.make_directory(efi_dir, "BOOT")
        for name, data in efi_files:
            image.write_file(boot_dir, name, data)

    if win_efi is not None:
        mini_dir = image.make_directory(efi_dir, "MiniOS")
        image.write_file(mini_dir, "BOOTX64.EFI", win_efi)

    image.save(output)


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--drive", choices=["C", "D"], required=True)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--lang", choices=["en", "zh"], default="en",
                        help="pre-seed C:\\LANG.CFG (C: drive only)")
    parser.add_argument("--apps", type=Path, default=None,
                        help="directory of *.BIN external apps for C:")
    parser.add_argument("--efi", type=Path, default=None,
                        help="UEFI boot loader to install as C:\\EFI\\BOOT\\BOOTX64.EFI")
    parser.add_argument("--win-efi", type=Path, default=None,
                        help="Windows bootapp loader to install as C:\\EFI\\MiniOS\\BOOTX64.EFI")
    args = parser.parse_args()

    args.out.parent.mkdir(parents=True, exist_ok=True)

    extra = None
    if args.drive == "C":
        data_dir = Path(__file__).parent / "data"
        extra = []
        for name in ("HZK16", "U2G.BIN", "PINYIN.DAT"):
            path = data_dir / name
            if path.exists():
                extra.append((name, path.read_bytes()))
            else:
                print(f"warning: {path} missing; run tools/gen_pinyin_data.py",
                      file=sys.stderr)
        if args.apps is not None and args.apps.is_dir():
            for path in sorted(args.apps.iterdir()):
                if path.is_file() and not path.name.startswith("."):
                    extra.append((path.name.upper(), path.read_bytes()))

    efi_files = None
    win_efi = None
    if args.drive == "C" and args.efi is not None and args.efi.is_file():
        efi_files = [("BOOTX64.EFI", args.efi.read_bytes())]
    if args.drive == "C" and args.win_efi is not None and args.win_efi.is_file():
        win_efi = args.win_efi.read_bytes()

    build_drive(args.drive, args.out, args.lang, extra=extra,
                efi_files=efi_files, win_efi=win_efi)
    sectors = FAT16_TOTAL_SECTORS if args.drive == "C" else TOTAL_SECTORS
    print(f"created {args.out} ({sectors * SECTOR_SIZE} bytes)")


if __name__ == "__main__":
    main()
