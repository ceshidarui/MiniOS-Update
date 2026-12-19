#!/usr/bin/env python3
"""QMP test for the v3.0 desktop UI: Start menu (no 98 banner), auto-update
toggle in Settings (persists across reboot, skips boot check), manual check
entry, Chinese-localized chat screen, and `ver`."""
import os, sys, time, shutil, subprocess

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
os.environ.setdefault("BOOT_WAIT", "42")
import test_tulip as T

LOCAL_RAW = "/tmp/minios-v30ui.raw"
SOCK = "/tmp/minios-v30ui-qmp.sock"
PIDFILE = "/tmp/minios-v30ui.pid"
SERIAL = "/tmp/minios-v30ui-serial.log"
STDERR_LOG = "/tmp/minios-v30ui-stderr.log"


class QMP(T.QMP):
    def mouse_rel(self, dx=0, dy=0):
        ev = []
        if dx:
            ev.append({"type": "rel", "data": {"axis": "x", "value": int(dx)}})
        if dy:
            ev.append({"type": "rel", "data": {"axis": "y", "value": int(dy)}})
        if ev:
            self.cmd("input-send-event", {"events": ev}, timeout=3.0)

    def click(self):
        self.cmd("input-send-event", {"events": [{"type": "btn", "data": {"button": "left", "down": True}}]}, timeout=3.0)
        time.sleep(0.18)
        self.cmd("input-send-event", {"events": [{"type": "btn", "data": {"button": "left", "down": False}}]}, timeout=3.0)


def boot():
    for p in (SOCK, PIDFILE, STDERR_LOG):
        try: os.remove(p)
        except FileNotFoundError: pass
    errf = open(STDERR_LOG, "wb")
    proc = subprocess.Popen([T.QEMU_SH, "qemu-system-i386", "-m", "64M", "-boot", "c", "-machine", "pc",
                             "-drive", f"format=raw,file={LOCAL_RAW},if=ide,index=0",
                             "-netdev", "user,id=n0", "-device", "tulip,netdev=n0",
                             "-display", "none", "-serial", f"file:{SERIAL}",
                             "-qmp", f"unix:{SOCK},server,nowait", "-pidfile", PIDFILE],
                            stdout=subprocess.DEVNULL, stderr=errf)
    qmp = None
    for _ in range(50):
        if os.path.exists(SOCK):
            try: qmp = QMP(SOCK); break
            except Exception: pass
        time.sleep(0.2)
    return proc, qmp, errf


def shutdown(proc, qmp, errf):
    try:
        if qmp is not None:
            qmp.cmd("quit", timeout=2)
    except Exception:
        pass
    time.sleep(1.2)
    if proc.poll() is None:
        proc.terminate()
        try: proc.wait(timeout=5)
        except Exception: proc.kill()
    if qmp is not None:
        qmp.close()
    errf.close()


def k(qmp, *keys, gap=0.45):
    for x in keys:
        qmp.send_key(x)
        time.sleep(gap)


def open_start(qmp):
    qmp.click()
    time.sleep(1.0)


def main():
    shutil.copyfile(T.SRC_RAW, LOCAL_RAW)
    try: os.remove(SERIAL)
    except FileNotFoundError: pass

    # ---------- boot 1 ----------
    proc, qmp, errf = boot()
    try:
        if qmp is None:
            print("FAIL no qmp"); return 2
        time.sleep(T.BOOT_WAIT)
        qmp.shot("v30-00-desktop")
        # pointer assumed at (40,12): move to Start button centre ~ (col5,row23)
        qmp.mouse_rel((5 - 40) * 8, (23 - 12) * 16)
        time.sleep(0.8)
        qmp.shot("v30-01-pointer")
        open_start(qmp)
        qmp.shot("v30-02-start-menu")
        # keyboard: Programs -> Documents -> Settings
        k(qmp, "s", "s"); qmp.shot("v30-03-settings-selected")
        k(qmp, "ret"); time.sleep(0.5); qmp.shot("v30-04-settings-sub")
        k(qmp, "s"); qmp.shot("v30-05-toggle-selected")
        k(qmp, "ret"); time.sleep(0.8); qmp.shot("v30-06-after-toggle-off")
        # reopen, view settings: should say OFF
        open_start(qmp); k(qmp, "s", "s", "ret"); k(qmp, "s"); qmp.shot("v30-07-settings-off")
        # toggle back ON
        k(qmp, "ret"); time.sleep(0.8)
        open_start(qmp); k(qmp, "s", "s", "ret"); k(qmp, "s"); qmp.shot("v30-08-settings-on")
        # toggle OFF again and leave it off for the reboot test
        k(qmp, "ret"); time.sleep(0.8)
        # localized chat: press Esc? menu closed. press 'c' on desktop opens chat
        k(qmp, "c"); time.sleep(1.2); qmp.shot("v30-09-chat-zh")
        k(qmp, "esc"); time.sleep(0.8)
        # shell: key '1' opens first icon (Shell), run ver
        k(qmp, "1"); time.sleep(1.5); qmp.shot("v30-10-shell")
        qmp.type_text("ver", gap=0.25); k(qmp, "ret", gap=0.2); time.sleep(0.8); qmp.shot("v30-11-ver")
    finally:
        shutdown(proc, qmp, errf)

    # ---------- boot 2: persisted OFF should skip the boot check ----------
    os.remove(SOCK) if os.path.exists(SOCK) else None
    proc, qmp, errf = boot()
    try:
        if qmp is None:
            print("FAIL no qmp boot2"); return 2
        time.sleep(T.BOOT_WAIT * 0.75)
        qmp.shot("v30-12-boot2")
        time.sleep(2.0)
        qmp.shot("v30-13-boot2-desktop")
        # re-enable from desktop: Start -> Settings -> toggle (was OFF -> ON)
        open_start(qmp); k(qmp, "s", "s", "ret"); k(qmp, "s"); qmp.shot("v30-14-settings-after-reboot")
        k(qmp, "ret"); time.sleep(0.8)
        open_start(qmp); k(qmp, "s", "s", "ret"); k(qmp, "s"); qmp.shot("v30-15-settings-on-again")
        k(qmp, "esc", "esc")
    finally:
        shutdown(proc, qmp, errf)

    try:
        txt = open(SERIAL, "rb").read().decode("utf-8", "replace")
    except Exception:
        txt = ""
    print("serial len:", len(txt))
    for line in txt.splitlines():
        if "update" in line or "MiniOS" in line or "3.0" in line:
            print("  |", line[:160])
    print("done")
    return 0


if __name__ == "__main__":
    sys.exit(main())
