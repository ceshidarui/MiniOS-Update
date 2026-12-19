#!/usr/bin/env python3
"""QMP test: v15 shell `chat` command and desktop 'c' hotkey."""
import os, sys, time, shutil, subprocess, importlib.util
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
os.environ.setdefault("BOOT_WAIT", "40")
import test_tulip as T

T.SHOT_DIR = "/tmp/tulip-shots"
os.makedirs(T.SHOT_DIR, exist_ok=True)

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
    try:
        for _ in range(50):
            if os.path.exists(T.SOCK):
                try: qmp = T.QMP(T.SOCK); break
                except Exception: pass
            time.sleep(0.2)
        if qmp is None:
            T.log("FAIL: no QMP"); return 2
        time.sleep(T.BOOT_WAIT)
        qmp.shot("v15-00-desktop")
        qmp.send_key("c")
        time.sleep(3.0)
        qmp.shot("v15-01-chat-hotkey")
        qmp.send_key("esc")
        time.sleep(1.5)
        qmp.shot("v15-02-after-esc")
        qmp.send_key("1")
        time.sleep(2.5)
        qmp.shot("v15-03-shell")
        qmp.type_text("chat")
        qmp.send_key("ret")
        time.sleep(3.0)
        qmp.shot("v15-04-chat-cmd")
        T.log("done")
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
        sl = T.read_serial()
        print(sl[-1500:])
T.main = main
if __name__ == "__main__":
    sys.exit(main())
