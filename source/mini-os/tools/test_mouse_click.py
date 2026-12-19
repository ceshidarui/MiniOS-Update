#!/usr/bin/env python3
"""Focused QMP test: click ON a text line in the MiniOS editor and type.

The first mouse probe proved motion direction/sensitivity (8 counts/cell X,
16 counts/cell Y). This script moves the pointer onto real text rows and
verifies that a left click moves the hardware cursor to the clicked cell and
that typed characters are inserted there.

The raw image is copied to a local filesystem (/tmp) first because the
build directory lives on an hpvs_fs mount whose fcntl write lock QEMU
cannot acquire from this sandbox.

Env:
  RAW        source image (default build/mini-os.raw)
  BOOT_WAIT  guest boot wait seconds (default 45)
"""

import json
import os
import shutil
import socket
import subprocess
import sys
import time

QEMU_SH = os.path.join(os.path.dirname(os.path.abspath(__file__)), "qemu.sh")

ROOT = "/home/user/Doubao/chats/38459134247169026/mini-os"
SRC_RAW = os.environ.get("RAW", os.path.join(ROOT, "build", "mini-os.raw"))
LOCAL_RAW = "/tmp/minios-mouse-click.raw"
BOOT_WAIT = float(os.environ.get("BOOT_WAIT", "45"))
SHOT_DIR = "/tmp/mouse-click-shots"
SOCK = "/tmp/minios-click-qmp.sock"
PIDFILE = "/tmp/minios-click.pid"
STDERR_LOG = "/tmp/qemu-click-stderr.log"

os.makedirs(SHOT_DIR, exist_ok=True)


def log(*a):
    print("[click-test]", *a, flush=True)


class QMP:
    def __init__(self, path):
        self.s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.s.connect(path)
        self.s.settimeout(1.0)
        self.buf = b""
        self._read_line(5.0)
        self.cmd("qmp_capabilities")

    def _read_line(self, timeout=5.0):
        end = time.time() + timeout
        while b"\r\n" not in self.buf:
            if time.time() > end:
                raise TimeoutError("qmp read timeout")
            try:
                chunk = self.s.recv(65536)
            except socket.timeout:
                continue
            if not chunk:
                raise ConnectionError("qmp closed")
            self.buf += chunk
        line, self.buf = self.buf.split(b"\r\n", 1)
        return json.loads(line.decode(errors="replace"))

    def cmd(self, execute, args=None, timeout=5.0):
        msg = {"execute": execute}
        if args:
            msg["arguments"] = args
        try:
            self.s.sendall((json.dumps(msg) + "\r\n").encode())
        except OSError:
            return None
        end = time.time() + timeout
        while time.time() < end:
            try:
                obj = self._read_line(max(0.1, end - time.time()))
            except (ConnectionError, TimeoutError):
                return None
            if "event" in obj:
                continue
            return obj
        return None

    def send_key(self, qcode, hold=120):
        self.cmd("send-key",
                 {"keys": [{"type": "qcode", "data": qcode}],
                  "hold-time": hold}, timeout=2.0)

    def combo(self, modifier, key, hold=120):
        self.cmd("send-key",
                 {"keys": [{"type": "qcode", "data": modifier},
                           {"type": "qcode", "data": key}],
                  "hold-time": hold}, timeout=2.0)

    def type_text(self, text, gap=0.4):
        for ch in text:
            if ch == " ":
                self.send_key("spc")
            elif ch == ".":
                self.send_key("dot")
            elif ch == "\n":
                self.send_key("ret")
            elif ch.isalpha():
                if ch.isupper():
                    self.combo("shift", ch.lower())
                else:
                    self.send_key(ch)
            elif ch.isdigit():
                self.send_key(ch)
            else:
                log("unsupported:", repr(ch))
            time.sleep(gap)

    def mouse_rel(self, dx=0, dy=0):
        events = []
        if dx:
            events.append({"type": "rel", "data": {"axis": "x", "value": int(dx)}})
        if dy:
            events.append({"type": "rel", "data": {"axis": "y", "value": int(dy)}})
        if events:
            self.cmd("input-send-event", {"events": events}, timeout=3.0)

    def click(self):
        self.cmd("input-send-event",
                 {"events": [{"type": "btn",
                              "data": {"button": "left", "down": True}}]},
                 timeout=3.0)
        time.sleep(0.18)
        self.cmd("input-send-event",
                 {"events": [{"type": "btn",
                              "data": {"button": "left", "down": False}}]},
                 timeout=3.0)

    def shot(self, name):
        ppm = os.path.join(SHOT_DIR, name + ".ppm")
        png = os.path.join(SHOT_DIR, name + ".png")
        try:
            self.cmd("screendump", {"filename": ppm}, timeout=6.0)
            time.sleep(0.7)
            from PIL import Image
            Image.open(ppm).save(png)
            log("shot:", png)
        except Exception as e:
            log("screenshot failed:", name, e)

    def close(self):
        try:
            self.s.close()
        except OSError:
            pass


