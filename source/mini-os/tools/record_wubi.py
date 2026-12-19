#!/usr/bin/env python3
"""Record a WuBi typing demo video + clean Chinese screenshots.

Single QMP connection, uniform 10 fps screendump loop driven by a timeline
of key events.  Segments:
  1. clean Chinese help screenshot (cls + lang zh + help)
  2. shell wubi: fghy->2(寸), wq+spc(你), aaaa+spc(工), k+spc(中)
  3. editor CN.TXT: 人(wwww) 王(gggg) 中(k), Ctrl+S, Ctrl+Q, type readback
"""

import glob
import os
import shutil
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import qemu_bat_test as base
from PIL import Image, ImageDraw, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PROMO = os.path.join(os.path.dirname(ROOT), "promo")
FRAMES = "/tmp/wubi_frames2"
SERIAL = "/tmp/wubi_rec2.log"
PORT = 55721
VNC = "127.0.0.1:9"
FPS = 10

FONT = "/usr/share/fonts/opentype/noto/NotoSansCJK-Bold.ttc"


def key(qmp, code):
    qmp.cmd("send-key", {"keys": [{"type": "qcode", "data": code}]})


def combo(qmp, codes):
    qmp.cmd("send-key", {"keys": [{"type": "qcode", "data": c} for c in codes]})


def type_text(qmp, text, gap=0.06):
    for ch in text:
        qmp.cmd("send-key", {"keys": base.key_events(ch)})
        time.sleep(gap)


