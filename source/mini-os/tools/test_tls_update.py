#!/usr/bin/env python3
"""Drive the kernel's TLS updater inside QEMU against a local s_server."""
import os
import shutil
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from test_update import QMP  # noqa: E402

QEMU_SH = os.path.join(os.path.dirname(os.path.abspath(__file__)), "qemu.sh")


def read_serial():
    try:
        with open(SERIAL, "r", errors="replace") as handle:
            return handle.read()
    except OSError:
        return ""


def wait_serial(text, since=0, timeout=60.0):
    deadline = time.time() + timeout
    while time.time() < deadline:
        if text in read_serial()[since:]:
            return True
        time.sleep(0.3)
    return False

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC_RAW = os.path.join(ROOT, "build", "mini-os.raw")
RAW = "/tmp/tls-raw.img"
SOCK = "/tmp/tls-qmp.sock"
SERIAL = "/tmp/tls-serial.log"
SHOTS = "/tmp/tls-shots"


def main():
    os.makedirs(SHOTS, exist_ok=True)
    for path in (SOCK, SERIAL):
        try:
            os.remove(path)
        except FileNotFoundError:
            pass
    shutil.copyfile(SRC_RAW, RAW)

    cmd = [
        QEMU_SH, "qemu-system-i386", "-m", "64M", "-boot", "c", "-machine", "pc",
        "-drive", f"format=raw,file={RAW},if=ide,index=0",
        "-netdev", "user,id=n0",
        "-device", "rtl8139,netdev=n0",
        "-display", "none", "-serial", f"file:{SERIAL}",
        "-qmp", f"unix:{SOCK},server,nowait",
    ]
    proc = subprocess.Popen(cmd, stdout=subprocess.DEVNULL,
                            stderr=subprocess.DEVNULL)
    qmp = None
    rc = 1
    try:
        for _ in range(80):
            if os.path.exists(SOCK):
                try:
                    qmp = QMP(SOCK)
                    break
                except Exception:
                    pass
            time.sleep(0.25)
        if qmp is None:
            print("FAIL: no QMP")
            return 2

        print("boot wait ...")
        time.sleep(6)
        ready = wait_serial("A:\\>", since=0, timeout=180)
        print("prompt ready:", ready)
        qmp.shot("00-boot")
        print(read_serial()[-600:])

        qmp.type_text("update https://10.0.2.2:8444/update.txt")
        qmp.send_key("ret")
        ok_found = wait_serial("newer build found", since=0, timeout=90)
        qmp.shot("01-found")
        print("found:", ok_found)
        log = read_serial()
        qmp.type_text("y")
        qmp.send_key("ret")
        ok_sha = wait_serial("sha256 ok", since=len(log), timeout=120)
        qmp.shot("02-sha")
        print("sha:", ok_sha)
        log = read_serial()
        qmp.type_text("n")
        qmp.send_key("ret")
        ok_done = wait_serial("next boot runs", since=len(log), timeout=60)
        qmp.shot("03-done")
        time.sleep(1)
        serial = read_serial()
        print("=" * 60)
        print(serial[-3000:])
        checks = {
            "TLS handshake": "tls: 握手完成" in serial,
            "HTTP 200 body parsed": "remote v1.9" in serial,
            "sha verified": "sha256 ok" in serial,
            "untouched note": "untouched" in serial,
        }
        for name, good in checks.items():
            print(("PASS  " if good else "FAIL  ") + name)
            if not good:
                rc = 1
        if not (ok_found and ok_sha and ok_done):
            rc = 1
        return rc
    finally:
        if qmp is not None:
            try:
                qmp.cmd("quit", timeout=2)
            except Exception:
                pass
        proc.wait(timeout=10)


if __name__ == "__main__":
    sys.exit(main())
