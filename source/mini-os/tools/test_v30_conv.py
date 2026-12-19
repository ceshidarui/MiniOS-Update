#!/usr/bin/env python3
"""Headless test for MiniOS v3.0 apps: SOUND.BIN + CONV.BIN.

Also records the PC speaker output to a WAV so "it really makes sound" is
verifiable instead of claimed.
"""
import os
import shutil
import socket
import subprocess
import sys
import time
import wave

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from qemu_bat_test import Qmp, wait_for, QMP_HOST, QMP_PORT  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
RAW = os.path.join(ROOT, "build", "mini-os.raw")
SHOT = os.path.join(ROOT, "shots")
SERIAL = "/tmp/conv_serial.log"
REC = "/tmp/pcspk_rec.wav"
QEMU_SH = os.path.join(HERE, "qemu.sh")


def ppm_to_png(src, dst):
    import zlib
    import struct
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


def shot(qmp, name):
    os.makedirs(SHOT, exist_ok=True)
    path = os.path.join(SHOT, name)
    r = qmp.cmd("screendump", {"filename": path, "format": "png"})
    if isinstance(r, dict) and "error" in r:
        ppm = os.path.join(SHOT, name[:-4] + ".ppm")
        r = qmp.cmd("screendump", {"filename": ppm})
        if isinstance(r, dict) and "error" in r:
            print("shot FAILED:", r)
            return ppm
        time.sleep(0.9)
        if ppm_to_png(ppm, path):
            os.remove(ppm)
    time.sleep(0.9)
    return path


def analyse_rec(path):
    """Return (frames, nonzero_ratio, peak) of the captured speaker audio."""
    if not os.path.exists(path) or os.path.getsize(path) < 100:
        return (0, 0.0, 0)
    with wave.open(path, "rb") as w:
        n = w.getnframes()
        sw = w.getsampwidth()
        raw = w.readframes(n)
    if sw != 2:
        return (n, 0.0, 0)
    peak = 0
    nz = 0
    total = len(raw) // 2
    for i in range(total):
        v = int.from_bytes(raw[i * 2:i * 2 + 2], "little", signed=True)
        if v:
            nz += 1
        if abs(v) > peak:
            peak = abs(v)
    return (n, (nz / total) if total else 0.0, peak)


