#!/usr/bin/env python3
"""Headless QEMU test for MiniOS v3.0: external app loader + cc #include.

Boots build/mini-os.raw, mirrors VGA to a serial file, drives the PS/2
keyboard through QMP, exercises `app HELLO.BIN`, `app INFO.BIN`, `cc USEH.C`
and captures PNG screenshots through QMP screendump.
"""

import os
import shutil
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from qemu_bat_test import Qmp, wait_for, QMP_HOST, QMP_PORT  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
RAW = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "build", "mini-os.raw")
SERIAL = "/tmp/app_serial.log"
SHOT_DIR = os.path.join(ROOT, "..", "promo")

QEMU_SH = os.path.join(HERE, "qemu.sh")


def shot(qmp, name):
    path = os.path.abspath(os.path.join(SHOT_DIR, name[:-4] + ".ppm"))
    qmp.cmd("screendump", {"filename": path})
    time.sleep(0.6)
    print("shot:", path)
    return path


def main():
    os.makedirs(SHOT_DIR, exist_ok=True)
    if os.path.exists(SERIAL):
        os.remove(SERIAL)
    local_raw = "/tmp/mini-os-app-test.raw"
    shutil.copyfile(RAW, local_raw)

    qemu = subprocess.Popen([
        QEMU_SH, "qemu-system-i386",
        "-m", "64M",
        "-drive", "format=raw,file=%s,if=ide,index=0" % local_raw,
        "-net", "none",
        "-serial", "file:%s" % SERIAL,
        "-monitor", "none",
        "-display", "vnc=127.0.0.1:9",
        "-qmp", "tcp:%s:%d,server,nowait" % (QMP_HOST, QMP_PORT + 1),
    ], stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)

    qmp = None
    try:
        deadline = time.time() + 25
        while qmp is None and time.time() < deadline:
            try:
                import socket
                s = socket.create_connection((QMP_HOST, QMP_PORT + 1), timeout=5)
                s.close()
                qmp = Qmp(QMP_HOST, QMP_PORT + 1)
            except OSError:
                time.sleep(0.3)
        if qmp is None:
            print("FAIL: no QMP")
            print(qemu.stderr.read().decode("utf-8", "replace")[-2000:])
            return 2
        qmp.cmd("qmp_capabilities")

        log = wait_for(SERIAL, r"C:/>", timeout=90)
        if "C:/>" not in log:
            print("FAIL: no shell prompt")
            print(log[-3000:])
            return 2
        time.sleep(0.6)
        shot(qmp, "v30-01-boot.png")

        qmp.type_text("dir\n")
        log = wait_for(SERIAL, r"HELLO\.BIN", timeout=15)
        time.sleep(0.5)
        ok_dir = "HELLO.BIN" in log and "INFO.BIN" in log
        print("dir lists app images:", ok_dir)
        shot(qmp, "v30-02-dir.png")

        qmp.type_text("app HELLO.BIN\n")
        log = wait_for(SERIAL, r"HELLO\.BIN: exit\(0\)", timeout=20)
        time.sleep(0.6)
        print("hello app ran:", "external app running" in log)
        shot(qmp, "v30-03-app-hello.png")

        qmp.type_text("type OUT.TXT\n")
        log = wait_for(SERIAL, r"via the FAT12 writer", timeout=15)
        time.sleep(0.4)
        wrote_ok = "via the FAT12 writer" in log
        print("app wrote OUT.TXT:", wrote_ok)
        shot(qmp, "v30-04-out-txt.png")

        qmp.type_text("app INFO.BIN\n")
        log = wait_for(SERIAL, r"INFO\.BIN: done", timeout=20)
        time.sleep(0.5)
        print("info app ran:", "INFO.BIN: done" in log)
        shot(qmp, "v30-05-app-info.png")

        qmp.type_text("cc USEH.C\n")
        log = wait_for(SERIAL, r"tripled=15", timeout=30)
        time.sleep(0.5)
        inc_ok = "including MYLIB.H worked" in log and "tripled=15" in log
        print("cc #include worked:", inc_ok)
        shot(qmp, "v30-06-cc-include.png")

        qmp.type_text("cc HELLO.C\n")
        log = wait_for(SERIAL, r"sum 1\.\.100 = 5050", timeout=30)
        time.sleep(0.4)
        print("plain cc still works:", "sum 1..100 = 5050" in log)

        qmp.type_text("app GFX.BIN\n")
        time.sleep(3.5)
        shot(qmp, "v30-07-app-gfx.png")
        log = wait_for(SERIAL, r"GFX\.BIN: VBE mode restored", timeout=25)
        print("gfx app ran:", "VBE mode restored" in log)
        time.sleep(0.6)
        shot(qmp, "v30-08-after-gfx.png")

        with open(SERIAL, "rb") as f:
            tail = f.read().decode("utf-8", "replace")
        print("--- serial tail ---")
        print(tail[-1500:])
        return 0
    finally:
        if qmp is not None:
            try:
                qmp.cmd("quit")
            except Exception:
                pass
            qmp.close()
        try:
            qemu.wait(timeout=5)
        except subprocess.TimeoutExpired:
            qemu.kill()


if __name__ == "__main__":
    sys.exit(main())