def main():
    if not os.path.exists(SRC_RAW):
        log("source raw not found:", SRC_RAW)
        return 2

    # Local copy to dodge the hpvs_fs fcntl lock issue.
    shutil.copyfile(SRC_RAW, LOCAL_RAW)
    for p in (SOCK, PIDFILE, STDERR_LOG):
        try:
            os.remove(p)
        except FileNotFoundError:
            pass

    errf = open(STDERR_LOG, "wb")
    proc = subprocess.Popen([
        QEMU_SH, "qemu-system-i386", "-m", "64M", "-boot", "c", "-machine", "pc",
        "-drive", f"format=raw,file={LOCAL_RAW},if=ide,index=0",
        "-display", "none",
        "-qmp", f"unix:{SOCK},server,nowait",
        "-pidfile", PIDFILE,
    ], stdout=subprocess.DEVNULL, stderr=errf)

    qmp = None
    try:
        for _ in range(50):
            if os.path.exists(SOCK):
                try:
                    qmp = QMP(SOCK)
                    break
                except Exception as e:
                    log("qmp retry:", e)
            time.sleep(0.2)
        if qmp is None:
            log("FAIL: no QMP")
            errf.close()
            try:
                log(open(STDERR_LOG, "rb").read().decode(errors="replace")[-1500:])
            except OSError:
                pass
            return 2

        log(f"waiting {BOOT_WAIT:.0f}s for shell ...")
        time.sleep(BOOT_WAIT)
        qmp.shot("00-shell")

        log("open editor: edit click.txt")
        qmp.type_text("edit click.txt")
        qmp.send_key("ret")
        time.sleep(3.0)

        # Three short, easy-to-read lines. Slow typing avoids TCG key loss.
        log("type three lines ...")
        qmp.type_text("LINE1")
        qmp.send_key("ret")
        time.sleep(0.8)
        qmp.type_text("ABCDEFGHIJKLMNOP")
        qmp.send_key("ret")
        time.sleep(0.8)
        qmp.type_text("LINE3")
        qmp.send_key("ret")
        time.sleep(1.2)
        qmp.shot("01-editor")

        # Pointer starts at (40,12). Move onto line 2 (screen row 2), col 10.
        # X: 40->10 = -30 cells * 8 = -240. Y: 12->2 = -10 cells * 16 = -160.
        log("move pointer to (col10,row2) ...")
        qmp.mouse_rel(-240, 0)
        time.sleep(0.9)
        qmp.shot("01b-move-x")
        qmp.mouse_rel(0, -160)
        time.sleep(0.9)
        qmp.shot("01c-move-y")

        log("click line 2 col 10 ...")
        qmp.click()
        time.sleep(1.2)
        qmp.shot("02-click-line2")

        log("type X at clicked position ...")
        qmp.type_text("X", gap=0.4)
        time.sleep(0.9)
        qmp.shot("03-insert-X")

        # Now at (10,2). Move to line 3 (screen row 3), col 3:
        # dx = 3-10 = -7 cells *8 = -56 ; dy = 3-2 = +1 cell *16 = +16.
        log("move pointer to (col3,row3) and click ...")
        qmp.mouse_rel(-56, 0)
        time.sleep(0.7)
        qmp.mouse_rel(0, 16)
        time.sleep(0.7)
        qmp.click()
        time.sleep(1.2)
        qmp.shot("04-click-line3")

        log("type Y at second clicked position ...")
        qmp.type_text("Y", gap=0.4)
        time.sleep(0.9)
        qmp.shot("05-insert-Y")

        log("quit editor (Ctrl+Q twice) ...")
        qmp.combo("ctrl", "q")
        time.sleep(0.8)
        qmp.combo("ctrl", "q")
        time.sleep(1.6)
        qmp.shot("06-shell")

        log("done. shots in", SHOT_DIR)
        return 0
    finally:
        if proc.poll() is None and qmp is not None:
            try:
                qmp.cmd("quit", timeout=2)
            except Exception:
                pass
            time.sleep(1)
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()
        if qmp is not None:
            qmp.close()
        errf.close()
        for p in (SOCK, PIDFILE, LOCAL_RAW):
            try:
                os.remove(p)
            except OSError:
                pass


if __name__ == "__main__":
    sys.exit(main())
