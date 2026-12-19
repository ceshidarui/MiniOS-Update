#!/usr/bin/env python3
"""Headless QEMU test for the Windows-style BAT interpreter.

Boots build/mini-os.raw with no network, mirrors VGA output to a serial file,
drives the PS/2 keyboard through QMP send-key, runs WINBAT.BAT / EOFTEST.BAT
and asserts on the captured serial log.  Standard library only.

Usage: python3 tools/qemu_bat_test.py [path-to-raw]
"""

import json
import os
import re
import shutil
import socket
import subprocess
import sys
import time

QEMU_SH = os.path.join(os.path.dirname(os.path.abspath(__file__)), "qemu.sh")

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
RAW = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "build", "mini-os.raw")
SERIAL = "/tmp/bat_serial.log"
QMP_PORT = 55555
QMP_HOST = "127.0.0.1"

# QEMU QKeyCode names.  Only the characters used by the test commands need
# mappings; everything else is reported as an error.
SIMPLE = {
    " ": "spc", ".": "dot", ",": "comma", "/": "slash", "-": "minus",
    "=": "equal", ";": "semicolon", "'": "apostrophe", "`": "grave_accent",
    "\\": "backslash", "[": "bracket_left", "]": "bracket_right",
    "\n": "ret",
}
SHIFTED = {
    "!": "1", "@": "2", "#": "3", "$": "4", "%": "5", "^": "6", "&": "7",
    "*": "8", "(": "9", ")": "0", "_": "minus", "+": "equal", ":": "semicolon",
    '"': "apostrophe", "?": "slash", "<": "comma", ">": "dot", "|": "backslash",
    "{": "bracket_left", "}": "bracket_right", "~": "grave_accent",
}


def key_events(ch):
    """Return the QMP keys list for one character."""
    if "a" <= ch <= "z":
        return [{"type": "qcode", "data": ch}]
    if "A" <= ch <= "Z":
        return [{"type": "qcode", "data": "shift"},
                {"type": "qcode", "data": ch.lower()}]
    if "0" <= ch <= "9":
        return [{"type": "qcode", "data": ch}]
    if ch in SIMPLE:
        return [{"type": "qcode", "data": SIMPLE[ch]}]
    if ch in SHIFTED:
        return [{"type": "qcode", "data": "shift"},
                {"type": "qcode", "data": SHIFTED[ch]}]
    raise ValueError("no key mapping for %r" % ch)


class Qmp:
    def __init__(self, host, port):
        self.sock = socket.create_connection((host, port), timeout=10)
        self.sock.settimeout(10)
        self.buf = b""
        self._read_line()  # greeting

    def _read_line(self):
        while b"\n" not in self.buf:
            chunk = self.sock.recv(4096)
            if not chunk:
                raise RuntimeError("QMP closed")
            self.buf += chunk
        line, self.buf = self.buf.split(b"\n", 1)
        return json.loads(line.decode("utf-8", "replace"))

    def cmd(self, execute, arguments=None):
        msg = {"execute": execute}
        if arguments:
            msg["arguments"] = arguments
        self.sock.sendall((json.dumps(msg) + "\r\n").encode())
        while True:
            resp = self._read_line()
            if "event" in resp:
                continue
            return resp

    def send_key(self, ch):
        self.cmd("send-key", {"keys": key_events(ch)})

    def type_text(self, text, delay=0.02):
        for ch in text:
            self.send_key(ch)
            time.sleep(delay)

    def close(self):
        try:
            self.sock.close()
        except OSError:
            pass


def wait_for(path, pattern, timeout, stable=0.0):
    """Wait until regex appears in file; optionally require it stable."""
    deadline = time.time() + timeout
    last_size = -1
    stable_since = None
    rx = re.compile(pattern)
    while time.time() < deadline:
        try:
            with open(path, "rb") as f:
                data = f.read().decode("utf-8", "replace")
        except OSError:
            data = ""
        if rx.search(data):
            if stable <= 0:
                return data
            size = len(data)
            if size == last_size:
                if stable_since is None:
                    stable_since = time.time()
                elif time.time() - stable_since >= stable:
                    return data
            else:
                stable_since = None
            last_size = size
        time.sleep(0.4)
    return data if 'data' in dir() else ""


