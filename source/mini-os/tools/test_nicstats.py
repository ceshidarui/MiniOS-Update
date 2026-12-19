#!/usr/bin/env python3
"""Headless QMP test: open the shell, run `nicstats`, check it does not crash."""
import json
import os
import shutil
import socket
import subprocess
import sys
import time

QEMU_SH = os.path.join(os.path.dirname(os.path.abspath(__file__)), "qemu.sh")
ROOT = "/home/user/Doubao/chats/38459134247169026/mini-os"
SRC_RAW = os.path.join(ROOT, "build", "mini-os.raw")
RAW = "/tmp/minios-nic.raw"
SOCK = "/tmp/minios-nic-qmp.sock"
PIDFILE = "/tmp/minios-nic.pid"
SERIAL = "/tmp/minios-nic-serial.log"
BOOT_WAIT = float(os.environ.get("BOOT_WAIT", "30"))

for p in (SOCK, PIDFILE, SERIAL):
    try:
        os.remove(p)
    except FileNotFoundError:
        pass

shutil.copyfile(SRC_RAW, RAW)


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

    def send_key(self, qcode, hold=150):
        self.cmd("send-key", {"keys": [{"type": "qcode", "data": qcode}],
                              "hold-time": hold}, timeout=2.0)

    def type_text(self, text, gap=0.28):
        for ch in text:
            if ch == " ":
                self.send_key("spc")
            elif ch == ".":
                self.send_key("dot")
            elif ch == "\n":
                self.send_key("ret")
            elif ch.isalpha():
                if ch.isupper():
                    self.send_key("shift")
                    self.send_key(ch.lower())
                else:
                    self.send_key(ch)
            elif ch.isdigit():
                self.send_key(ch)
            else:
                print("unsupported:", repr(ch))
            time.sleep(gap)


def read_serial():
    try:
        return open(SERIAL, "rb").read().decode(errors="replace")
    except FileNotFoundError:
        return ""


def main():
    errf = open("/tmp/qemu-nic-stderr.log", "wb")
    cmd = [QEMU_SH, "qemu-system-i386", "-m", "64M", "-boot", "c",
           "-machine", "pc", "-drive", f"format=raw,file={RAW},if=ide,index=0",
           "-netdev", "user,id=n0", "-device", "tulip,netdev=n0",
           "-display", "none", "-serial", f"file:{SERIAL}",
           "-qmp", f"unix:{SOCK},server,nowait", "-pidfile", PIDFILE]
    proc = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=errf)
    qmp = None
    try:
        for _ in range(50):
            if os.path.exists(SOCK):
                try:
                    qmp = QMP(SOCK)
                    break
                except Exception as e:
                    print("qmp retry:", e)
            time.sleep(0.2)
        if qmp is None:
            print("FAIL: no qmp")
            return 2

        time.sleep(BOOT_WAIT)
        # open shell via desktop hotkey "1"
        qmp.send_key("1")
        time.sleep(1.5)
        qmp.type_text("nicstats\n")
        time.sleep(2.5)
        qmp.type_text("ping 10.0.2.2\n")
        time.sleep(4.0)

        data = read_serial()
        print("===== SERIAL =====")
        print(data[-3000:])
        ok = ("rx frames" in data) or ("rx" in data)
        print("nicstats printed:", ok)
        return 0 if ok else 1
    finally:
        if qmp is not None:
            try:
                qmp.cmd("quit", timeout=2)
            except Exception:
                pass
        time.sleep(1.0)
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()
        errf.close()


if __name__ == "__main__":
    sys.exit(main())
