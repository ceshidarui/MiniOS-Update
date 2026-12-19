#!/usr/bin/env python3
"""Build PINYIN.DAT: toneless pinyin -> hanzi table, plus a small word list.

Everything the kernel prints goes through a UTF-8 decoder (vga_putc /
vga_draw_string), so characters are stored as 3-byte UTF-8, exactly like
WUBI.DAT did.

Layout (little endian):

    "PYN2"                    4
    u16 nsyll, nchar, nword   6
    syllable[nsyll]           12 each: char py[8] NUL padded, u16 start, u16 count
    char ch[nchar]            3 each: UTF-8, grouped by syllable
    word nword                20 each: char py[14] NUL padded, 6 bytes of UTF-8

Words are sorted by their joined pinyin so the kernel can binary search an
exact match; characters inside a syllable are frequency ordered, which puts
你 hao 是 on top of their groups instead of buried at position six.
"""
import argparse
import os
import struct
from pathlib import Path

from pypinyin import Style, lazy_pinyin

SYLL_REC = 12
WORD_REC = 20
HANZI_LO, HANZI_HI = 0xB0, 0xF7


def is_hanzi(ch: str) -> bool:
    return len(ch) == 1 and "\u4e00" <= ch <= "\u9fff"


def load_freq(dict_path: Path):
    """Return (char_freq, [(word, freq)]) from jieba's frequency dictionary."""
    char_freq = {}
    words = []
    with open(dict_path, encoding="utf-8") as fh:
        for line in fh:
            parts = line.split()
            if len(parts) < 2:
                continue
            word, raw = parts[0], parts[1]
            try:
                freq = int(raw)
            except ValueError:
                continue
            if len(word) == 1 and is_hanzi(word):
                if freq > char_freq.get(word, 0):
                    char_freq[word] = freq
            elif len(word) == 2 and all(is_hanzi(c) for c in word):
                words.append((word, freq))
    return char_freq, words


def collect_chars():
    out = []
    for hi in range(HANZI_LO, HANZI_HI + 1):
        for lo in range(0xA1, 0xFF):
            try:
                ch = bytes([hi, lo]).decode("gb2312")
            except UnicodeDecodeError:
                continue
            if not is_hanzi(ch):
                continue
            py = lazy_pinyin(ch, style=Style.NORMAL, errors="ignore")
            if not py:
                continue
            p = py[0]
            if not p.isascii() or not p.isalpha() or len(p) > 7:
                continue
            out.append((p, ch))
    return out


# Core everyday words.  jieba's frequency list is a news corpus and simply has no
# entry for several words people type constantly ("nihao", "xiexie"), so the
# table gets a hand-checked seed list that always wins over the corpus.
SUPPLEMENT = (
    "你好 谢谢 再见 请问 吃饭 喝水 睡觉 朋友 老师 学校 时间 今天 明天 昨天 "
    "现在 什么 怎么 可以 不是 没有 知道 中国 世界 电脑 手机 拼音 汉字 中文 "
    "英文 系统 窗口 键盘 鼠标 屏幕 程序 喜欢 高兴 生气 漂亮 厉害 加油 努力 "
    "学习 工作 休息 回家 爸爸 妈妈 哥哥 姐姐 弟弟 妹妹 孩子 东西 事情 问题 "
    "答案 开始 结束 重启 输入 输出 文件 目录 内存 网络 用户 名字 说话 打字"
).split()


def build_words(candidates, limit):
    seen = set()
    picked = []

    for word in SUPPLEMENT:
        if word in seen:
            continue
        py = "".join(lazy_pinyin(word, style=Style.NORMAL, errors="ignore"))
        if not py or not py.isascii() or not py.isalpha() or len(py) > 13:
            continue
        encoded = word.encode("utf-8")
        if len(encoded) != 6:
            continue
        seen.add(word)
        picked.append((py, encoded, 1 << 30))

    for word, freq in sorted(candidates, key=lambda w: -w[1]):
        if word in seen or freq < 20:
            continue
        py = "".join(lazy_pinyin(word, style=Style.NORMAL, errors="ignore"))
        if not py or not py.isascii() or not py.isalpha() or len(py) > 13:
            continue
        try:
            encoded = word.encode("utf-8")
        except UnicodeEncodeError:
            continue
        if len(encoded) != 6:
            continue
        seen.add(word)
        picked.append((py, encoded, freq))
        if len(picked) >= limit:
            break
    picked.sort(key=lambda item: item[0])
    return picked


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--dict", default=None, help="jieba dict.txt")
    ap.add_argument("--out", default="PINYIN.DAT")
    ap.add_argument("--words", type=int, default=3000)
    args = ap.parse_args()

    dict_path = args.dict
    if dict_path is None:
        import jieba

        dict_path = os.path.join(os.path.dirname(jieba.__file__), "dict.txt")
    char_freq, word_candidates = load_freq(Path(dict_path))

    rows = collect_chars()
    groups = {}
    for p, ch in rows:
        groups.setdefault(p, []).append(ch)

    syllables = sorted(groups)
    chars = []
    table = []
    for p in syllables:
        members = groups[p]
        # Frequency first, GB order (roughly stroke order) as the tiebreak.
        members.sort(key=lambda c: (-char_freq.get(c, 0), c.encode("gb2312")))
        table.append((p, len(chars), len(members)))
        chars.extend(members)

    words = build_words(word_candidates, args.words)

    blob = bytearray()
    blob += b"PYN2"
    blob += struct.pack("<HHH", len(table), len(chars), len(words))
    for p, start, n in table:
        raw = p.encode("ascii")[:7]
        blob += raw + b"\x00" * (8 - len(raw))
        blob += struct.pack("<HH", start, n)
    for ch in chars:
        blob += ch.encode("utf-8")
    for py, encoded, _freq in words:
        raw = py.encode("ascii")[:13]
        blob += raw + b"\x00" * (14 - len(raw))
        blob += encoded

    Path(args.out).write_bytes(blob)
    print("PINYIN.DAT: %d syllables, %d chars, %d words, %d bytes"
          % (len(table), len(chars), len(words), len(blob)))

    for probe in ("ni", "hao", "shi", "zhong"):
        head = "".join(groups[probe][:8]) if probe in groups else ""
        print("  %-6s %s" % (probe, head))
    for probe in ("nihao", "zhongguo", "women"):
        hit = [w for py, w, _ in words if py == probe]
        if hit:
            print("  %-9s %s" % (probe, hit[0].decode("utf-8")))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())