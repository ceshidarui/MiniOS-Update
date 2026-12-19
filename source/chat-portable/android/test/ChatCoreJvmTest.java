package com.minios.chat;

import java.net.DatagramPacket;
import java.net.DatagramSocket;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.List;

/** Plain-JVM test of the Android protocol core (ChatCore) against reference peer (refpeer.py --echo). */
public class ChatCoreJvmTest {
    static DatagramSocket sock;
    static final List<String> events = Collections.synchronizedList(new ArrayList<String>());
    static volatile boolean paired = false, delivered = false, failed = false;
    static volatile String gotMsg = null;

    static long now() { return System.nanoTime() / 1000000L; }

    public static void main(String[] args) throws Exception {
        String peer = args.length > 0 ? args[0] : "127.0.0.2";
        boolean allOk = true;
        sock = new DatagramSocket(null);
        sock.setReuseAddress(true);
        sock.bind(new InetSocketAddress(InetAddress.getByName("127.0.0.1"), 51515));

        ChatCore core = new ChatCore(new ChatCore.Sink() {
            public void sendPacket(byte[] packet, InetAddress target, int port) {
                try { sock.send(new DatagramPacket(packet, packet.length, target, port)); }
                catch (Exception e) { events.add("send-error:" + e); }
            }
            public void onState(int state) { events.add("state:" + state); }
            public void onPaired() { paired = true; events.add("paired"); }
            public void onMessage(String text) { gotMsg = text; events.add("msg:" + text); }
            public void onDelivered(int seq) { delivered = true; events.add("delivered:" + seq); }
            public void onSendFailed(int seq, String text) { failed = true; events.add("failed:" + seq); }
            public void onSent(String shown, boolean truncated) { events.add("sent:" + shown.length() + (truncated ? ":trunc" : "")); }
            public void onNotice(String text) { events.add("notice:" + text); }
        });

        final ChatCore c = core;
        Thread rx = new Thread(() -> {
            byte[] buf = new byte[1500];
            while (true) {
                try {
                    DatagramPacket p = new DatagramPacket(buf, buf.length);
                    sock.receive(p);
                    final byte[] d = Arrays.copyOf(p.getData(), p.getLength());
                    c.onDatagram(d, p.getAddress(), p.getPort(), now());
                } catch (Exception e) { break; }
            }
        }, "jvm-rx");
        rx.setDaemon(true);
        rx.start();

        // tick loop on this thread
        Thread ticker = new Thread(() -> {
            while (true) {
                c.tick(now());
                try { Thread.sleep(100); } catch (InterruptedException e) { break; }
            }
        });
        ticker.setDaemon(true);
        ticker.start();

        // not paired yet: sendText should be refused
        boolean refused = !core.sendText("before pair", now());

        // connect and wait for pairing
        core.connect(InetAddress.getByName(peer));
        long end = now() + 10000;
        while (!paired && now() < end) Thread.sleep(50);
        boolean okPaired = paired;
        System.out.println("paired=" + okPaired + " refusedBeforePair=" + refused);

        // send ascii + chinese
        core.sendText("hello java 你好", now());
        end = now() + 8000;
        while ((!delivered || gotMsg == null) && now() < end) Thread.sleep(50);
        System.out.println("delivered=" + delivered + " gotMsg=" + gotMsg);
        boolean ok1 = delivered && "echo:hello java 你好".equals(gotMsg);
        gotMsg = null;

        // long message: 130 ASCII -> clipped to 120 with truncated flag
        delivered = false;
        events.clear();
        String longMsg = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789TAIL";
        core.sendText(longMsg, now());
        end = now() + 6000;
        while ((!delivered || gotMsg == null) && now() < end) Thread.sleep(50);
        boolean trunc = false;
        for (String e : events) if (e.endsWith(":trunc")) trunc = true;
        System.out.println("long-delivered=" + delivered + " truncFlag=" + trunc + " echoedLen=" + (gotMsg == null ? -1 : gotMsg.length()));
        boolean ok2 = delivered && trunc && gotMsg != null && gotMsg.equals("echo:" + longMsg.substring(0, 115));
        gotMsg = null;

        // chinese boundary clipping: 50 x "汉" = 150 bytes -> 40 chars = 120 bytes
        delivered = false; events.clear();
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < 50; i++) sb.append("汉");
        core.sendText(sb.toString(), now());
        end = now() + 6000;
        while (!delivered && now() < end) Thread.sleep(50);
        boolean trunc2 = false;
        for (String e : events) if (e.endsWith(":trunc")) trunc2 = true;
        System.out.println("chinese-long-delivered=" + delivered + " truncFlag=" + trunc2 + " echoText=" + gotMsg);
        boolean ok3 = delivered && trunc2 && gotMsg != null && gotMsg.startsWith("echo:汉汉汉汉汉");

        // garbage / wrong source shouldn't break anything
        byte[] junk = new byte[]{'M','C','H','T',2,0,0,9,0,3,0,0,'x','y','z'};
        core.onDatagram(junk, InetAddress.getByName("127.0.0.9"), 51515, now());
        byte[] badlen = new byte[]{'M','C','H','T',2,0,0,9, (byte)0xff,0,0,0};
        core.onDatagram(badlen, InetAddress.getByName(peer), 51515, now());

        boolean pass = okPaired && refused && ok1 && ok2 && ok3;
        System.out.println("ok1=" + ok1 + " ok2=" + ok2 + " ok3=" + ok3 + " (refpeer echo of a max-length msg clips raw bytes in refpeer itself, hence the trailing partial char)");
        System.out.println("RESULT=" + (pass ? "PASS" : "FAIL"));
        System.out.println("events=" + events);
        sock.close();
        System.exit(pass ? 0 : 1);
    }
}
