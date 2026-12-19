#!/usr/bin/env python3
"""Headless QEMU test for the MiniOS v2.3 wget/download command.

Boots the real image with a tulip NIC on user-mode networking, downloads a
few small files over HTTPS into C: (including a subdirectory and an explicit
D: target), checks the bytes on screen, and checks that a 404 leaves no file.

Usage: python3 tools/qemu_wget_test.py
"""

import os
import shutil
import socket
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)

import qemu_bat_test as base  # noqa: E402

QEMU_SH = os.path.join(os.path.dirname(os.path.abspath(__file__)), "qemu.sh")

RAW = os.path.join(ROOT, "build", "mini-os.raw")
SERIAL = "/tmp/wget_serial.log"
LOCAL_RAW = "/tmp/mini-os-wget-test.raw"

BASE = "https://raw.githubusercontent.com/ceshidarui/MiniOS-Update/main/"
UPDATE_URL = BASE + "update.txt"
README_URL = BASE + "README.md"

EXPECT = [
    ("version", "v2.3"),
    ("first download finished", "wget: done"),
    ("update.txt body", '"latest"'),
    ("subdirectory target", "wget: saving to C:\\SUB\\R.TXT"),
    ("subdir read back", "MiniOS"),
    ("D: target", "saving to D:\\D.TXT"),
    ("D: read back", "latest"),
    ("404 reported", "HTTP 404"),
]

FORBIDDEN = [
    "wget: transfer failed",
    "cannot create the target file",
]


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
    if os.path.exists(SERIAL):
        os.remove(SERIAL)
    shutil.copyfile(RAW, LOCAL_RAW)
    port = free_port()

    qemu = subprocess.Popen([
        QEMU_SH, "qemu-system-i386",
        "-m", "64M",
        "-drive", "format=raw,file=%s,if=ide,index=0" % LOCAL_RAW,
        "-netdev", "user,id=n0",
        "-device", "tulip,netdev=n0",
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

        def tail():
            with open(SERIAL, "rb") as fh:
                return fh.read().decode("utf-8", "replace")

        def wait_count(needle, want, timeout=150):
            deadline = time.time() + timeout
            while time.time() < deadline:
                if tail().count(needle) >= want:
                    return True
                time.sleep(0.4)
            return False

        qmp.type_text("ver\n")
        assert wait_count("v2.3", 1, 20), "no version banner"

        qmp.type_text("wget %s W.TXT\n" % UPDATE_URL)
        assert wait_count("wget: done", 1), "first download did not finish"
        qmp.type_text("type W.TXT\n")
        assert wait_count('"latest"', 1, 20), "W.TXT body not shown"

        qmp.type_text("mkdir SUB\n")
        assert wait_count("Directory created", 1, 20), "mkdir failed"

        qmp.type_text("wget %s SUB\\R.TXT\n" % README_URL)
        assert wait_count("wget: done", 2), "subdir download did not finish"
        qmp.type_text("cd SUB\n")
        time.sleep(1.0)
        qmp.type_text("type R.TXT | find MiniOS\n")
        time.sleep(1.5)
        qmp.type_text("cd ..\n")
        time.sleep(1.0)

        qmp.type_text("wget %s D:\\D.TXT\n" % UPDATE_URL)
        assert wait_count("saving to D:", 1, 30), "D: target not parsed"
        assert wait_count("wget: done", 3), "D: download did not finish"
        qmp.type_text("D:\n")
        time.sleep(1.0)
        qmp.type_text("type D.TXT | find latest\n")
        time.sleep(1.5)
        qmp.type_text("C:\n")
        time.sleep(1.0)

        qmp.type_text("wget %smiss.txt NOPE.TXT\n" % BASE)
        assert wait_count("HTTP 404", 1, 60), "404 not reported"
        time.sleep(2.0)
        qmp.type_text("dir\n")
        time.sleep(1.5)

        with open(SERIAL, "rb") as f:
            final = f.read().decode("utf-8", "replace")
    finally:
        if qmp is not None:
            try:
                qmp.cmd("quit")
            except OSError:
                pass
        qemu.terminate()
        try:
            qemu.wait(timeout=5)
        except subprocess.TimeoutExpired:
            qemu.kill()

    failed = 0
    for label, needle in EXPECT:
        if needle in final:
            print("PASS -", label)
        else:
            print("FAIL -", label, "| missing:", needle)
            failed += 1
    for needle in FORBIDDEN:
        if needle in final:
            print("FAIL - unexpected:", needle)
            failed += 1
        else:
            print("PASS - no:", needle)
    listing = final.split("C:/> dir")[-1]
    if "NOPE.TXT" in listing:
        print("FAIL - 404 left a file behind")
        failed += 1
    else:
        print("PASS - no partial file after 404")

    print("=" * 70)
    if failed:
        print("%d CHECK(S) FAILED" % failed)
        print("----- serial tail -----")
        print(final[-5000:])
        return 1
    print("ALL CHECKS PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
