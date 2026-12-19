#!/usr/bin/env python3
"""Headless QMP test for MiniOS PS/2 mouse support inside the editor.

Launches build/mini-os.raw with no display, opens the DOS editor, types a
few lines, then injects PS/2 mouse motion / left-click through QMP
input-send-event and captures VGA screenshots (PPM -> PNG) at every stage.

The editor status bar shows the pointer cell as M:CC,RR so the screenshots
give an exact readout of where the software pointer is.

Env:
  RAW        image path (default build/mini-os.raw)
  BOOT_WAIT  seconds to wait for the guest shell (default 40, TCG is slow)
  SHOT_DIR   screenshot directory (default /tmp/mouse-shots)
"""

import json
import os
import socket
import subprocess
import sys
import time

QEMU_SH = os.path.join(os.path.dirname(os.path.abspath(__file__)), "qemu.sh")

ROOT = "/home/user/Doubao/chats/38459134247169026/mini-os"
RAW = os.environ.get("RAW", os.path.join(ROOT, "build", "mini-os.raw"))
BOOT_WAIT = float(os.environ.get("BOOT_WAIT", "40"))
SHOT_DIR = os.environ.get("SHOT_DIR", "/tmp/mouse-shots")
SOCK = "/tmp/minios-mouse-qmp.sock"
PIDFILE = "/tmp/minios-mouse.pid"
STDERR_LOG = "/tmp/qemu-mouse-stderr.log"

os.makedirs(SHOT_DIR, exist_ok=True)


def log(*a):
    print("[mouse-test]", *a, flush=True)


class QMP:
    def __init__(self, path):
        self.s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.s.connect(path)
        self.s.settimeout(1.0)
        self.buf = b""
        self.events = []
        self.closed = False
        self._read_line(5.0)  # greeting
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
                self.closed = True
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
            self.closed = True
            return None
        end = time.time() + timeout
        while time.time() < end:
            try:
                obj = self._read_line(max(0.1, end - time.time()))
            except (ConnectionError, TimeoutError):
                return None
            if "event" in obj:
                self.events.append(obj)
                continue
            return obj
        return None

    def drain(self, duration):
        end = time.time() + duration
        while time.time() < end:
            try:
                obj = self._read_line(0.3)
                if "event" in obj:
                    self.events.append(obj)
            except socket.timeout:
                pass
            except (ConnectionError, TimeoutError):
                return

    def send_key(self, qcode, hold=120):
        self.cmd("send-key",
                 {"keys": [{"type": "qcode", "data": qcode}],
                  "hold-time": hold}, timeout=2.0)

    def combo(self, modifier, key, hold=120):
        self.cmd("send-key",
                 {"keys": [{"type": "qcode", "data": modifier},
                           {"type": "qcode", "data": key}],
                  "hold-time": hold}, timeout=2.0)

    def type_text(self, text, gap=0.22):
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
                log("unsupported char:", repr(ch))
            time.sleep(gap)

    def mouse_rel(self, dx=0, dy=0):
        events = []
        if dx:
            events.append({"type": "rel", "data": {"axis": "x", "value": int(dx)}})
        if dy:
            events.append({"type": "rel", "data": {"axis": "y", "value": int(dy)}})
        if events:
            self.cmd("input-send-event", {"events": events}, timeout=3.0)

    def mouse_click(self, button="left", down=True):
        self.cmd("input-send-event",
                 {"events": [{"type": "btn",
                              "data": {"button": button, "down": down}}]},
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
            return png
        except Exception as e:
            log("screenshot failed:", name, e)
            return None

    def close(self):
        try:
            self.s.close()
        except OSError:
            pass


def main():
    if not os.path.exists(RAW):
        log("RAW not found:", RAW)
        return 2
    for p in (SOCK, PIDFILE, STDERR_LOG):
        try:
            os.remove(p)
        except FileNotFoundError:
            pass

    errf = open(STDERR_LOG, "wb")
    cmd = [
        QEMU_SH, "qemu-system-i386", "-m", "64M", "-boot", "c", "-machine", "pc",
        "-drive", f"format=raw,file={RAW},if=ide,index=0",
        "-display", "none",
        "-qmp", f"unix:{SOCK},server,nowait",
        "-pidfile", PIDFILE,
    ]
    log("launching QEMU ...")
    proc = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=errf)
    qmp = None
    try:
        for _ in range(50):
            if os.path.exists(SOCK):
                try:
                    qmp = QMP(SOCK)
                    break
                except Exception as e:
                    log("qmp connect retry:", e)
            time.sleep(0.2)
        if qmp is None:
            log("FAIL: cannot connect QMP")
            errf.close()
            try:
                log(open(STDERR_LOG, "rb").read().decode(errors="replace")[-2000:])
            except OSError:
                pass
            return 2

        log(f"waiting {BOOT_WAIT:.0f}s for guest shell (TCG) ...")
        time.sleep(BOOT_WAIT)
        qmp.shot("00-shell")

        # Open the editor with a new file.
        log("typing: edit mouse.txt <Enter>")
        qmp.type_text("edit mouse.txt")
        qmp.send_key("ret")
        time.sleep(3.0)

        # Put three lines of text in the document.
        log("typing three document lines ...")
        qmp.type_text("Hello MiniOS")
        qmp.send_key("ret")
        time.sleep(0.4)
        qmp.type_text("Mouse click test")
        qmp.send_key("ret")
        time.sleep(0.4)
        qmp.type_text("Third line here")
        qmp.send_key("ret")
        time.sleep(1.0)
        qmp.shot("01-editor-initial")

        # Motion probe: each step is a large, direction-specific move.
        log("motion probe A: rel +64 x (right)")
        qmp.mouse_rel(64, 0)
        time.sleep(1.2)
        qmp.shot("02-move-right")

        log("motion probe B: rel +32 y (down)")
        qmp.mouse_rel(0, 32)
        time.sleep(1.2)
        qmp.shot("03-move-down")

        log("motion probe C: rel -128 x (left)")
        qmp.mouse_rel(-128, 0)
        time.sleep(1.2)
        qmp.shot("04-move-left")

        log("motion probe D: rel -64 y (up)")
        qmp.mouse_rel(0, -64)
        time.sleep(1.2)
        qmp.shot("05-move-up")

        # Click wherever the pointer currently is, then type a marker.
        log("left click at current pointer, then type Z")
        qmp.mouse_click("left", True)
        time.sleep(0.15)
        qmp.mouse_click("left", False)
        time.sleep(1.0)
        qmp.shot("06-after-click")
        qmp.type_text("Z", gap=0.3)
        time.sleep(0.8)
        qmp.shot("07-after-type")

        # Quit the editor (unsaved file -> arm once, then confirm).
        log("quitting editor with Ctrl+Q twice")
        qmp.combo("ctrl", "q")
        time.sleep(0.7)
        qmp.combo("ctrl", "q")
        time.sleep(1.5)
        qmp.shot("08-back-to-shell")

        log("QMP events:", [e.get("event") for e in qmp.events])
        log("done. screenshots in", SHOT_DIR)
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
        for p in (SOCK, PIDFILE):
            try:
                os.remove(p)
            except OSError:
                pass


if __name__ == "__main__":
    sys.exit(main())
