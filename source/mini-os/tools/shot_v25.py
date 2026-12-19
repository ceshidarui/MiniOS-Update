#!/usr/bin/env python3
"""Capture v2.5 screenshots (Chinese UI, WuBi bar, editor, type read-back)."""

import os
import shutil
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import qemu_bat_test as base
from PIL import Image

QEMU_SH = os.path.join(os.path.dirname(os.path.abspath(__file__)), "qemu.sh")

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(os.path.dirname(ROOT), "promo")
RAW = os.path.join(ROOT, "build", "mini-os.raw")
SERIAL = "/tmp/shot_v25.log"
PORT = 55680


def main():
    os.makedirs(OUT, exist_ok=True)
    local = "/tmp/s_v25.raw"
    shutil.copyfile(RAW, local)
    if os.path.exists(SERIAL):
        os.remove(SERIAL)
    q = subprocess.Popen([
        QEMU_SH, "qemu-system-i386", "-m", "64M",
        "-drive", "format=raw,file=%s,if=ide,index=0" % local,
        "-net", "none", "-serial", "file:%s" % SERIAL,
        "-monitor", "none", "-vnc", "127.0.0.1:9", "-no-reboot",
        "-qmp", "tcp:127.0.0.1:%d,server,nowait" % PORT,
    ], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    def shot(qmp, name):
        pgm = "/tmp/%s.pgm" % name
        qmp.cmd("screendump", {"filename": pgm})
        time.sleep(0.6)
        Image.open(pgm).convert("RGB").save(os.path.join(OUT, name + ".png"))
        print("shot", name)

    def combo(qmp, keys):
        qmp.cmd("send-key", {"keys": [{"type": "qcode", "data": k} for k in keys]})

    try:
        qmp = None
        for _ in range(60):
            try:
                qmp = base.Qmp("127.0.0.1", PORT)
                break
            except OSError:
                time.sleep(0.3)
        qmp.cmd("qmp_capabilities")
        base.wait_for(SERIAL, r"C:/>", timeout=90)
        time.sleep(0.8)

        qmp.type_text("lang zh\n"); time.sleep(1.2)
        qmp.type_text("ver\n"); time.sleep(0.8)
        qmp.type_text("help\n"); time.sleep(1.2)
        shot(qmp, "v25-help")

        qmp.type_text("wubi\n"); time.sleep(1.0)
        qmp.type_text("fghy"); time.sleep(0.9)
        shot(qmp, "v25-wubi-bar")
        qmp.type_text("2"); time.sleep(0.8)      # pick 寸
        qmp.type_text("\n"); time.sleep(0.8)
        combo(qmp, ["ctrl", "spc"]); time.sleep(0.8)   # IME off

        qmp.type_text("del CN.TXT\n"); time.sleep(0.8)
        qmp.type_text("edit CN.TXT\n"); time.sleep(1.5)
        combo(qmp, ["ctrl", "spc"]); time.sleep(0.8)   # IME on inside editor
        qmp.type_text("wwww "); time.sleep(0.7)        # 人
        qmp.type_text("gggg "); time.sleep(0.7)        # 王
        qmp.type_text("k ");    time.sleep(0.7)        # 中
        shot(qmp, "v25-editor-cn")
        combo(qmp, ["ctrl", "s"]); time.sleep(1.3)
        combo(qmp, ["ctrl", "q"]); time.sleep(1.5)
        combo(qmp, ["ctrl", "spc"]); time.sleep(0.8)
        qmp.type_text("type CN.TXT\n"); time.sleep(1.3)
        shot(qmp, "v25-type-cn")
        qmp.cmd("quit")
    finally:
        try:
            q.terminate()
        except Exception:
            pass
    print("shots done ->", OUT)


if __name__ == "__main__":
    main()
