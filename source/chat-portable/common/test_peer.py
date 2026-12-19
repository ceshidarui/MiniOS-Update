#!/usr/bin/env python3
"""
MiniOS chat.c peer simulator, used as the reference implementation for the
portable client tests.

It reproduces exactly what mini-os/src/chat.c does when it receives a datagram:
  - state must not be SETUP, family must match, source port must be 51515,
    length must be 12..132, magic must be "MCHT", source address must equal the
    configured peer, payload length must be <= 120 and <= len-12;
  - the first accepted packet completes pairing, then HELLO is ignored;
  - MSG payloads are de-duplicated over an 8-entry window and ACKed;
  - ACK clears the matching pending slot;
  - HELLO is resent every 500 ms while waiting, every 2000 ms once paired;
  - MSG is retried 6 times at 500 ms intervals.

Binds 127.0.0.2:51515 and talks to 127.0.0.1:51515.
"""
import socket
import struct
import sys
import time

PORT = 51515
HDR = 12
MAX_DATA = 120
PKT_MAX = HDR + MAX_DATA

T_HELLO, T_MSG, T_ACK = 1, 2, 3

SETUP, WAITING, PAIRED = 0, 1, 2

PEER = ("127.0.0.2", PORT)
TARGET = ("127.0.0.1", PORT)


def build(kind, seq, data=b""):
    data = data[:MAX_DATA]
    return b"MCHT" + bytes([kind, 0]) + struct.pack(">H", seq) + \
        struct.pack(">H", len(data)) + b"\x00\x00" + data


class Peer:
    def __init__(self):
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind(PEER)
        self.state = SETUP
        self.seen = []
        self.pending = {}          # seq -> [text, tries, next_ms]
        self.seq = 1
        self.last_hello = 0.0
        self.got_text = None
        self.rejected_short = 0
        self.paired_at = None
        self.sent_welcome = False

    # --- chat.c receive path -------------------------------------------
    def on_datagram(self, data, addr):
        if self.state == SETUP:
            return                      # ignored before pairing is started
        if addr[1] != PORT:
            self.rejected_short += 1    # chat.c requires src_port == 51515
            return
        if not (HDR <= len(data) <= PKT_MAX):
            self.rejected_short += 1
            return
        if data[0:4] != b"MCHT":
            self.rejected_short += 1
            return
        if addr[0] != TARGET[0]:
            self.rejected_short += 1
            return
        plen = struct.unpack(">H", data[8:10])[0]
        if plen > MAX_DATA or plen > len(data) - HDR:
            self.rejected_short += 1
            return
        kind = data[4]
        seq = struct.unpack(">H", data[6:8])[0]

        if self.state == WAITING:
            self.state = PAIRED
            self.seen = []
            self.paired_at = time.time()
            print("[peer] PAIRED")

        if kind == T_HELLO:
            return
        if kind == T_MSG:
            if seq not in self.seen:
                self.seen.append(seq)
                if len(self.seen) > 8:
                    self.seen.pop(0)
                self.got_text = data[HDR:HDR + plen].decode("utf-8")
                print("[peer] got MSG seq=%d: %s" % (seq, self.got_text))
            self.sock.sendto(build(T_ACK, seq), TARGET)
        elif kind == T_ACK:
            if seq in self.pending:
                del self.pending[seq]
                print("[peer] ACK for our seq=%d" % seq)

    def tick(self, now):
        if self.state == WAITING:
            if now - self.last_hello >= 0.5:
                self.sock.sendto(build(T_HELLO, 0), TARGET)
                self.last_hello = now
        elif self.state == PAIRED:
            if now - self.last_hello >= 2.0:
                self.sock.sendto(build(T_HELLO, 0), TARGET)
                self.last_hello = now
            if not self.sent_welcome:
                seq = self.seq
                self.seq += 1
                self.pending[seq] = [b"welcome from MiniOS peer", 1, now + 0.5]
                self.sock.sendto(build(T_MSG, seq, self.pending[seq][0]), TARGET)
                self.sent_welcome = True
                print("[peer] sent welcome seq=%d" % seq)
            for seq in list(self.pending):
                text, tries, next_ms = self.pending[seq]
                if now < next_ms:
                    continue
                if tries >= 6:
                    print("[peer] give up seq=%d" % seq)
                    del self.pending[seq]
                else:
                    self.pending[seq] = [text, tries + 1, now + 0.5]
                    self.sock.sendto(build(T_MSG, seq, text), TARGET)


def main():
    p = Peer()
    p.state = WAITING                      # user has typed our address
    p.sock.settimeout(0.05)
    start = time.time()
    ok = False
    while time.time() - start < 6.0:
        now = time.time()
        try:
            data, addr = p.sock.recvfrom(1500)
            p.on_datagram(data, addr)
        except socket.timeout:
            pass
        p.tick(now)
        if p.got_text and p.paired_at and not p.pending:
            ok = True
            break
    print("[peer] RESULT paired=%s client_text=%r rejected=%d" %
          (p.state == PAIRED, p.got_text, p.rejected_short))
    sys.exit(0 if (ok and p.got_text) else 1)


if __name__ == "__main__":
    main()