def main():
    if not os.path.exists(RAW):
        print("RAW not found:", RAW)
        return 2
    if os.path.exists(SERIAL):
        os.remove(SERIAL)

    # The project tree may live on a network/overlay FS (e.g. hpvs_fs) where
    # QEMU's fcntl write lock is unsupported and falsely reports "image is
    # busy".  Copy the image to local /tmp first.
    local_raw = "/tmp/mini-os-bat-test.raw"
    shutil.copyfile(RAW, local_raw)

    qemu = subprocess.Popen([
        QEMU_SH, "qemu-system-i386",
        "-m", "64M",
        "-drive", "format=raw,file=%s,if=ide,index=0" % local_raw,
        "-net", "none",
        "-serial", "file:%s" % SERIAL,
        "-monitor", "none",
        "-display", "none",
        "-no-reboot",
        "-qmp", "tcp:%s:%d,server,nowait" % (QMP_HOST, QMP_PORT),
    ], stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)

    qmp = None
    try:
        # Wait for QMP to come up.
        deadline = time.time() + 20
        while qmp is None and time.time() < deadline:
            try:
                qmp = Qmp(QMP_HOST, QMP_PORT)
            except (OSError, ConnectionRefusedError):
                time.sleep(0.3)
        if qmp is None:
            print("FAIL: cannot connect to QMP")
            print(qemu.stderr.read().decode("utf-8", "replace")[-2000:])
            return 2
        qmp.cmd("qmp_capabilities")

        # Wait for the interactive prompt (boot update check may take time
        # even with no NIC; bound it generously).
        log = wait_for(SERIAL, r"C:/>", timeout=90)
        if "C:/>" not in log:
            print("FAIL: shell prompt never appeared")
            print("----- serial tail -----")
            print(log[-3000:])
            return 2
        time.sleep(0.5)

        # Run the comprehensive script with arguments.
        qmp.type_text("winbat.bat alpha beta gamma\n")
        log = wait_for(SERIAL, r"WINBAT END", timeout=40)
        time.sleep(1.0)

        # goto :eof test.
        qmp.type_text("eoftest.bat\n")
        log = wait_for(SERIAL, r"eoftest-before", timeout=15)
        time.sleep(1.0)

        # Interactive SET + expansion (exercises the shell_run path).
        qmp.type_text("set X=hello\n")
        time.sleep(0.4)
        qmp.type_text("echo %X%\n")
        time.sleep(0.8)
        qmp.type_text("echo %CD%\n")
        time.sleep(0.8)

        with open(SERIAL, "rb") as f:
            final = f.read().decode("utf-8", "replace")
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

    print("=" * 70)
    print("SERIAL LOG (filtered)")
    print("=" * 70)
    # Print only lines relevant to the test to keep output readable.
    for line in final.splitlines():
        if any(k in line for k in (
                "WINBAT", "[T", "OK", "FAIL", "item-", "txt-", "sub", "shift",
                "a0=", "a1=", "a2=", "a3=", "all=", "cd=", "name=", "num=",
                "tmp-", "random=", "eoftest", "hello", "C:", "C:/>",
                "SHOULD-NOT", "Unknown", "error", "Error", "goto", "if:",
                "for:", "set:")):
            print(line)
    print("=" * 70)

    checks = [
        ("T1 set/expand name", "name=MiniOS num=42"),
        ("T1 %CD% full path", "cd=C:/"),
        ("T1 unset empty", "tmp-after=[]"),
        ("T1 random present", re.compile(r"random=\d+")),
        # CMD keeps %0 exactly as typed on the command line (lowercase here).
        ("T2 %0 script name as typed", "a0=winbat.bat"),
        ("T2 %1", "a1=alpha"),
        ("T2 %2", "a2=beta"),
        ("T2 %3", "a3=gamma"),
        ("T2 %*", "all=alpha beta gamma"),
        ("T3 goto skip", "goto-skip-OK"),
        ("T3 conditional goto", "conditional-goto-OK"),
        ("T4 if exist file", "exist-file-OK"),
        ("T4 if exist dir", "exist-dir-OK"),
        ("T4 if not exist", "not-exist-OK"),
        ("T4 if defined", "defined-OK"),
        ("T4 if not defined", "not-defined-OK"),
        ("T4 string eq", "string-eq-OK"),
        ("T4 string neq", "string-neq-OK"),
        ("T4 nested if", "nested-if-OK"),
        ("T5 for list a", "item-a"),
        ("T5 for list b", "item-b"),
        ("T5 for list c", "item-c"),
        ("T6 wildcard README", "txt-README.TXT"),
        ("T6 wildcard HELLO", "txt-HELLO.TXT"),
        ("T7 call sub arg0", "sub0=WINSUB.BAT"),
        ("T7 call sub arg1", "sub1=sub1"),
        ("T7 call sub %*", "suball=sub1 sub2"),
        ("T7 shift1", "shift1: sub1=sub2 sub2="),
        ("T7 shift2", "shift2: sub1="),
        ("T7 sub end", "--- SUB end ---"),
        ("T7 back from sub", "back-from-sub"),
        ("T8 second call", "after-second-call"),
        ("T9 for /l up", "num-3"),
        ("T9 for /l down", "down-1"),
        ("T9 for /l down3", "down-3"),
        ("T10 for /d wildcard", "dir-DIR"),
        ("T10 for /d literal", "dir-literal-DIR"),
        ("T11 errorlevel value", "el-after-sub=7"),
        ("T11 if errorlevel ge", "el-ge7-OK"),
        ("T11 if not errorlevel", "el-lt8-OK"),
        ("EOF goto:eof before", "eoftest-before"),
        ("interactive set/expand", "hello"),
    ]
    forbidden = [
        "THIS-LINE-SHOULD-NOT-APPEAR",
        "conditional-goto-FAIL",
        "sub-after-exit-SHOULD-NOT-PRINT",
        "eoftest-after-SHOULD-NOT-PRINT",
        "after-eof-SHOULD-NOT-PRINT",
    ]

    failures = 0
    for label, needle in checks:
        if isinstance(needle, str):
            ok = needle in final
        else:
            ok = bool(needle.search(final))
        print(("PASS" if ok else "FAIL"), "-", label)
        if not ok:
            failures += 1
    for bad in forbidden:
        ok = bad not in final
        print(("PASS" if ok else "FAIL"), "- no:", bad)
        if not ok:
            failures += 1

    print("=" * 70)
    if failures == 0:
        print("ALL BAT TESTS PASSED")
        return 0
    print("%d CHECK(S) FAILED" % failures)
    return 1


if __name__ == "__main__":
    sys.exit(main())
