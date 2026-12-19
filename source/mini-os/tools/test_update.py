#!/usr/bin/env python3
"""Headless test for the MiniOS self-updater.

Serves a fake manifest + kernel over plain HTTP on the host (reachable from
the guest as 10.0.2.2:8000 through SLIRP), boots the image, drives the shell
over QMP, and then inspects the raw disk to prove that

  * only the kernel area (LBA 1..n) and the MBR sector-count field changed
  * the C: / D: FAT12 partitions are byte-identical to the original image
"""

import hashlib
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
SRC_KERNEL = os.path.join(ROOT, "build", "kernel.bin")
WEB = "/tmp/upd-web"
RAW = "/tmp/minios-upd.raw"
SHOT_DIR = "/tmp/upd-shots"
SOCK = "/tmp/minios-upd-qmp.sock"
PIDFILE = "/tmp/minios-upd.pid"
SERIAL = "/tmp/minios-upd-serial.log"
STDERR_LOG = "/tmp/qemu-upd-stderr.log"
HTTP_PORT = 8000
BOOT_WAIT = float(os.environ.get("BOOT_WAIT", "50"))

os.makedirs(SHOT_DIR, exist_ok=True)


def log(*args):
    print("[upd-test]", *args, flush=True)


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
        return line

    def cmd(self, execute, args=None, timeout=5.0):
        payload = {"execute": execute}
        if args:
            payload["arguments"] = args
        self.s.sendall(json.dumps(payload).encode() + b"\r\n")
        end = time.time() + timeout
        while time.time() < end:
            line = self._read_line(timeout)
            if not line.strip():
                continue
            msg = json.loads(line.decode(errors="replace"))
            if "return" in msg or "error" in msg:
                return msg
        raise TimeoutError(execute)

    def send_key(self, qcode, hold=120):
        self.cmd("input-send-event", {"events": [
            {"type": "key", "data": {"down": True, "key": {"type": "qcode", "data": qcode}}}]})
        time.sleep(hold / 1000.0)
        self.cmd("input-send-event", {"events": [
            {"type": "key", "data": {"down": False, "key": {"type": "qcode", "data": qcode}}}]})

    def combo(self, modifier, key, hold=140):
        self.cmd("input-send-event", {"events": [
            {"type": "key", "data": {"down": True, "key": {"type": "qcode", "data": modifier}}}]})
        time.sleep(0.05)
        self.cmd("input-send-event", {"events": [
            {"type": "key", "data": {"down": True, "key": {"type": "qcode", "data": key}}}]})
        time.sleep(hold / 1000.0)
        self.cmd("input-send-event", {"events": [
            {"type": "key", "data": {"down": False, "key": {"type": "qcode", "data": key}}}]})
        self.cmd("input-send-event", {"events": [
            {"type": "key", "data": {"down": False, "key": {"type": "qcode", "data": modifier}}}]})

    def type_text(self, text, gap=0.18):
        for ch in text:
            if ch == " ":
                self.send_key("spc")
            elif ch == ".":
                self.send_key("dot")
            elif ch == "/":
                self.send_key("slash")
            elif ch == ":":
                self.combo("shift", "semicolon")
            elif ch == "-":
                self.send_key("minus")
            else:
                self.send_key(ch)
            time.sleep(gap)

    def shot(self, name):
        out = os.path.join(SHOT_DIR, name + ".png")
        self.cmd("screendump", {"filename": out}, timeout=20)
        log("shot:", out)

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
        if text in read_serial()[since:]:
            return True
        time.sleep(0.4)
    return False


