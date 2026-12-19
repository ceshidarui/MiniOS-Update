#!/usr/bin/env python3
"""Headless test for `ren` (rename + extension swap) and `cc` (C interpreter).

Boots the built image in QEMU, drives the shell through QMP, and checks the
serial console log.
"""
import os
import shutil
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from test_update import QMP  # noqa: E402

QEMU_SH = os.path.join(os.path.dirname(os.path.abspath(__file__)), "qemu.sh")

ROOT = "/home/user/Doubao/chats/38459134247169026/mini-os"
SRC_RAW = os.path.join(ROOT, "build", "mini-os.raw")
RAW = "/tmp/minios-rc.raw"
SERIAL = "/tmp/rc-serial.log"
SOCK = "/tmp/minios-rc-qmp.sock"
PIDFILE = "/tmp/minios-rc.pid"
ERRLOG = "/tmp/minios-rc-stderr.log"
BOOT_WAIT = float(os.environ.get("BOOT_WAIT", "45"))


def log(*args):
    print("[rc-test]", *args, flush=True)


def read_serial():
    try:
        with open(SERIAL, "rb") as handle:
            return handle.read().decode(errors="replace")
    except FileNotFoundError:
        return ""


def wait_serial(text, since=0, timeout=60):
    end = time.time() + timeout
    while time.time() < end:
        if text in read_serial()[since:]:
            return True
        time.sleep(0.3)
    return False


def main():
    shutil.copyfile(SRC_RAW, RAW)
    for path in (SERIAL, SOCK, PIDFILE, ERRLOG):
        try:
            os.remove(path)
        except FileNotFoundError:
            pass

    errf = open(ERRLOG, "wb")
    cmd = [
        QEMU_SH, "qemu-system-i386", "-m", "64M", "-boot", "c", "-machine", "pc",
        "-drive", f"format=raw,file={RAW},if=ide,index=0",
        "-netdev", "user,id=n0",
        "-device", "rtl8139,netdev=n0",
        "-display", "none",
        "-serial", f"file:{SERIAL}",
        "-qmp", f"unix:{SOCK},server,nowait",
        "-pidfile", PIDFILE,
    ]
    proc = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=errf)
    qmp = None
    rc = 0
    try:
        for _ in range(80):
            if os.path.exists(SOCK):
                try:
                    qmp = QMP(SOCK)
                    break
                except Exception:
                    pass
            time.sleep(0.2)
        if qmp is None:
            log("FAIL: no QMP socket")
            return 2

        log(f"waiting up to {BOOT_WAIT + 60:.0f}s for the shell prompt ...")
        if not wait_serial("C:\\>", timeout=BOOT_WAIT + 60):
            log("WARN: prompt not seen, continuing")
        time.sleep(1.0)

        def run(command, expect=(), timeout=60, settle=1.2):
            start = len(read_serial())
            log("typing:", command)
            qmp.type_text(command)
            qmp.send_key("ret")
            ok = True
            for text in expect:
                hit = wait_serial(text, since=start, timeout=timeout)
                log(f"  expect {text!r} -> {hit}")
                ok = ok and hit
            time.sleep(settle)
            return ok

        checks = []

        checks.append(("rename file",
                       run("ren hello.txt hello2.txt",
                           ["Renamed hello.txt -> hello2.txt"])))
        checks.append(("rename extension only",
                       run("ren hello2.txt .bak",
                           ["Renamed hello2.txt -> hello2.bak"])))
        checks.append(("dir shows new name",
                       run("dir", ["HELLO2.BAK"])))
        checks.append(("rename back",
                       run("ren hello2.bak hello.txt",
                           ["Renamed hello2.bak -> hello.txt"])))
        checks.append(("rename missing file",
                       run("ren nope.txt x.txt", ["not found"])))
        checks.append(("rename onto existing file",
                       run("ren hello.txt readme.txt", ["already exists"])))

        checks.append(("cc HELLO.C",
                       run("cc hello.c", [
                           "Hello from the MiniOS C interpreter",
                           "g = 7, 2 + 3 * 4 = 14",
                           "sum 1..100 = 5050",
                           "fib(10) = 55",
                           "big sum",
                       ], timeout=90)))
        checks.append(("cc missing file",
                       run("cc nope.c", ["cannot read"])))

        checks.append(("REN.BAT script",
                       run("run ren.bat", ["REN DEMO DONE"], timeout=60)))

        qmp.cmd("screendump", {"filename": "/tmp/rc-final.png"}, timeout=20)
        serial = read_serial()
        checks.append(("B.BAK deleted at script end",
                       "B.BAK" not in serial.split("REN DEMO DONE")[-1]))

        for name, ok in checks:
            log(("PASS  " if ok else "FAIL  ") + name)
            if not ok:
                rc = 1

        with open("/tmp/rc-serial-copy.log", "w") as handle:
            handle.write(serial)
        return rc
    finally:
        if qmp is not None:
            try:
                qmp.cmd("quit", timeout=2)
            except Exception:
                pass
        try:
            proc.wait(timeout=5)
        except Exception:
            proc.kill()


if __name__ == "__main__":
    sys.exit(main())
