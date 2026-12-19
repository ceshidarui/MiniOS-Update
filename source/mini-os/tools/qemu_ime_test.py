#!/usr/bin/env python3
"""Headless QEMU test for the WuBi IME (v2.5).

Flow: enable IME -> shell commits -> disable -> editor commits -> save ->
read back with type -> verify file bytes.
"""

import os
import shutil
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import qemu_bat_test as base

QEMU_SH = os.path.join(os.path.dirname(os.path.abspath(__file__)), "qemu.sh")

RAW = sys.argv[1] if len(sys.argv) > 1 else "build/mini-os.raw"
SERIAL = "/tmp/ime_serial.log"
PORT = 55613

NI = "你".encode("utf-8")
GONG = "工".encode("utf-8")
ZHONG = "中".encode("utf-8")


def combo(qmp, keys):
    qmp.cmd("send-key", {"keys": [{"type": "qcode", "data": k} for k in keys]})


def main():
    if os.path.exists(SERIAL):
        os.remove(SERIAL)
    local = "/tmp/mini-os-ime-test.raw"
    shutil.copyfile(RAW, local)

    qemu = subprocess.Popen([
        QEMU_SH, "qemu-system-i386", "-m", "64M",
        "-drive", "format=raw,file=%s,if=ide,index=0" % local,
        "-net", "none",
        "-serial", "file:%s" % SERIAL,
        "-monitor", "none",
        "-display", "none",
        "-no-reboot",
        "-qmp", "tcp:127.0.0.1:%d,server,nowait" % PORT,
    ], stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)

    qmp = None
    fails = []

    def log():
        with open(SERIAL, "rb") as f:
            return f.read()

    try:
        deadline = time.time() + 20
        while qmp is None and time.time() < deadline:
            try:
                qmp = base.Qmp("127.0.0.1", PORT)
            except OSError:
                time.sleep(0.3)
        if qmp is None:
            print("FAIL: no QMP")
            return 2
        qmp.cmd("qmp_capabilities")
        base.wait_for(SERIAL, r"C:/>", timeout=90)
        time.sleep(0.5)

        # switch UI to Chinese so the messages come out in Chinese
        qmp.type_text("lang zh\n")
        time.sleep(1.0)

        # --- shell level: IME off -> enable with command
        qmp.type_text("wubi on\n")
        time.sleep(1.0)
        if "五笔输入法：已开启".encode() not in log():
            fails.append("wubi on message missing")

        # wq + space -> 你
        qmp.type_text("wq ")
        time.sleep(0.6)
        qmp.type_text("\n")
        time.sleep(0.6)
        # aaaa + space -> 工
        qmp.type_text("aaaa ")
        time.sleep(0.6)
        qmp.type_text("\n")
        time.sleep(0.6)
        # k + space -> 中 (一级简码)
        qmp.type_text("k ")
        time.sleep(0.6)
        qmp.type_text("\n")
        time.sleep(0.6)
        # fghy + 2 (second candidate) -> 寸
        qmp.type_text("fghy ")
        time.sleep(0.6)
        qmp.type_text("\n")
        time.sleep(0.6)
        qmp.type_text("fghy2")
        time.sleep(0.6)
        qmp.type_text("\n")
        time.sleep(0.6)
        # wq + 1 (numeric pick) -> 你
        qmp.type_text("wq1")
        time.sleep(0.6)
        qmp.type_text("\n")
        time.sleep(0.6)
        # backspace inside code: wq -> backspace -> w -> nothing committed
        qmp.type_text("wq")
        time.sleep(0.4)
        combo(qmp, ["backspace"])
        time.sleep(0.4)
        combo(qmp, ["esc"])   # Esc clears code
        time.sleep(0.4)
        qmp.type_text("\n")
        time.sleep(0.6)

        # disable IME for real commands (Ctrl+Space, since letters would
        # be eaten as codes while the IME is on)
        combo(qmp, ["ctrl", "spc"])
        time.sleep(0.8)

        # --- editor level: Ctrl+Space on, commit inside editor, save, read back
        qmp.type_text("del T2.TXT\n")
        time.sleep(0.8)
        qmp.type_text("edit T2.TXT\n")
        time.sleep(1.5)
        combo(qmp, ["ctrl", "spc"])      # IME on inside editor
        time.sleep(0.6)
        qmp.type_text("wq ")
        time.sleep(0.8)
        combo(qmp, ["ctrl", "s"])
        time.sleep(1.2)
        combo(qmp, ["ctrl", "q"])
        time.sleep(1.4)
        combo(qmp, ["ctrl", "spc"])   # IME still on after editor -> turn off
        time.sleep(0.8)
        mark = len(log())
        qmp.type_text("type T2.TXT\n")
        time.sleep(1.2)
        data = log()[mark:]
        if NI not in data:
            fails.append("editor save/type read-back lost 你")

        # Ctrl+Space toggle persisted off after quit -> plain command works
        qmp.type_text("ver\n")
        time.sleep(0.8)
        if b"v2.5" not in log():
            fails.append("shell unusable after editor IME")

    finally:
        try:
            if qmp is not None:
                qmp.cmd("quit")
        except Exception:
            pass
        try:
            qemu.wait(timeout=5)
        except subprocess.TimeoutExpired:
            qemu.kill()
        if qmp is not None:
            qmp.close()

    data = log()
    print("=" * 60)
    counts = {k: data.count(v) for k, v in
              (("你", NI), ("工", GONG), ("中", ZHONG))}
    print("commit counts:", counts)
    if fails:
        print("FAILURES:")
        for f in fails:
            print(" -", f)
        print("---- serial tail ----")
        print(data[-2500:].decode("utf-8", "replace"))
        return 1
    print("ALL IME TESTS PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
