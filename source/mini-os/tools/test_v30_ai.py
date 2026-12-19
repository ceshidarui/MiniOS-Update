#!/usr/bin/env python3
"""Verify the `ai` (Doubao web chat) command in QEMU.

Checks, in one boot:
  1. usage text
  2. offline replay of a canned SSE answer (parser + CJK glyphs)
  3. sessionid storage round-trip through AI.CFG
  4. a live POST to www.doubao.com reaching the API (a bogus sessionid must
     come back as a business error, which proves TLS + JSON + routing work)

Screenshots land next to the raw image as ai-*.png.
"""
import os
import re
import shutil
import socket
import subprocess
import sys
import time

sys.path.insert(0, "tools")
from qemu_bat_test import Qmp, wait_for, QMP_HOST, QMP_PORT

SERIAL = "/tmp/v30ai.log"
RAW = "/tmp/v30ai.raw"
SHOTS = "shots"
QMP_OFFSET = 9

SPECIAL = {
    " ": "spc", ".": "dot", ":": "shift-semicolon", "/": "slash",
    "-": "minus", "_": "shift-minus", "=": "equal", ",": "comma",
    ";": "semicolon", "'": "apostrophe", "\\": "backslash",
}


def ppm_to_png(src, dst):
    import struct
    import zlib

    data = open(src, "rb").read()
    if data[:2] != b"P6":
        return False
    i = 2
    vals = []
    while len(vals) < 3:
        while i < len(data) and data[i:i + 1].isspace():
            i += 1
        if data[i:i + 1] == b"#":
            while data[i:i + 1] != b"\n":
                i += 1
            continue
        n = 0
        while data[i:i + 1].isdigit():
            n = n * 10 + int(data[i:i + 1])
            i += 1
        vals.append(n)
    i += 1
    w, h, _ = vals
    pix = data[i:i + w * h * 3]
    raw = b"".join(b"\x00" + pix[y * w * 3:(y + 1) * w * 3] for y in range(h))

    def chunk(t, d):
        return (struct.pack(">I", len(d)) + t + d +
                struct.pack(">I", zlib.crc32(t + d) & 0xffffffff))

    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(raw, 6))
    png += chunk(b"IEND", b"")
    open(dst, "wb").write(png)
    return True


def type_line(qmp, text):
    for ch in text:
        if ch in SPECIAL:
            qmp.cmd("send-key", {"keys": [{"type": "qcode", "data": SPECIAL[ch]}],
                                 "hold-time": 40})
        elif ch.isupper():
            qmp.cmd("send-key", {"keys": [{"type": "qcode",
                                           "data": "shift-" + ch.lower()}],
                                 "hold-time": 40})
        else:
            qmp.cmd("send-key", {"keys": [{"type": "qcode", "data": ch}],
                                 "hold-time": 40})
        time.sleep(0.04)
    qmp.cmd("send-key", {"keys": [{"type": "qcode", "data": "ret"}],
                         "hold-time": 40})


def shot(qmp, name):
    ppm = "/tmp/%s.ppm" % name
    png = os.path.join(SHOTS, "%s.png" % name)
    qmp.cmd("screendump", {"filename": ppm})
    time.sleep(0.7)
    if os.path.exists(ppm) and ppm_to_png(ppm, png):
        os.remove(ppm)
        return png
    return None


def main():
    results = []

    def check(name, ok, detail=""):
        results.append((name, ok, detail))
        print(("PASS  " if ok else "FAIL  ") + name + ("  " + detail if detail else ""))

    if os.path.exists(SERIAL):
        os.remove(SERIAL)
    shutil.copyfile("build/mini-os.raw", RAW)
    os.makedirs(SHOTS, exist_ok=True)

    port = QMP_PORT + QMP_OFFSET
    qemu = subprocess.Popen(
        ["tools/qemu.sh", "qemu-system-i386", "-m", "64M",
         "-drive", "format=raw,file=%s,if=ide,index=0" % RAW,
         "-netdev", "user,id=n0", "-device", "rtl8139,netdev=n0,romfile=",
         "-serial", "file:%s" % SERIAL, "-monitor", "none",
         "-display", "vnc=127.0.0.1:19",
         "-qmp", "tcp:%s:%d,server,nowait" % (QMP_HOST, port)],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    qmp = None
    try:
        deadline = time.time() + 30
        while qmp is None and time.time() < deadline:
            try:
                socket.create_connection((QMP_HOST, port), timeout=5).close()
                qmp = Qmp(QMP_HOST, port)
            except OSError:
                time.sleep(0.3)
        if qmp is None:
            print("FAIL  QEMU/QMP did not come up")
            return 1
        qmp.cmd("qmp_capabilities")
        wait_for(SERIAL, r"C:/>", timeout=120)
        time.sleep(0.6)

        # Chinese UI so the glyph pages are programmed.
        type_line(qmp, "lang zh")
        time.sleep(1.5)

        type_line(qmp, "ai")
        time.sleep(1.2)
        shot(qmp, "ai-01-usage")
        text = open(SERIAL, encoding="utf-8", errors="replace").read()
        check("usage text lists ai key", "ai key <sessionid>" in text)

        type_line(qmp, "ai selftest")
        time.sleep(2.0)
        shot(qmp, "ai-02-selftest")
        text = open(SERIAL, encoding="utf-8", errors="replace").read()
        check("offline SSE replay produced text",
              ("parser and CJK display OK" in text or
               "\u89e3\u6790\u5668\u548c\u4e2d\u6587\u663e\u793a\u6b63\u5e38" in text))
        check("Chinese reply rendered from \\u escapes",
              "\u4f60\u597d" in text or "\u8c46\u5305" in text)

        type_line(qmp, "ai key 0123456789abcdef0123456789abcdef")
        time.sleep(1.5)
        type_line(qmp, "ai status")
        time.sleep(1.5)
        type_line(qmp, "dir")
        time.sleep(1.5)
        text = open(SERIAL, encoding="utf-8", errors="replace").read()
        check("sessionid stored",
              "sessionid saved to AI.CFG" in text or
              "sessionid \u5df2\u4fdd\u5b58\u5230 AI.CFG" in text)
        check("status reports stored",
              "a sessionid is stored" in text or "\u5df2\u4fdd\u5b58 sessionid" in text)
        check("AI.CFG visible on disk", re.search(r"AI\.CFG", text) is not None)

        type_line(qmp, "dhcp")
        time.sleep(7)
        type_line(qmp, "ai hello")
        deadline = time.time() + 60
        text = ""
        while time.time() < deadline:
            time.sleep(1.5)
            text = open(SERIAL, encoding="utf-8", errors="replace").read()
            if ("login invalid" in text or "HTTP status" in text or
                    "TLS failed" in text or "----- Doubao -----" in text or
                    "\u767b\u5f55\u5931\u6548" in text or
                    "\u8fde\u63a5\u5931\u8d25" in text):
                break
        time.sleep(1.0)
        shot(qmp, "ai-03-live")
        check("TLS handshake to www.doubao.com",
              "connecting to www.doubao.com" in text or
              "\u6b63\u5728\u8fde\u63a5 www.doubao.com" in text)
        check("API answered with a business error for the bogus cookie",
              "login invalid" in text or "710012001" in text or
              "\u767b\u5f55\u5931\u6548" in text)
    finally:
        try:
            qmp.cmd("quit")
        except Exception:
            pass
        time.sleep(0.4)
        qemu.terminate()
        try:
            qemu.wait(timeout=5)
        except Exception:
            qemu.kill()

    failed = [r for r in results if not r[1]]
    print("\n%d checks, %d failed" % (len(results), len(failed)))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
