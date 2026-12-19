package com.minios.chat;

import java.net.InetAddress;
import java.nio.charset.StandardCharsets;

/**
 * MiniOS Chat protocol core (v1.0 release - Android client).
 *
 * Pure Java, no Android imports: the same class runs inside the APK and on a
 * plain JVM where it is unit-tested against a reference peer.
 *
 * Wire format (identical to MiniOS src/chat.c, Windows exe and chat_linux):
 *   UDP 51515
 *   [0..3] "MCHT"  [4] type  [5] pad  [6..7] seq(BE16)
 *   [8..9] len(BE16) [10..11] pad  [12..] UTF-8 payload (<=120 bytes)
 *   type: 1 HELLO, 2 MSG, 3 ACK
 *
 * All methods are synchronized. Call them from ONE thread (the network thread);
 * the only exception is that {@link Sink} callbacks may post work elsewhere.
 */
public final class ChatCore {

    public static final int PORT = 51515;
    public static final int HDR = 12;
    public static final int MAX_DATA = 120;

    public static final int T_HELLO = 1, T_MSG = 2, T_ACK = 3;
    public static final int ST_SETUP = 0, ST_WAITING = 1, ST_PAIRED = 2;

    public interface Sink {
        /** Send one already-built packet to target:port (called on the caller thread). */
        void sendPacket(byte[] packet, InetAddress target, int port);

        void onState(int state);

        /** Pairing just completed (first valid packet from the expected peer). */
        void onPaired();

        /** A new (non-duplicate) text message arrived from the peer. */
        void onMessage(String text);

        /** Peer acknowledged one of our messages. */
        void onDelivered(int seq);

        /** Gave up retrying a message (6 tries). */
        void onSendFailed(int seq, String text);

        /** Our message was queued and sent (shownText is the possibly truncated text). */
        void onSent(String shownText, boolean truncated);

        /** Informational notice (e.g. not paired yet, pending queue full). */
        void onNotice(String text);
    }

    private static final class Pending {
        boolean used;
        int seq;
        int len;
        int tries;
        long nextMs;
        byte[] text;
    }

    private final Sink sink;
    private int state = ST_SETUP;
    private InetAddress peer;
    private int seq = 1;
    private final int[] seen = new int[8];
    private int seenN = 0;
    private final Pending[] pend = new Pending[4];
    private long lastHello = 0;

    public ChatCore(Sink sink) {
        this.sink = sink;
        for (int i = 0; i < pend.length; i++) pend[i] = new Pending();
    }

    public synchronized int state() {
        return state;
    }

    public synchronized InetAddress peer() {
        return peer;
    }

    /** Start waiting for the given peer address. Resets per-session state. */
    public synchronized void connect(InetAddress addr) {
        peer = addr;
        state = ST_WAITING;
        seenN = 0;
        for (Pending p : pend) p.used = false;
        lastHello = 0;
        sink.onState(state);
    }

    /** Periodic maintenance: call about every 100 ms with a monotonic millisecond clock. */
    public synchronized void tick(long nowMs) {
        if (state == ST_WAITING) {
            if (lastHello == 0 || nowMs - lastHello >= 500) {
                sendRaw(T_HELLO, 0, null, 0);
                lastHello = nowMs;
            }
        } else if (state == ST_PAIRED) {
            if (lastHello == 0 || nowMs - lastHello >= 2000) {
                sendRaw(T_HELLO, 0, null, 0);
                lastHello = nowMs;
            }
            for (Pending p : pend) {
                if (!p.used) continue;
                if (nowMs - p.nextMs < 0) continue;
                if (p.tries >= 6) {
                    p.used = false;
                    sink.onSendFailed(p.seq, new String(p.text, StandardCharsets.UTF_8));
                } else {
                    p.tries++;
                    p.nextMs = nowMs + 500;
                    sendRaw(T_MSG, p.seq, p.text, p.len);
                }
            }
        }
    }