def make_card(path, title, sub, w=1280, h=800, bg=(12, 16, 28)):
    im = Image.new("RGB", (w, h), bg)
    d = ImageDraw.Draw(im)
    f1 = ImageFont.truetype(FONT, 64)
    f2 = ImageFont.truetype(FONT, 34)
    d.text((w // 2, h // 2 - 70), title, font=f1, fill=(235, 240, 255), anchor="mm")
    d.text((w // 2, h // 2 + 30), sub, font=f2, fill=(140, 170, 220), anchor="mm")
    im.save(path)


def main():
    os.makedirs(PROMO, exist_ok=True)
    if os.path.exists(FRAMES):
        shutil.rmtree(FRAMES)
    os.makedirs(FRAMES)
    if os.path.exists(SERIAL):
        os.remove(SERIAL)
    local = "/tmp/wubi_rec2.raw"
    shutil.copyfile(os.path.join(ROOT, "build", "mini-os.raw"), local)

    q = subprocess.Popen([
        os.path.join(ROOT, "tools", "qemu.sh"), "qemu-system-i386",
        "-m", "64M",
        "-drive", "format=raw,file=%s,if=ide,index=0" % local,
        "-net", "none", "-serial", "file:%s" % SERIAL,
        "-monitor", "none", "-vnc", VNC, "-no-reboot",
        "-qmp", "tcp:127.0.0.1:%d,server,nowait" % PORT,
    ], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    qmp = None
    try:
        for _ in range(80):
            try:
                qmp = base.Qmp("127.0.0.1", PORT)
                break
            except OSError:
                time.sleep(0.3)
        if qmp is None:
            print("FAIL: no QMP")
            return 2
        qmp.cmd("qmp_capabilities")
        base.wait_for(SERIAL, r"C:/>", timeout=90)
        time.sleep(1.0)

        def shot(name):
            pgm = "/tmp/%s.ppm" % name
            qmp.cmd("screendump", {"filename": pgm})
            out = os.path.join(PROMO, name + ".png")
            Image.open(pgm).convert("RGB").save(out)
            print("shot:", out)

        # ---- clean Chinese help ----
        type_text(qmp, "cls\n", 0.05)
        time.sleep(0.8)
        type_text(qmp, "lang zh\n", 0.05)
        time.sleep(1.2)
        type_text(qmp, "help\n", 0.05)
        time.sleep(1.6)
        shot("v25-zh-help-clean")

        # ---- start recording timeline ----
        type_text(qmp, "cls\n", 0.05)
        time.sleep(0.8)
        type_text(qmp, "wubi\n", 0.05)
        time.sleep(1.2)

        # timeline: (t, action)
        ev = []
        def at(t, fn):
            ev.append((t, fn))
        def seq(t0, codes, gap=0.32):
            for i, c in enumerate(codes):
                at(t0 + i * gap, lambda c=c: key(qmp, c))
        def text(t0, s, gap=0.06):
            for i, ch in enumerate(s):
                evs = base.key_events(ch)
                at(t0 + i * gap, lambda evs=evs: qmp.cmd("send-key", {"keys": evs}))

        # shell wubi
        seq(0.6, list("fghy"), 0.34)
        at(2.9, lambda: shot("v25-wubi-fghy"))
        at(3.5, lambda: key(qmp, "2"))          # 选 寸
        seq(4.5, list("wq"), 0.32)
        at(6.4, lambda: key(qmp, "spc"))        # 你
        seq(7.4, list("aaaa"), 0.30)
        at(9.9, lambda: key(qmp, "spc"))        # 工
        seq(10.9, list("k"), 0.3)
        at(12.4, lambda: shot("v25-wubi-k"))
        at(12.9, lambda: key(qmp, "spc"))       # 中
        at(14.2, lambda: shot("v25-wubi-shell-final"))

        # Shell demo leaves 寸你工中 on the input line: press Enter to run
        # it (harmless unknown-command) and clear the line first.
        at(14.6, lambda: key(qmp, "ret"))
        at(15.6, lambda: combo(qmp, ["ctrl", "spc"]))   # wubi off in shell
        text(16.2, "edit CN.TXT\n")
        at(18.6, lambda: combo(qmp, ["ctrl", "spc"]))     # wubi on in editor
        at(19.4, lambda: shot("v25-editor-empty"))
        seq(19.8, list("wwww"), 0.30)
        at(21.2, lambda: key(qmp, "spc"))       # 人
        seq(22.2, list("gggg"), 0.30)
        at(23.6, lambda: key(qmp, "spc"))       # 王
        seq(24.6, list("k"), 0.3)
        at(25.2, lambda: key(qmp, "spc"))       # 中
        at(26.1, lambda: shot("v25-wubi-editor"))
        at(26.8, lambda: combo(qmp, ["ctrl", "s"]))
        at(28.0, lambda: combo(qmp, ["ctrl", "q"]))
        at(28.9, lambda: combo(qmp, ["ctrl", "spc"]))   # wubi off in shell
        text(29.5, "type CN.TXT\n")
        at(32.2, lambda: shot("v25-wubi-readback"))
        END = 34.5

        ev.sort(key=lambda x: x[0])
        idx = 0
        t0 = time.time()
        fi = 0
        next_tick = t0
        while True:
            now = time.time() - t0
            while idx < len(ev) and ev[idx][0] <= now:
                ev[idx][1]()
                idx += 1
            if now >= END:
                break
            pgm = os.path.join(FRAMES, "f_%05d.ppm" % fi)
            qmp.cmd("screendump", {"filename": pgm})
            fi += 1
            next_tick += 1.0 / FPS
            sleep_for = next_tick - time.time()
            if sleep_for > 0:
                time.sleep(sleep_for)
        # final frame
        qmp.cmd("screendump", {"filename": os.path.join(FRAMES, "f_%05d.ppm" % fi)})
        fi += 1
        print("frames:", fi)
        try:
            qmp.cmd("quit")
        except Exception:
            pass
    finally:
        try:
            q.terminate()
        except Exception:
            pass

    # ---- title / end cards ----
    make_card("/tmp/card_title.png", "MiniOS v2.5",
              "五笔 86 输入法 · 中文点阵对齐演示")
    make_card("/tmp/card_end.png", "Ctrl+Space 开关五笔",
              "空格提交首选 · 数字键选候选 · Esc 清码")

    # ---- encode ----
    out = os.path.join(PROMO, "MiniOS-五笔打字演示-v2.5.mp4")
    cmd = [
        "ffmpeg", "-y",
        "-loop", "1", "-framerate", str(FPS), "-t", "2.6", "-i", "/tmp/card_title.png",
        "-framerate", str(FPS), "-i", os.path.join(FRAMES, "f_%05d.ppm"),
        "-loop", "1", "-framerate", str(FPS), "-t", "2.6", "-i", "/tmp/card_end.png",
        "-filter_complex",
        "[0:v]scale=1280:800:flags=neighbor,setsar=1,fade=t=in:st=0:d=0.4,fade=t=out:st=2.2:d=0.4[a];"
        "[1:v]scale=1280:800:flags=neighbor,setsar=1,format=yuv420p[b];"
        "[2:v]scale=1280:800:flags=neighbor,setsar=1,fade=t=in:st=0:d=0.4,fade=t=out:st=2.2:d=0.4[c];"
        "[a][b][c]concat=n=3:v=1:a=0[out]",
        "-map", "[out]", "-r", str(FPS), "-c:v", "libx264", "-crf", "20",
        "-preset", "medium", "-pix_fmt", "yuv420p", out,
    ]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        print(r.stderr[-2000:])
        return 1
    print("VIDEO:", out, os.path.getsize(out))
    return 0


if __name__ == "__main__":
    sys.exit(main())
