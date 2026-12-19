#!/usr/bin/env python3
"""Headless QEMU test for MiniOS v2.2 BAT additions.

Covers set /a, delayed expansion, %~ modifiers, pipes with the built-in
filters, for /f, && / || chains, if ... else, multi-line ( ) blocks and
if errorlevel after a failing command.

The script below is injected into the C: partition of build/mini-os.raw,
so the shipped image stays clean.

Usage: python3 tools/qemu_bat22_test.py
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

import make_fat12  # noqa: E402
import qemu_bat_test as base  # noqa: E402

QEMU_SH = os.path.join(os.path.dirname(os.path.abspath(__file__)), "qemu.sh")

RAW = os.path.join(ROOT, "build", "mini-os.raw")
C_START_LBA = 2048
SECTOR = 512
WORK_RAW = "/tmp/mini-os-v22.raw"
SERIAL = "/tmp/bat22_serial.log"


SCRIPT = """@echo off
echo [P1] set /a
set /a A=3*4+1
echo seta-A=%A%
set /a B=A/2, C=-5+10
echo seta-B=%B% C=%C%
echo [P2] delayed expansion
setlocal EnableDelayedExpansion
set N=1
set N=!N!0
echo del-N=%N%
endlocal
echo [P3] path modifiers
echo mod-dp0=%~dp0
echo mod-nx0=%~nx0
echo mod-f0=%~f0
echo [P4] pipes and filters
echo alpha>P.DAT
echo beta>>P.DAT
echo gamma>>P.DAT
type P.DAT | find beta
dir | find V22
sort P.DAT | find gamma
echo [P5] for /f
for /f "delims=, tokens=1,2" %%a in ("1,one") do echo forf-%%a-%%b
for /f "tokens=2" %%b in ('echo hi there') do echo forfcmd-%%b
for /f "usebackq" %%x in ("P.DAT") do echo ubq-%%x
echo [P6] chains
type P.DAT && echo chain-ok
type NOSUCH.TXT && echo chain-BAD || echo chain-fallback
echo [P7] if else
set V=7
if "%V%"=="7" (echo ifelse-then) else (echo ifelse-else)
echo [P8] multi-line blocks
for %%i in (1 2 3) do (
  echo block-%%i
)
if 1==1 (
  echo multiblock-1
  echo multiblock-2
)
echo [P9] errorlevel after failure
type NOSUCH.TXT
if errorlevel 1 echo el-ge1-OK
echo ==== V22 END ====
"""

EXPECT = [
    ("set /a multiply", "seta-A=13"),
    ("set /a comma", "seta-B=6 C=5"),
    ("delayed expansion", "del-N=10"),
    ("%~dp0", "mod-dp0=C:\\"),
    ("%~nx0", "mod-nx0=v22.bat"),
    ("%~f0", "mod-f0=C:\\v22.bat"),
    ("pipe + find", "beta"),
    ("dir | find", "V22.BAT"),
    ("sort | find", "gamma"),
    ("for /f delims", "forf-1-one"),
    ("for /f command", "forfcmd-there"),
    ("for /f usebackq file", "ubq-alpha"),
    ("success chain", "chain-ok"),
    ("failure chain", "chain-fallback"),
    ("if else", "ifelse-then"),
    ("block loop", "block-3"),
    ("block line one", "multiblock-1"),
    ("block line two", "multiblock-2"),
    ("errorlevel after type", "el-ge1-OK"),
    ("interactive pipe", "pipetest"),
    ("interactive chain", "prompt-chain-ok"),
]

FORBIDDEN = [
    "chain-BAD",
    "ifelse-else",
    "block-4",
    "multiblock-1 echo",
]


def build_image():
    part = "/tmp/v22-c.img"
    make_fat12.build_drive(
        "C", __import__("pathlib").Path(part), "en",
        extra=[("V22.BAT", SCRIPT.replace("\n", "\r\n").encode("ascii"))],
    )
    data = bytearray(open(RAW, "rb").read())
    blob = open(part, "rb").read()
    off = C_START_LBA * SECTOR
    data[off:off + len(blob)] = blob
    open(WORK_RAW, "wb").write(data)


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


def main():
    global QMP_PORT
    if not os.path.exists(RAW):
        print("RAW not found:", RAW)
        return 2
    build_image()
    if os.path.exists(SERIAL):
        os.remove(SERIAL)
    QMP_PORT = free_port()

    local = "/tmp/mini-os-bat22-test.raw"
    shutil.copyfile(WORK_RAW, local)

    qemu = subprocess.Popen([
        QEMU_SH, "qemu-system-i386",
        "-m", "64M",
        "-drive", "format=raw,file=%s,if=ide,index=0" % local,
        "-net", "none",
        "-serial", "file:%s" % SERIAL,
        "-monitor", "none",
        "-display", "none",
        "-no-reboot",
        "-qmp", "tcp:127.0.0.1:%d,server,nowait" % QMP_PORT,
    ], stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)

    qmp = None
    try:
        deadline = time.time() + 20
        while qmp is None and time.time() < deadline:
            try:
                qmp = base.Qmp("127.0.0.1", QMP_PORT)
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
        qmp.type_text("v22.bat\n")
        base.wait_for(SERIAL, r"V22 END", timeout=60)
        time.sleep(1.5)
        # The prompt itself goes through the same engine now.
        qmp.type_text("echo pipetest | find pipetest\n")
        time.sleep(1.0)
        qmp.type_text("type P.DAT && echo prompt-chain-ok\n")
        time.sleep(1.0)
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

    print("=" * 70)
    if failed:
        print("%d CHECK(S) FAILED" % failed)
        print("----- serial tail -----")
        print(final[-4000:])
        return 1
    print("ALL V2.2 BAT TESTS PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