    /**
     * Queue and send a text message.
     * Returns true when the message was accepted (caller may clear the input box),
     * false when nothing was sent (not paired / too many un-acked messages).
     */
    public synchronized boolean sendText(String text, long nowMs) {
        if (text == null || text.isEmpty()) return true;
        if (state != ST_PAIRED) {
            sink.onNotice("尚未与对方配对，请先填对方地址并点“连接”。");
            return false;
        }
        Pending slot = null;
        for (Pending p : pend) {
            if (!p.used) { slot = p; break; }
        }
        if (slot == null) {
            sink.onNotice("待确认消息过多，请稍候。");
            return false;
        }
        byte[] all = text.getBytes(StandardCharsets.UTF_8);
        int len = utf8Clip(all, MAX_DATA);
        slot.used = true;
        slot.seq = seq & 0xffff;
        seq = (seq + 1) & 0xffff;
        slot.len = len;
        slot.tries = 1;
        slot.nextMs = nowMs + 500;
        slot.text = new byte[len];
        System.arraycopy(all, 0, slot.text, 0, len);

        String shown = new String(slot.text, StandardCharsets.UTF_8);
        sink.onSent(shown, len < all.length);
        sendRaw(T_MSG, slot.seq, slot.text, slot.len);
        return true;
    }

    /** Feed one received datagram (exact bytes) with its source address/port. */
    public synchronized void onDatagram(byte[] d, InetAddress from, int port, long nowMs) {
        if (state == ST_SETUP || peer == null || from == null) return;
        if (!peer.equals(from)) return;
        if (port != PORT) return;                 /* chat.c also requires src port 51515 */
        if (d == null || d.length < HDR || d.length > HDR + MAX_DATA) return;
        if (d[0] != 'M' || d[1] != 'C' || d[2] != 'H' || d[3] != 'T') return;

        int plen = ((d[8] & 0xff) << 8) | (d[9] & 0xff);
        if (plen > MAX_DATA || plen > d.length - HDR) return;
        int type = d[4] & 0xff;
        int s = ((d[6] & 0xff) << 8) | (d[7] & 0xff);

        if (state == ST_WAITING) {
            state = ST_PAIRED;
            seenN = 0;
            sink.onState(state);
            sink.onPaired();
        }
        if (type == T_HELLO) return;

        if (type == T_MSG) {
            if (!seenContains(s)) {
                seenAdd(s);
                sink.onMessage(new String(d, HDR, plen, StandardCharsets.UTF_8));
            }
            sendRaw(T_ACK, s, null, 0);
        } else if (type == T_ACK) {
            for (Pending p : pend) {
                if (p.used && p.seq == s) {
                    p.used = false;
                    sink.onDelivered(s);
                }
            }
        }
        // unknown types are ignored, exactly like chat.c
    }

    /* ----------------------------- helpers ----------------------------- */

    private boolean seenContains(int s) {
        for (int i = 0; i < seenN; i++) {
            if (seen[i] == s) return true;
        }
        return false;
    }

    private void seenAdd(int s) {
        if (seenN < 8) {
            seen[seenN++] = s;
        } else {
            System.arraycopy(seen, 1, seen, 0, 7);
            seen[7] = s;
        }
    }

    private void sendRaw(int type, int s, byte[] data, int len) {
        if (peer == null) return;
        byte[] pkt = new byte[HDR + len];
        pkt[0] = 'M'; pkt[1] = 'C'; pkt[2] = 'H'; pkt[3] = 'T';
        pkt[4] = (byte) type;
        pkt[5] = 0;
        pkt[6] = (byte) ((s >> 8) & 0xff);
        pkt[7] = (byte) (s & 0xff);
        pkt[8] = (byte) ((len >> 8) & 0xff);
        pkt[9] = (byte) (len & 0xff);
        pkt[10] = 0;
        pkt[11] = 0;
        if (len > 0 && data != null) System.arraycopy(data, 0, pkt, HDR, len);
        sink.sendPacket(pkt, peer, PORT);
    }

    /** Longest prefix of b that is at most max bytes and does not split a UTF-8 char. */
    static int utf8Clip(byte[] b, int max) {
        if (b.length <= max) return b.length;
        int i = 0;
        while (i < b.length) {
            int c = b[i] & 0xff;
            int need;
            if (c < 0x80) need = 1;
            else if ((c & 0xE0) == 0xC0) need = 2;
            else if ((c & 0xF0) == 0xE0) need = 3;
            else if ((c & 0xF8) == 0xF0) need = 4;
            else need = 1;
            if (i + need > max) break;
            i += need;
        }
        return i;
    }
}