def main():
    for f in (SERIAL, REC):
        if os.path.exists(f):
            os.remove(f)
    local = "/tmp/mini-os-conv.raw"
    shutil.copyfile(RAW, local)
    port = QMP_PORT + 3
    qemu = subprocess.Popen([
        QEMU_SH, "qemu-system-i386", "-m", "64M",
        "-drive", "format=raw,file=%s,if=ide,index=0" % local,
        "-net", "none",
        "-serial", "file:%s" % SERIAL,
        "-monitor", "none",
        "-display", "vnc=127.0.0.1:11",
        "-audiodev", "wav,id=snd,path=%s" % REC,
        "-machine", "pcspk-audiodev=snd",
        "-qmp", "tcp:%s:%d,server,nowait" % (QMP_HOST, port),
    ], stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)

    qmp = None
    res = {}
    try:
        dl = time.time() + 25
        while qmp is None and time.time() < dl:
            try:
                socket.create_connection((QMP_HOST, port), timeout=5).close()
                qmp = Qmp(QMP_HOST, port)
            except OSError:
                time.sleep(0.3)
        if qmp is None:
            print("FAIL: no QMP")
            print(qemu.stderr.read().decode("utf-8", "replace")[-1500:])
            return 2
        qmp.cmd("qmp_capabilities")

        log = wait_for(SERIAL, r"C:/>", timeout=90)
        if "C:/>" not in log:
            print("FAIL: no prompt")
            print(log[-2000:])
            return 2
        time.sleep(0.8)
        shot(qmp, "app-01-boot.png")

        qmp.type_text("dir\n")
        log = wait_for(SERIAL, r"TEST\.WAV", timeout=15)
        res["files on disk"] = all(x in log for x in
                                   ("CONV.BIN", "SOUND.BIN", "STAR.TON",
                                    "TEST.PNG", "TEST.WAV"))
        shot(qmp, "app-02-dir.png")

        qmp.type_text("app CONV.BIN\n")
        log = wait_for(SERIAL, r"Audio: PCM WAV", timeout=12)
        res["usage shown"] = "PCM WAV" in log
        shot(qmp, "app-03-usage.png")

        qmp.type_text("app CONV.BIN AUD TEST.WAV OUT.TON\n")
        log = wait_for(SERIAL, r"wrote \d+ bytes", timeout=45)
        res["wav to tone"] = "wrote" in log
        shot(qmp, "app-04-conv-audio.png")

        qmp.type_text("type OUT.TON\n")
        time.sleep(2.0)
        log = wait_for(SERIAL, r"ms", timeout=12)
        res["tone has notes"] = "ms" in log
        shot(qmp, "app-05-tone-text.png")

        qmp.type_text("app CONV.BIN IMG TEST.PNG OUT.BMP\n")
        log = wait_for(SERIAL, r"conv: OK -> OUT\.BMP", timeout=45)
        res["png to bmp"] = "conv: OK" in log
        shot(qmp, "app-06-conv-image.png")

        qmp.type_text("app CONV.BIN INFO OUT.BMP\n")
        time.sleep(1.8)
        log = wait_for(SERIAL, r"BMP image", timeout=12)
        res["info on bmp"] = "BMP image" in log
        shot(qmp, "app-08-info-bmp.png")

        # ---- sound ----
        qmp.type_text("app SOUND.BIN STAR.TON\n")
        time.sleep(3.0)
        shot(qmp, "app-09-sound-star.png")
        log = wait_for(SERIAL, r"Done: \d+ events", timeout=120)
        res["plays score file"] = "Done:" in log
        shot(qmp, "app-10-sound-done.png")

        qmp.type_text("app SOUND.BIN\n")
        time.sleep(2.5)
        shot(qmp, "app-11-sound-demo.png")
        log = wait_for(SERIAL, r"built-in demo", timeout=20)
        res["builtin demo runs"] = "built-in demo" in log
        time.sleep(6.0)

        # last: graphics mode, screenshot, then quit (keyboard is unreliable
        # right after the mode switch, so nothing else is typed here)
        qmp.type_text("img OUT.BMP\n")
        time.sleep(4.0)
        shot(qmp, "app-07-img-bmp.png")
        time.sleep(0.5)
        qmp.type_text("\n")          # any key returns to text mode
        log = wait_for(SERIAL, r"text mode restored", timeout=20)
        res["bmp displays"] = "text mode restored" in log

        with open(SERIAL, "rb") as f:
            tail = f.read().decode("utf-8", "replace")
        print("=== RESULTS ===")
        for k, v in res.items():
            print(("PASS " if v else "FAIL ") + k)
        print("=== SERIAL TAIL ===")
        print(tail[-2200:])
        return res
    finally:
        if qmp is not None:
            try:
                qmp.cmd("quit")
            except Exception:
                pass
        time.sleep(0.6)
        qemu.terminate()
        try:
            qemu.wait(timeout=5)
        except Exception:
            qemu.kill()


def report(res):
    frames, ratio, peak = analyse_rec(REC)
    res["speaker audio captured"] = (frames > 1000 and ratio > 0.02
                                     and peak > 100)
    print("recording: frames=%d nonzero=%.3f peak=%d" % (frames, ratio, peak))
    print("=== RESULTS ===")
    bad = 0
    for k, v in res.items():
        print(("PASS " if v else "FAIL ") + k)
        if not v:
            bad += 1
    return 1 if bad else 0


if __name__ == "__main__":
    r = main()
    sys.exit(report(r) if isinstance(r, dict) else r)