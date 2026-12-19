#!/usr/bin/env python3
"""QMP test: real MiniOS chat.c in QEMU -> public AFRP frp node (UDP 51515) -> cloud chat_linux."""
import os, sys, time, shutil, subprocess

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
os.environ.setdefault("BOOT_WAIT", "42")
import test_tulip as T

FRP_NODE = os.environ.get("FRP_NODE", "206.237.9.27")
CLOUD_LOG = "/home/user/Doubao/chats/38459134247169026/frp/run/chat.log"
CLOUD_FIFO = "/home/user/Doubao/chats/38459134247169026/frp/run/chat_in"

def logtext():
    try: return open(CLOUD_LOG, encoding="utf-8", errors="replace").read()
    except FileNotFoundError: return ""

def wait_log(sub, timeout=8.0):
    end = time.time() + timeout
    while time.time() < end:
        if sub in logtext(): return True
        time.sleep(0.2)
    return False

def main():
    shutil.copyfile(T.SRC_RAW, T.RAW)
    for p in (T.SOCK, T.PIDFILE, T.SERIAL, T.STDERR_LOG):
        try: os.remove(p)
        except FileNotFoundError: pass
    errf = open(T.STDERR_LOG, "wb")
    cmd = [T.QEMU_SH, "qemu-system-i386", "-m", "64M", "-boot", "c", "-machine", "pc",
           "-drive", f"format=raw,file={T.RAW},if=ide,index=0",
           "-netdev", "user,id=n0", "-device", "tulip,netdev=n0",
           "-display", "none", "-serial", f"file:{T.SERIAL}",
           "-qmp", f"unix:{T.SOCK},server,nowait", "-pidfile", T.PIDFILE]
    proc = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=errf)
    qmp = None
    ok = True
    try:
        for _ in range(50):
            if os.path.exists(T.SOCK):
                try: qmp = T.QMP(T.SOCK); break
                except Exception: pass
            time.sleep(0.2)
        if qmp is None:
            print("FAIL: no QMP"); return 2
        time.sleep(T.BOOT_WAIT)
        qmp.shot("frp-00-desktop")
        qmp.send_key("c")             # desktop hotkey: open chat
        time.sleep(3.0)
        qmp.type_text(FRP_NODE)
        qmp.send_key("ret")
        time.sleep(2.0)
        qmp.shot("frp-01-waiting")
        paired = wait_log("PAIRED", timeout=12.0)
        print("cloud chat_linux paired:", paired)
        time.sleep(1.0); qmp.shot("frp-02-paired")
        # MiniOS -> cloud
        qmp.type_text("hello from minios qemu")
        qmp.send_key("ret")
        got = wait_log("hello from minios qemu", timeout=10.0)
        print("cloud got minios msg:", got)
        time.sleep(1.0); qmp.shot("frp-03-minios-sent")
        # cloud -> MiniOS (write to FIFO)
        with open(CLOUD_FIFO, "w") as f:
            f.write("hi minios, this is cloud host\n")
        time.sleep(2.0); qmp.shot("frp-04-cloud-reply")
        ack = wait_log("已送达", timeout=6.0)
        print("cloud saw ack 已送达:", ack)
        time.sleep(1.0); qmp.shot("frp-05-ack")
        ok = paired and got
        print("---- cloud chat log ----")
        print(logtext()[-1200:])
        return 0 if ok else 1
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

if __name__ == "__main__":
    sys.exit(main())
