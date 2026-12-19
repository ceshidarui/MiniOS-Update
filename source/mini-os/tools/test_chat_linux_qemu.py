#!/usr/bin/env python3
"""QMP test: Linux chat_linux client <-> real MiniOS chat.c inside QEMU (SLIRP hostfwd)."""
import os, sys, time, shutil, subprocess, select, re

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
os.environ.setdefault("BOOT_WAIT", "42")
import test_tulip as T

LINUX_CHAT = "/home/user/Doubao/chats/38459134247169026/chat-portable/linux/chat_linux"
HOSTFWD = "hostfwd=udp:127.0.0.1:51616-:51515"

def read_until(p, pat, timeout=6.0):
    buf = b""
    end = time.time() + timeout
    while time.time() < end:
        r, _, _ = select.select([p.stdout], [], [], 0.2)
        if r:
            chunk = os.read(p.stdout.fileno(), 4096)
            if not chunk: break
            buf += chunk
            if re.search(pat, buf.decode("utf-8", "replace")):
                return buf.decode("utf-8", "replace")
    return buf.decode("utf-8", "replace")

def main():
    shutil.copyfile(T.SRC_RAW, T.RAW)
    for p in (T.SOCK, T.PIDFILE, T.SERIAL, T.STDERR_LOG):
        try: os.remove(p)
        except FileNotFoundError: pass
    errf = open(T.STDERR_LOG, "wb")
    cmd = [T.QEMU_SH, "qemu-system-i386", "-m", "64M", "-boot", "c", "-machine", "pc",
           "-drive", f"format=raw,file={T.RAW},if=ide,index=0",
           "-netdev", f"user,id=n0,{HOSTFWD}", "-device", "tulip,netdev=n0",
           "-display", "none", "-serial", f"file:{T.SERIAL}",
           "-qmp", f"unix:{T.SOCK},server,nowait", "-pidfile", T.PIDFILE]
    proc = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=errf)
    qmp = None
    chat = None
    try:
        for _ in range(50):
            if os.path.exists(T.SOCK):
                try: qmp = T.QMP(T.SOCK); break
                except Exception: pass
            time.sleep(0.2)
        if qmp is None:
            print("FAIL: no QMP"); return 2
        time.sleep(T.BOOT_WAIT)
        qmp.shot("lc-00-desktop")
        qmp.send_key("c")             # desktop hotkey: open chat
        time.sleep(3.0)
        qmp.type_text("10.0.2.2")
        qmp.send_key("ret")
        time.sleep(2.0)
        qmp.shot("lc-01-waiting")
        # Linux client: pretend peer is 10.0.2.2 (SLIRP gateway alias), send to hostfwd port
        chat = subprocess.Popen([LINUX_CHAT, "--target", "127.0.0.1:51616", "--any-source", "10.0.2.2"],
                                stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, bufsize=0)
        out = read_until(chat, "PAIRED", timeout=10.0)
        print("linux client paired:", "PAIRED" in out)
        time.sleep(1.0)
        qmp.shot("lc-02-paired")
        # Linux -> MiniOS
        chat.stdin.write("hello minios from linux\n".encode()); chat.stdin.flush()
        time.sleep(2.5)
        qmp.shot("lc-03-got-on-minios")
        # MiniOS -> Linux
        qmp.type_text("hi linux from minios")
        qmp.send_key("ret")
        out2 = read_until(chat, "hi linux from minios", timeout=8.0)
        print("linux got minios msg:", "hi linux from minios" in out2)
        out3 = read_until(chat, "已送达", timeout=4.0)
        print("delivery ack seen:", "已送达" in (out2 + out3))
        time.sleep(1.0)
        qmp.shot("lc-04-minios-delivered")
        try:
            chat.stdin.write(b"/quit\n"); chat.stdin.flush()
        except Exception: pass
        print("---- linux client output ----")
        try:
            print((out + out2 + out3)[-1500:])
        except Exception: pass
        return 0
    finally:
        if chat is not None:
            try: chat.kill()
            except Exception: pass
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
T.main = main
if __name__ == "__main__":
    sys.exit(main())
