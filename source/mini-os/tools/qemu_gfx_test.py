#!/usr/bin/env python3
"""Headless test for the MiniOS v2.4 VBE image viewer.

Injects a 320x200 24-bit BMP into C:, boots with a VGA card that has VBE,
shows it, grabs the framebuffer twice (image mode, then text mode after a
keypress) and checks the pixels.

Usage: python3 tools/qemu_gfx_test.py
"""

import os
import shutil
import socket
import struct
import subprocess
import sys
import time
from pathlib import Path

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)

import make_fat12  # noqa: E402
import qemu_bat_test as base  # noqa: E402

QEMU_SH = os.path.join(os.path.dirname(os.path.abspath(__file__)), "qemu.sh")

RAW = os.path.join(ROOT, "build", "mini-os.raw")
SERIAL = "/tmp/gfx_serial.log"
LOCAL_RAW = "/tmp/mini-os-gfx-test.raw"
SHOT_IMG = "/tmp/gfx_image.ppm"
SHOT_TXT = "/tmp/gfx_text.ppm"
SHOT_BOOT = "/tmp/gfx_boot.ppm"
C_START_LBA = 2048


def make_bmp(path, w=320, h=200):
    row = (w * 3 + 3) & ~3
    body = bytearray()
    for y in range(h):
        line = bytearray()
        for x in range(w):
            quad = ((x < w // 2) << 1) | (y >= h // 2)
            b, g, r = {
                0: (255, 0, 0),
                1: (0, 255, 0),
                2: (0, 0, 255),
                3: (255, 255, 255),
            }[quad]
            line += bytes((b, g, r))
        line += b"\x00" * (row - len(line))
        body += line
    header = b"BM" + struct.pack("<IHHI", 54 + len(body), 0, 0, 54)
    info = struct.pack("<IiiHHIIiiII", 40, w, h, 1, 24, 0, len(body),
                       2835, 2835, 0, 0)
    Path(path).write_bytes(header + info + bytes(body))


def build_image():
    make_bmp("/tmp/GFXTEST.BMP")
    part = "/tmp/gfx-c.img"
    make_fat12.build_drive(
        "C", Path(part), "en",
        extra=[("TEST.BMP", Path("/tmp/GFXTEST.BMP").read_bytes())],
    )
    data = bytearray(Path(RAW).read_bytes())
    blob = Path(part).read_bytes()
    off = C_START_LBA * 512
    data[off:off + len(blob)] = blob
    Path(LOCAL_RAW).write_bytes(bytes(data))


def read_ppm(path):
    data = Path(path).read_bytes()
    parts = []
    i = 0
    while len(parts) < 4:
        while data[i:i + 1].isspace():
            i += 1
        if data[i:i + 1] == b"#":
            while data[i:i + 1] != b"\n":
                i += 1
            continue
        start = i
        while not data[i:i + 1].isspace():
            i += 1
        parts.append(data[start:i])
    i += 1
    magic, w, h, maxv = parts[0], int(parts[1]), int(parts[2]), int(parts[3])
    assert magic == b"P6", magic
    return w, h, data[i:i + w * h * 3]


def pixel(buf, w, x, y):
    o = (y * w + x) * 3
    return buf[o], buf[o + 1], buf[o + 2]


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


def main():
    if not os.path.exists(RAW):
        print("RAW not found:", RAW)
        return 2
    build_image()
    for p in (SERIAL, SHOT_IMG, SHOT_TXT, SHOT_BOOT):
        if os.path.exists(p):
            os.remove(p)
    port = free_port()

    qemu = subprocess.Popen([
        QEMU_SH, "qemu-system-i386",
        "-m", "64M",
        "-drive", "format=raw,file=%s,if=ide,index=0" % LOCAL_RAW,
        "-vga", "std",
        "-net", "none",
        "-serial", "file:%s" % SERIAL,
        "-monitor", "none",
        "-display", "none",
        "-no-reboot",
        "-qmp", "tcp:127.0.0.1:%d,server,nowait" % port,
    ], stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)

    qmp = None
    try:
        deadline = time.time() + 20
        while qmp is None and time.time() < deadline:
            try:
                qmp = base.Qmp("127.0.0.1", port)
            except (OSError, ConnectionRefusedError):
                time.sleep(0.3)
        if qmp is None:
            print("FAIL: cannot connect to QMP")
            return 2
        qmp.cmd("qmp_capabilities")

        log = base.wait_for(SERIAL, r"C:/>", timeout=90)
        if "C:/>" not in log:
            print("FAIL: no shell prompt")
            print(log[-3000:])
            return 2
        time.sleep(0.5)
        qmp.cmd("screendump", {"filename": SHOT_BOOT})

        qmp.type_text("img TEST.BMP\n")
        time.sleep(12)
        qmp.cmd("screendump", {"filename": SHOT_IMG})
        time.sleep(1)

        qmp.type_text("x")
        time.sleep(3)
        qmp.cmd("screendump", {"filename": SHOT_TXT})
        time.sleep(1)

        qmp.cmd("quit")
    finally:
        if qmp is not None:
            try:
                qmp.close()
            except OSError:
                pass
        qemu.terminate()
        try:
            qemu.wait(timeout=5)
        except subprocess.TimeoutExpired:
            qemu.kill()

    failed = 0
    if not os.path.exists(SHOT_IMG):
        print("FAIL: no framebuffer dump (mode switch probably crashed)")
        print(open(SERIAL, errors="replace").read()[-3000:])
        return 1

    w, h, buf = read_ppm(SHOT_IMG)
    print("framebuffer %dx%d" % (w, h))
    if w < 640 or h < 480:
        print("FAIL: graphics mode not switched (text mode dump)")
        failed += 1

    # The BMP generator paints quad bits as (x<half)<<1 | (y>=half) with rows
    # stored bottom-up, so after scaling the screen shows:
    #   top-left white, top-right green, bottom-left red, bottom-right blue.
    checks = [
        ("top-left white", (w // 4, h // 4),
         lambda r, g, b: r > 200 and g > 200 and b > 200),
        ("top-right green", (w * 3 // 4, h // 4),
         lambda r, g, b: g > 200 and r < 60 and b < 60),
        ("bottom-left red", (w // 4, h * 3 // 4),
         lambda r, g, b: r > 200 and g < 60 and b < 60),
        ("bottom-right blue", (w * 3 // 4, h * 3 // 4),
         lambda r, g, b: b > 200 and r < 60 and g < 60),
    ]
    for label, (x, y), test in checks:
        r, g, b = pixel(buf, w, x, y)
        print("%-20s rgb=(%3d,%3d,%3d)" % (label, r, g, b))
        if not test(r, g, b):
            print("FAIL -", label)
            failed += 1
        else:
            print("PASS -", label)

    if os.path.exists(SHOT_TXT):
        tw, th, _ = read_ppm(SHOT_TXT)
        print("after key: %dx%d" % (tw, th))
        if tw == 720 and th == 400:
            print("PASS - text mode restored")
        else:
            print("FAIL - text mode not restored (%dx%d)" % (tw, th))
            failed += 1

    serial_log = open(SERIAL, errors="replace").read()
    if "img: shown on" in serial_log:
        print("PASS - shell reported the display")
    else:
        print("FAIL - no confirmation from the shell")
        failed += 1

    print("=" * 60)
    if failed:
        print("%d CHECK(S) FAILED" % failed)
        print(serial_log[-2000:])
        return 1
    print("ALL GFX CHECKS PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