def sha256_file(path):
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for block in iter(lambda: handle.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def prepare_web():
    if os.path.isdir(WEB):
        shutil.rmtree(WEB)
    os.makedirs(WEB)

    # A "new" kernel: the real one plus 1 KiB of padding, so the sector
    # count changes and we can prove the flash really happened.
    with open(SRC_KERNEL, "rb") as handle:
        kernel = handle.read()
    kernel += b"\x00" * 1024
    with open(os.path.join(WEB, "kernel.bin"), "wb") as handle:
        handle.write(kernel)

    manifest = {
        "latest": "1.9",
        "kernel": "kernel.bin",
        "sha256": hashlib.sha256(kernel).hexdigest(),
    }
    with open(os.path.join(WEB, "update.txt"), "w") as handle:
        json.dump(manifest, handle, indent=2)
    log("manifest:", manifest)

    server = subprocess.Popen(
        [sys.executable, "-m", "http.server", str(HTTP_PORT),
         "--bind", "0.0.0.0", "--directory", WEB],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(1.0)
    return server, manifest


def partitions_snapshot(path):
    with open(path, "rb") as handle:
        handle.seek(2048 * 512)
        c_part = handle.read(2082816 * 512)
        handle.seek(2084864 * 512)
        d_part = handle.read(12288 * 512)
    return hashlib.sha256(c_part).hexdigest(), hashlib.sha256(d_part).hexdigest()


def main():
    if not os.path.exists(SRC_RAW):
        log("RAW not found:", SRC_RAW)
        return 2

    server, manifest = prepare_web()
    shutil.copyfile(SRC_RAW, RAW)
    before = partitions_snapshot(RAW)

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
        "-device", "rtl8139,netdev=n0",
        "-display", "none",
        "-serial", f"file:{SERIAL}",
        "-qmp", f"unix:{SOCK},server,nowait",
        "-pidfile", PIDFILE,
    ]
    log("launching QEMU ...")
    proc = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=errf)
    qmp = None
    rc = 1
    try:
        for _ in range(60):
            if os.path.exists(SOCK):
                try:
                    qmp = QMP(SOCK)
                    break
                except Exception as exc:  # noqa: BLE001
                    log("qmp retry:", exc)
            time.sleep(0.2)
        if qmp is None:
            log("FAIL: no QMP")
            return 2

        log(f"waiting {BOOT_WAIT:.0f}s for boot ...")
        time.sleep(BOOT_WAIT)
        qmp.shot("00-boot")

        def run(command, wait_text=None, timeout=90, settle=2.0, shot=None):
            start = len(read_serial())
            log("typing:", command)
            qmp.type_text(command)
            qmp.send_key("ret")
            ok = True
            if wait_text:
                ok = wait_serial(wait_text, since=start, timeout=timeout)
                log(f"  wait {wait_text!r} -> {ok}")
            time.sleep(settle)
            if shot:
                qmp.shot(shot)
            return ok

        # 1) default target is GitHub over 443: DNS must resolve, then the
        #    missing TLS client is reported instead of hanging.
        run("update", wait_text="no TLS client", timeout=120, settle=2.0,
            shot="01-no-tls")

        # 2) real update against the local server
        run("update 10.0.2.2:8000/update.txt", wait_text="newer build found", timeout=120,
            settle=1.5, shot="02-found")
        run("y", wait_text="sha256 ok", timeout=120, settle=1.5,
            shot="03-downloaded")
        run("n", wait_text="next boot runs", timeout=60, settle=2.0,
            shot="04-done")

        serial = read_serial()
        checks = {
            "manifest version shown": "remote v1.9" in serial,
            "TLS refusal": "no TLS client" in serial,
            "new version found": "newer build found" in serial,
            "sha verified": "sha256 ok" in serial,
            "kernel written": "kernel updated" in serial,
            "files preserved note": "untouched" in serial,
        }
        for name, ok in checks.items():
            log(("PASS  " if ok else "FAIL  ") + name)
            if not ok:
                rc = 1

        # disk forensics
        with open(RAW, "rb") as handle:
            mbr = handle.read(512)
        count = int.from_bytes(mbr[0x1B0:0x1B2], "little")
        magic = mbr[0x1B2:0x1B4]
        expected_sectors = (os.path.getsize(os.path.join(WEB, "kernel.bin")) + 511) // 512
        log(f"MBR sector field = {count} (expected {expected_sectors}), magic {magic.hex()}")
        after = partitions_snapshot(RAW)
        log("C: partition unchanged:", before[0] == after[0])
        log("D: partition unchanged:", before[1] == after[1])
        if count != expected_sectors or magic != b"\x7c\xb0":
            rc = 1
        if before != after:
            rc = 1
        log("manifest used:", manifest)
        return rc
    finally:
        if qmp is not None:
            try:
                qmp.cmd("quit", timeout=2)
            except Exception:  # noqa: BLE001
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
        server.terminate()
        for path in (SOCK, PIDFILE):
            try:
                os.remove(path)
            except OSError:
                pass
        time.sleep(0.5)
        log("===== SERIAL LOG =====")
        print(read_serial())


if __name__ == "__main__":
    sys.exit(main())
