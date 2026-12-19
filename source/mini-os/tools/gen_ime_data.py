#!/usr/bin/env python3
"""Generate the MiniOS Wubi IME data files.

Outputs into tools/data/:
  HZK16    262144 bytes, GB2312 16x16 dot matrix (87 zones x 94 chars x 32B).
           Rendered from Noto Sans Mono CJK SC so the glyphs fit the 16-row
           VGA cell exactly (the font's ascender metrics put the ink at
           y=5..21; drawing at y=-5 maps it to rows 0..15).
  U2G.BIN  sorted uint16 pairs (unicode codepoint, HZK16 index) for binary
           search at runtime.
  WUBI.DAT fixed 32-byte records: code[4] + count u8 + pad[3] + 8 x UTF-8
           candidate (3 bytes each).  Sorted by code.  Source: ibus-table
           wubi-jidian86.db (极点五笔 86 / 极爽词库 6.0), single-char rows.

The kernel has no heap and its .bss must stay below 0xA0000, so none of these
files are loaded wholesale: the kernel random-reads them through FAT12.
"""

from __future__ import annotations

import argparse
import sqlite3
import struct
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

FONT_PATH = "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc"
FONT_INDEX = 7  # Noto Sans Mono CJK SC
HZK_SIZE = 87 * 94 * 32
CAND_MAX = 8
RECORD_SIZE = 32


def gen_hzk16(out: Path) -> None:
    font = ImageFont.truetype(FONT_PATH, 16, index=FONT_INDEX)
    hzk = bytearray(HZK_SIZE)
    for qu in range(1, 88):
        for wei in range(1, 95):
            code = bytes([0xA0 + qu, 0xA0 + wei])
            try:
                ch = code.decode("gb2312")
            except UnicodeDecodeError:
                continue
            img = Image.new("L", (16, 16), 0)
            draw = ImageDraw.Draw(img)
            # Font bbox relative to the ascender top is y=5..21 (16 rows);
            # y=-5 places the full glyph inside cell rows 0..15.
            draw.text((0, -5), ch, font=font, fill=255)
            px = img.load()
            base = ((qu - 1) * 94 + (wei - 1)) * 32
            for row in range(16):
                left = 0
                right = 0
                for x in range(8):
                    if px[x, row] > 128:
                        left |= 0x80 >> x
                    if px[x + 8, row] > 128:
                        right |= 0x80 >> x
                hzk[base + row] = left
                hzk[base + 16 + row] = right
    out.write_bytes(bytes(hzk))
    print(f"HZK16: {out} ({out.stat().st_size} bytes)")


def gen_u2g(out: Path) -> None:
    records = []
    for qu in range(1, 88):
        for wei in range(1, 95):
            code = bytes([0xA0 + qu, 0xA0 + wei])
            try:
                ch = code.decode("gb2312")
            except UnicodeDecodeError:
                continue
            idx = (qu - 1) * 94 + (wei - 1)
            records.append((ord(ch), idx))
    records.sort()
    data = b"".join(struct.pack("<HH", cp, idx) for cp, idx in records)
    out.write_bytes(data)
    print(f"U2G.BIN: {out} ({len(records)} entries, {len(data)} bytes)")


def gen_wubi(db_path: Path, out: Path) -> None:
    con = sqlite3.connect(str(db_path))
    cur = con.cursor()
    rows = cur.execute(
        """
        SELECT tabkeys, phrase, freq FROM phrases
        WHERE length(tabkeys) BETWEEN 1 AND 4
          AND tabkeys GLOB '[a-z]*'
          AND length(phrase) = 1
        """
    ).fetchall()
    con.close()

    groups: dict[str, list[tuple[str, int]]] = {}
    for code, phrase, freq in rows:
        try:
            encoded = phrase.encode("gb2312")
        except UnicodeEncodeError:
            continue
        if len(encoded) != 2:
            continue
        groups.setdefault(code, []).append((phrase, freq))

    records = []
    for code, items in groups.items():
        items.sort(key=lambda item: -item[1])
        candidates = [p for p, _ in items[:CAND_MAX]]
        rec = bytearray(RECORD_SIZE)
        cb = code.encode("ascii")
        rec[0:len(cb)] = cb
        rec[4] = len(candidates)
        for i, phrase in enumerate(candidates):
            slot = phrase.encode("utf-8")[:3].ljust(3, b"\x00")
            rec[8 + i * 3:8 + i * 3 + 3] = slot
        assert len(rec) == RECORD_SIZE
        records.append(bytes(rec))

    records.sort(key=lambda r: r[0:4])
    header = b"WUBI1" + struct.pack("<I", len(records))
    out.write_bytes(header + b"".join(records))
    print(f"WUBI.DAT: {out} ({len(records)} codes, "
          f"{out.stat().st_size} bytes)")


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--db", default="/tmp/wubi_deb/usr/share/ibus-table/"
                                 "tables/wubi-jidian86.db")
    ap.add_argument("--outdir", default=str(Path(__file__).parent / "data"))
    args = ap.parse_args()

    outdir = Path(args.outdir)
    outdir.mkdir(parents=True, exist_ok=True)
    gen_hzk16(outdir / "HZK16")
    gen_u2g(outdir / "U2G.BIN")
    gen_wubi(Path(args.db), outdir / "WUBI.DAT")


if __name__ == "__main__":
    main()
