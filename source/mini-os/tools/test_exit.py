#!/usr/bin/env python3
"""Headless QMP test: does MiniOS `exit` actually power off QEMU?

Launches a raw image with no display, drives the PS/2 keyboard via QMP
send-key, types `exit<Enter>`, then watches for a QMP SHUTDOWN/POWERDOWN
event or the QEMU process exiting.

Verdict:
  PASS  guest triggered shutdown (SHUTDOWN event and/or QEMU exit code 0)
  FAIL  QEMU still running after timeout, or QEMU crashed (non-zero signal)

Env:
  RAW        image path (default build/mini-os.raw)
  MACHINE    QEMU -machine value, e.g. pc-i440fx-jammy or q35
  BOOT_WAIT  seconds to wait for guest shell (default 30; TCG is slow)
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
MACHINE = os.environ.get("MACHINE", "").strip()
BOOT_WAIT = float(os.environ.get("BOOT_WAIT", "30"))
TEXT = os.environ.get("TEXT", "exit")
CASE = os.environ.get("CASE", "lower").strip().lower()  # lower|upper
SOCK = "/tmp/minios-exit-qmp.sock"
PIDFILE = "/tmp/minios-exit.pid"
SHOT = "/tmp/minios-exit-shot.png"
EVENTS_LOG = "/tmp/minios-exit-events.log"
STDERR_LOG = "/tmp/qemu-exit-stderr.log"


def log(*a):
    print("[test]", *a, flush=True)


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

    def close(self):
        try:
            self.s.close()
        except OSError:
            pass


def main():
    if not os.path.exists(RAW):
        log("RAW not found:", RAW)
        return 2
    for p in (SOCK, PIDFILE, SHOT, SHOT + ".after", SHOT + ".shutting"):
        try:
            os.remove(p)
        except FileNotFoundError:
            pass
    open(EVENTS_LOG, "w").close()

    errf = open(STDERR_LOG, "wb")
    cmd = [QEMU_SH, "qemu-system-i386", "-m", "64M", "-boot", "c"]
    if MACHINE:
        cmd += ["-machine", MACHINE]
    cmd += [
        "-drive", f"format=raw,file={RAW},if=ide,index=0",
        "-display", "none",
        "-qmp", f"unix:{SOCK},server,nowait",
        "-pidfile", PIDFILE,
    ]
    log("machine:", MACHINE or "(qemu default)", "| raw:", RAW)
    log("launching QEMU ...")
    proc = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=errf)
    qmp = None
    rc = 1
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

        log(f"waiting {BOOT_WAIT:.0f}s for guest to reach shell (TCG) ...")
        time.sleep(BOOT_WAIT)
        try:
            qmp.cmd("screendump", {"filename": SHOT}, timeout=5)
            log("pre-input screenshot:", SHOT)
        except Exception as e:
            log("screendump failed:", e)

        log(f"typing: {TEXT} <Enter> (case={CASE})")
        for k in TEXT:
            if CASE == "upper" and k.isalpha():
                # Shift+letter -> uppercase via QMP combo keys
                qmp.cmd("send-key",
                        {"keys": [{"type": "qcode", "data": "shift"},
                                  {"type": "qcode", "data": k}],
                         "hold-time": 120}, timeout=2.0)
            else:
                qmp.send_key(k)
            time.sleep(0.25)
        qmp.send_key("ret")

        t0 = time.time()
        verdict = "timeout"
        exit_code = None
        shot_done = False
        while time.time() - t0 < 12:
            qmp.drain(0.3)
            # best-effort shot ~1.5s after Enter (guest may show shutdown line)
            if not shot_done and time.time() - t0 > 1.5:
                shot_done = True
                if proc.poll() is None and not qmp.closed:
                    qmp.cmd("screendump", {"filename": SHOT + ".shutting"}, timeout=3)
            if any(e["event"] in ("SHUTDOWN", "POWERDOWN") for e in qmp.events):
                verdict = "shutdown-event"
                break
            if qmp.closed:
                verdict = "qmp-closed"
                break
            rc_poll = proc.poll()
            if rc_poll is not None:
                exit_code = rc_poll
                verdict = "process-exited"
                break

        # flush events to log
        with open(EVENTS_LOG, "a") as f:
            for e in qmp.events:
                f.write(json.dumps(e, ensure_ascii=False) + "\n")

        log("QMP events:", [e["event"] for e in qmp.events])
        log("verdict:", verdict, "| qemu exit code:", exit_code)
        try:
            st = qmp.cmd("query-status", timeout=2)
            if st:
                log("query-status:", json.dumps(st, ensure_ascii=False)[:300])
        except Exception:
            pass

        # Decide
        guest_shutdown = any(
            e["event"] in ("SHUTDOWN", "POWERDOWN") for e in qmp.events
        )
        if guest_shutdown or (exit_code == 0 and verdict in ("process-exited", "qmp-closed")):
            log("RESULT: PASS — exit powered off QEMU cleanly")
            rc = 0
        elif exit_code is not None and exit_code < 0:
            log(f"RESULT: FAIL — QEMU crashed with signal {-exit_code}")
            rc = 1
        else:
            log("RESULT: FAIL — QEMU still running after `exit` (bug reproduced)")
            if proc.poll() is None and not qmp.closed:
                qmp.cmd("screendump", {"filename": SHOT + ".after"}, timeout=5)
            rc = 1
    finally:
        # Only force-kill if QEMU is still alive; a natural exit needs no cleanup.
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
    return rc


if __name__ == "__main__":
    sys.exit(main())
