#!/usr/bin/env python3
"""E2E: real MiniOS (QEMU, tulip/SLIRP)  <->  Windows chat_win.exe running under wine,
relayed by tools/qemu_bridge.py on this single host."""
import os, sys, time, shutil, subprocess, select, re

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
os.environ.setdefault("BOOT_WAIT", "42")
import test_tulip as T

ROOT = "/home/user/Doubao/chats/38459134247169026"
BRIDGE = ROOT + "/tools/qemu_bridge.py"
EXE = ROOT + "/chat-portable/windows/chat_win.exe"
SHOTS = "/tmp/winq-shots"
os.makedirs(SHOTS, exist_ok=True)
ENV = dict(os.environ, DISPLAY=":99", WINEPREFIX=ROOT + "/tools/wineprefix", WINEDEBUG="-all")
HOSTFWD = "hostfwd=udp:127.0.0.1:51616-:51515"


def find_win(timeout=20.0):
    end = time.time() + timeout
    while time.time() < end:
        try:
            out = subprocess.check_output(["xwininfo", "-root", "-tree"], env=ENV).decode("utf-8", "replace")
        except Exception:
            out = ""
        for line in out.splitlines():
            if "MiniOS Chat" in line:
                m = re.search(r'(0x[0-9a-f]+)\s+".*?":\s+\(".*?"\s+".*?"\)\s+(\d+)x(\d+)([-+]\d+)([-+]\d+)', line)
                if m and 600 < int(m.group(2)) < 900:
                    return m.group(1), int(m.group(2)), int(m.group(3)), int(m.group(4)), int(m.group(5))
        time.sleep(0.5)
    return None


def xdo(*args):
    subprocess.run(["xdotool"] + list(args), env=ENV, check=False)


def shot_win(wid, name):
    subprocess.run(["import", "-window", wid, os.path.join(SHOTS, name + ".png")], env=ENV, check=False)


def main():
    shutil.copyfile(T.SRC_RAW, T.RAW)
    for p in (T.SOCK, T.PIDFILE, T.SERIAL, T.STDERR_LOG):
        try: os.remove(p)
        except FileNotFoundError: pass
    blog = open("/tmp/winq-bridge.log", "wb")
    bridge = subprocess.Popen(["python3", "-u", BRIDGE], stdout=blog, stderr=subprocess.STDOUT)
    wlog = open("/tmp/winq-wine.log", "wb")
    wine = subprocess.Popen(["wine", EXE], env=ENV, stdout=wlog, stderr=subprocess.STDOUT)
    geo = find_win()
    print("exe window:", geo)
    if not geo:
        print("FAIL: no exe window"); bridge.kill(); wine.kill(); return 2
    wid, w, h, x, y = geo
    peer_xy = (int(x + 0.28 * w), int(y + 0.12 * h))
    msg_xy = (int(x + 0.28 * w), int(y + 0.87 * h))
    print("click peer at", peer_xy, "msg at", msg_xy)

    errf = open(T.STDERR_LOG, "wb")
    cmd = [T.QEMU_SH, "qemu-system-i386", "-m", "64M", "-boot", "c", "-machine", "pc",
           "-drive", f"format=raw,file={T.RAW},if=ide,index=0",
           "-netdev", f"user,id=n0,{HOSTFWD}", "-device", "tulip,netdev=n0",
           "-display", "none", "-serial", f"file:{T.SERIAL}",
           "-qmp", f"unix:{T.SOCK},server,nowait", "-pidfile", T.PIDFILE]
    proc = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=errf)
    qmp = None
    try:
        for _ in range(50):
            if os.path.exists(T.SOCK):
                try: qmp = T.QMP(T.SOCK); break
                except Exception: pass
            time.sleep(0.2)
        if qmp is None:
            print("FAIL: no QMP"); return 2
        time.sleep(T.BOOT_WAIT)
        qmp.shot("wq-00-desktop")
        qmp.send_key("c")               # open chat on MiniOS desktop
        time.sleep(3.0)
        qmp.type_text("10.0.2.2")
        qmp.send_key("ret")
        time.sleep(2.0)
        qmp.shot("wq-01-guest-waiting")

        # Windows exe: enter peer address 127.0.0.2 (bridge's exe-facing side)
        xdo("mousemove", str(peer_xy[0]), str(peer_xy[1]), "click", "1")
        time.sleep(0.4)
        xdo("type", "--delay", "70", "127.0.0.2")
        xdo("key", "Return")
        time.sleep(3.0)
        shot_win(wid, "wq-02-win-paired")
        qmp.shot("wq-02-guest-paired")

        # Windows -> MiniOS
        xdo("mousemove", str(msg_xy[0]), str(msg_xy[1]), "click", "1")
        time.sleep(0.4)
        xdo("type", "--delay", "60", "hello from win exe")
        xdo("key", "Return")
        time.sleep(2.5)
        qmp.shot("wq-03-guest-got")
        shot_win(wid, "wq-03-win-sent")

        # MiniOS -> Windows
        qmp.type_text("hi exe from minios")
        qmp.send_key("ret")
        time.sleep(3.0)
        shot_win(wid, "wq-04-win-got")
        qmp.shot("wq-04-guest-after")
        print("SHOTS:", sorted(os.listdir(SHOTS)))
        return 0
    finally:
        if qmp is not None:
            try: qmp.cmd("quit", timeout=2)
            except Exception: pass
            time.sleep(1.0)
        if proc.poll() is None:
            proc.terminate()
            try: proc.wait(timeout=5)
            except subprocess.TimeoutExpired: proc.kill()
        if qmp is not None: qmp.close()
        errf.close()
        try: bridge.kill()
        except Exception: pass
        blog.close()
        try:
            subprocess.run(["wineserver", "-k"], env=ENV, timeout=5)
        except Exception: pass
        try: wine.kill()
        except Exception: pass
        wlog.close()


if __name__ == "__main__":
    rc = main()
    print("rc=", rc)
    sys.exit(rc)
