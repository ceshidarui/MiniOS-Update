#!/usr/bin/env python3
"""Headless QMP test for MiniOS networking (tulip + DHCP + ping).

Launches build/mini-os.raw with a user-mode (SLIRP) network and an tulip
NIC, drives the shell over QMP, and captures both VGA screenshots and the
serial debug log.  The serial log is the primary debugging source.

Env:
  BOOT_WAIT  seconds to wait for the guest shell (default 45, TCG is slow)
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
SRC_RAW = os.path.join(ROOT, "build", "mini-os.raw")
RAW = "/tmp/minios-tulip.raw"
SHOT_DIR = "/tmp/tulip-shots"
SOCK = "/tmp/minios-tulip-qmp.sock"
PIDFILE = "/tmp/minios-tulip.pid"
SERIAL = "/tmp/minios-tulip-serial.log"
STDERR_LOG = "/tmp/qemu-tulip-stderr.log"
BOOT_WAIT = float(os.environ.get("BOOT_WAIT", "45"))

os.makedirs(SHOT_DIR, exist_ok=True)


def log(*args):
    print("[net-test]", *args, flush=True)


class QMP:
    def __init__(self, path):
        self.s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.s.connect(path)
        self.s.settimeout(1.0)
        self.buf = b""
        self.events = []
        self.closed = False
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

    def send_key(self, qcode, hold=120):
        self.cmd("send-key",
                 {"keys": [{"type": "qcode", "data": qcode}],
                  "hold-time": hold}, timeout=2.0)

    def combo(self, modifier, key, hold=120):
        self.cmd("send-key",
                 {"keys": [{"type": "qcode", "data": modifier},
                           {"type": "qcode", "data": key}],
                  "hold-time": hold}, timeout=2.0)

    def type_text(self, text, gap=0.16):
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

    def shot(self, name):
        ppm = os.path.join(SHOT_DIR, name + ".ppm")
        png = os.path.join(SHOT_DIR, name + ".png")
        try:
            self.cmd("screendump", {"filename": ppm}, timeout=6.0)
            time.sleep(0.7)
            from PIL import Image
            Image.open(ppm).save(png)
            log("shot:", png)
        except Exception as exc:
            log("screenshot failed:", name, exc)

    def close(self):
        try:
            self.s.close()
        except OSError:
            pass


def read_serial():
    try:
        with open(SERIAL, "rb") as handle:
            return handle.read().decode(errors="replace")
    except FileNotFoundError:
        return ""


def wait_serial(text, since=0, timeout=60):
    end = time.time() + timeout
    while time.time() < end:
        data = read_serial()
        if text in data[since:]:
            return True
        time.sleep(0.5)
    return False


def main():
    if not os.path.exists(SRC_RAW):
        log("RAW not found:", SRC_RAW)
        return 2

    # hpvs_fs can reject QEMU's fcntl locks; run from a local /tmp copy.
    shutil.copyfile(SRC_RAW, RAW)
    for path in (SOCK, PIDFILE, SERIAL, STDERR_LOG):
        try:
            os.remove(path)
        except FileNotFoundError:
            pass

    errf = open(STDERR_LOG, "wb")
    cmd = [
        QEMU_SH, "qemu-system-i386", "-m", "64M", "-boot", "c", "-machine", "pc",
        "-drive", f"format=raw,file={RAW},if=ide,index=0",
        "-netdev", "user,id=n0",
        "-device", "tulip,netdev=n0",
        "-display", "none",
        "-serial", f"file:{SERIAL}",
        "-qmp", f"unix:{SOCK},server,nowait",
        "-pidfile", PIDFILE,
    ]
    log("launching QEMU with tulip + user-mode net ...")
    proc = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=errf)
    qmp = None
    try:
        for _ in range(50):
            if os.path.exists(SOCK):
                try:
                    qmp = QMP(SOCK)
                    break
                except Exception as exc:
                    log("qmp connect retry:", exc)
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
        qmp.shot("00-boot")

        def run_command(command, wait_text=None, timeout=90, settle=2.0,
                        shot_name=None):
            start_len = len(read_serial())
            log("typing:", command)
            qmp.type_text(command)
            qmp.send_key("ret")
            if wait_text:
                ok = wait_serial(wait_text, since=start_len, timeout=timeout)
                log(f"wait for {wait_text!r} -> {ok}")
            time.sleep(settle)
            if shot_name:
                qmp.shot(shot_name)

        run_command("netinfo", settle=2.0, shot_name="01-netinfo")
        run_command("dhcp", wait_text="DHCP ACK", timeout=120,
                    settle=3.0, shot_name="02-dhcp")
        run_command("netinfo", settle=2.0, shot_name="03-netinfo-ip")
        run_command("ping 10.0.2.2", wait_text="Reply from", timeout=45,
                    settle=2.0, shot_name="04-ping")
        run_command("arp", settle=2.0, shot_name="05-arp")

        log("done; screenshots in", SHOT_DIR)
        return 0
    finally:
        if qmp is not None:
            try:
                qmp.cmd("quit", timeout=2)
            except Exception:
                pass
            time.sleep(1.5)
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()
        if qmp is not None:
            qmp.close()
        errf.close()
        for path in (SOCK, PIDFILE):
            try:
                os.remove(path)
            except OSError:
                pass
        time.sleep(0.5)
        log("===== SERIAL LOG =====")
        print(read_serial())
        try:
            err = open(STDERR_LOG, "rb").read().decode(errors="replace")
            if err.strip():
                log("===== QEMU STDERR (tail) =====")
                print(err[-2000:])
        except OSError:
            pass


if __name__ == "__main__":
    sys.exit(main())
