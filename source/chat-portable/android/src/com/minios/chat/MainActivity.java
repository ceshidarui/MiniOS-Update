package com.minios.chat;

import android.app.Activity;
import android.os.Bundle;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.Looper;
import android.os.SystemClock;
import android.text.InputType;
import android.text.method.ScrollingMovementMethod;
import android.view.Gravity;
import android.view.inputmethod.EditorInfo;
import android.widget.ArrayAdapter;
import android.widget.Button;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.ListView;
import android.widget.TextView;
import android.widget.Toast;

import java.net.DatagramPacket;
import java.net.DatagramSocket;
import java.net.Inet6Address;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.NetworkInterface;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Collections;
import java.util.Enumeration;
import java.util.List;

/**
 * MiniOS Chat - Android client, v1.0 release (first public release).
 *
 * Networking is kept OFF the UI thread (the bug that broke the earlier
 * development builds):
 *   - earlier builds called DatagramSocket.send() and DNS lookup from the UI thread
 *     (the periodic tick ran on the main Handler).  Android throws
 *     NetworkOnMainThreadException for that, so sending could fail silently
 *     or spam "发送失败".  v1.0 runs bind / send / receive / tick / DNS on a
 *     dedicated HandlerThread; the UI thread only touches views.
 *   - the protocol state machine now lives in ChatCore.java (pure Java), which
 *     is unit-tested on a plain JVM against the reference peer.
 *   - one dual-stack ("::") UDP socket is used for both IPv4 and IPv6; falls
 *     back to 0.0.0.0 only if "::" cannot be bound.
 *   - "已送达" feedback when the peer ACKs a message.
 *   - Enter in the address / message box triggers 连接 / 发送.
 */
public class MainActivity extends Activity {

    private static final int PORT = ChatCore.PORT;

    private TextView localView;
    private EditText peerEdit;
    private Button connectBtn;
    private ListView listView;
    private EditText msgEdit;
    private Button sendBtn;
    private TextView statusView;

    private ArrayAdapter<String> adapter;
    private final ArrayList<String> messages = new ArrayList<>();

    private Handler uiHandler;
    private HandlerThread netThread;
    private Handler netHandler;
    private volatile boolean running = false;

    private volatile DatagramSocket sock;
    private ChatCore core;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);

        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        int pad = dp(10);
        root.setPadding(pad, pad, pad, pad);

        localView = new TextView(this);
        localView.setTextSize(12);
        localView.setMovementMethod(new ScrollingMovementMethod());
        localView.setText("正在获取本机地址…");
        root.addView(localView);

        LinearLayout peerRow = new LinearLayout(this);
        peerRow.setOrientation(LinearLayout.HORIZONTAL);
        peerEdit = new EditText(this);
        peerEdit.setHint("对方 IPv4 / IPv6 地址");
        peerEdit.setSingleLine(true);
        peerEdit.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_URI
                | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS);
        peerEdit.setImeOptions(EditorInfo.IME_ACTION_DONE);
        LinearLayout.LayoutParams ep = new LinearLayout.LayoutParams(0,
                LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
        peerRow.addView(peerEdit, ep);
        connectBtn = new Button(this);
        connectBtn.setText("连接");
        peerRow.addView(connectBtn);
        root.addView(peerRow);

        listView = new ListView(this);
        adapter = new ArrayAdapter<>(this, android.R.layout.simple_list_item_1, messages);
        listView.setAdapter(adapter);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f);
        root.addView(listView, lp);

        LinearLayout msgRow = new LinearLayout(this);
        msgRow.setOrientation(LinearLayout.HORIZONTAL);
        msgEdit = new EditText(this);
        msgEdit.setHint("输入消息…");
        msgEdit.setSingleLine(true);
        msgEdit.setImeOptions(EditorInfo.IME_ACTION_SEND);
        msgRow.addView(msgEdit, ep);
        sendBtn = new Button(this);
        sendBtn.setText("发送");
        msgRow.addView(sendBtn);
        root.addView(msgRow);

        statusView = new TextView(this);
        statusView.setTextSize(12);
        statusView.setGravity(Gravity.CENTER);
        statusView.setText("填对方地址后点“连接”。");
        root.addView(statusView);

        setContentView(root);

        connectBtn.setOnClickListener(v -> doConnect());
        sendBtn.setOnClickListener(v -> doSend());
        peerEdit.setOnEditorActionListener((v, actionId, event) -> {
            doConnect();
            return true;
        });
        msgEdit.setOnEditorActionListener((v, actionId, event) -> {
            doSend();
            return true;
        });

        uiHandler = new Handler(Looper.getMainLooper());
        netThread = new HandlerThread("minios-chat-net");
        netThread.start();
        netHandler = new Handler(netThread.getLooper());
        core = new ChatCore(new CoreSink());
        running = true;

        netHandler.post(this::netInit);
    }

    private int dp(int v) {
        return (int) (v * getResources().getDisplayMetrics().density + 0.5f);
    }

    /* ------------------------ network thread ------------------------- */

    private void netInit() {
        sock = openSocket();
        if (sock == null) {
            running = false;
            uiHandler.post(() -> {
                setStatus("无法占用 UDP " + PORT + "，收不到消息（可能被其他程序占用）");
                addMessage("系统：UDP " + PORT + " 绑定失败，可能被其他程序占用。");
            });
            return;
        }
        startRx(sock);
        refreshLocalInfo();
        netHandler.post(tickRunnable);
    }

    /** One dual-stack socket: "::" (with the default v6-only=0) handles IPv4 + IPv6. */
    private DatagramSocket openSocket() {
        DatagramSocket s = null;
        try {
            s = new DatagramSocket(null);
            s.setReuseAddress(true);
            s.bind(new InetSocketAddress(InetAddress.getByName("::"), PORT));
            return s;
        } catch (Exception e1) {
            if (s != null) s.close();
            s = null;
        }
        try {
            s = new DatagramSocket(null);
            s.setReuseAddress(true);
            s.bind(new InetSocketAddress(InetAddress.getByName("0.0.0.0"), PORT));
            return s;
        } catch (Exception e2) {
            if (s != null) s.close();
            return null;
        }
    }

    private void startRx(final DatagramSocket s) {
        Thread t = new Thread(() -> {
            byte[] buf = new byte[1500];
            while (running) {
                try {
                    DatagramPacket p = new DatagramPacket(buf, buf.length);
                    s.receive(p);
                    final byte[] data = new byte[p.getLength()];
                    System.arraycopy(p.getData(), 0, data, 0, p.getLength());
                    final InetAddress from = p.getAddress();
                    final int port = p.getPort();
                    netHandler.post(() -> core.onDatagram(data, from, port,
                            SystemClock.uptimeMillis()));
                } catch (Exception e) {
                    if (!running || s.isClosed()) break;
                    try {
                        Thread.sleep(50);
                    } catch (InterruptedException ie) {
                        break;
                    }
                }
            }
        }, "minios-chat-rx");
        t.setDaemon(true);
        t.start();
    }

    private final Runnable tickRunnable = new Runnable() {
        @Override
        public void run() {
            if (!running) return;
            core.tick(SystemClock.uptimeMillis());
            netHandler.postDelayed(this, 100);
        }
    };

    private void netConnect(String text) {
        InetAddress addr;
        try {
            addr = InetAddress.getByName(text);
        } catch (Exception e) {
            uiHandler.post(() -> {
                Toast.makeText(this, "无效地址：" + text, Toast.LENGTH_SHORT).show();
                setStatus("地址格式不对，例：192.168.1.10 或 2408:xxxx::1");
            });
            return;
        }
        if (addr.isLinkLocalAddress()) {
            uiHandler.post(() -> {
                Toast.makeText(this, "这是链路本地地址（fe80::/169.254.x.x），对方要用全局/局域网地址。",
                        Toast.LENGTH_LONG).show();
                setStatus("链路本地地址容易连不上，请填对方的局域网或公网地址。");
            });
            return;
        }
        List<InetAddress> mine = collectLocalAddrs();
        for (InetAddress a : mine) {
            if (a.equals(addr)) {
                uiHandler.post(() -> {
                    Toast.makeText(this, "这是本机地址。上面列出的地址是给对方的，这一栏要填对方的地址。",
                            Toast.LENGTH_LONG).show();
                    setStatus("这是本机自己的地址，要填对方的。");
                });
                return;
            }
        }
        core.connect(addr);
        final String t = text;
        uiHandler.post(() -> setStatus("等待 " + t + " 响应…（对方也要填你这一侧的地址）"));
    }

    private void refreshLocalInfo() {
        List<InetAddress> all = collectLocalAddrs();
        Collections.sort(all, (a, b) -> a.getHostAddress().compareTo(b.getHostAddress()));
        StringBuilder sb = new StringBuilder("你这一侧的地址（发给对方用）：\n");
        int n4 = 0, n6 = 0;
        for (InetAddress a : all) {
            if (a instanceof Inet6Address) {
                sb.append("  IPv6 ").append(a.getHostAddress()).append('\n');
                n6++;
            } else {
                sb.append("  IPv4 ").append(a.getHostAddress()).append('\n');
                n4++;
            }
        }
        if (n4 == 0 && n6 == 0) sb.append("  没有可用地址，请检查是否已连上 Wi-Fi\n");
        final String text = sb.toString().trim();
        uiHandler.post(() -> localView.setText(text));
    }

    private List<InetAddress> collectLocalAddrs() {
        List<InetAddress> out = new ArrayList<>();
        try {
            Enumeration<NetworkInterface> nis = NetworkInterface.getNetworkInterfaces();
            if (nis == null) return out;
            while (nis.hasMoreElements()) {
                NetworkInterface ni = nis.nextElement();
                if (ni.isLoopback() || !ni.isUp()) continue;
                Enumeration<InetAddress> as = ni.getInetAddresses();
                while (as.hasMoreElements()) {
                    InetAddress a = as.nextElement();
                    if (a.isLoopbackAddress() || a.isLinkLocalAddress()) continue;
                    if (!out.contains(a)) out.add(a);
                }
            }
        } catch (Exception ignored) {
        }
        return out;
    }

    /* --------------------------- UI thread --------------------------- */

    private void doConnect() {
        String text = peerEdit.getText().toString().trim();
        if (text.isEmpty()) {
            setStatus("请先填对方的地址。");
            return;
        }
        netHandler.post(() -> netConnect(text));
    }

    private void doSend() {
        final String text = msgEdit.getText().toString();
        if (text.isEmpty()) return;
        netHandler.post(() -> core.sendText(text, SystemClock.uptimeMillis()));
    }

    private void addMessage(String line) {
        messages.add(line);
        adapter.notifyDataSetChanged();
        listView.setSelection(messages.size() - 1);
    }

    private void setStatus(String s) {
        statusView.setText(s);
    }

    private final class CoreSink implements ChatCore.Sink {
        @Override
        public void sendPacket(byte[] data, InetAddress target, int port) {
            DatagramSocket s = sock;
            if (s == null || s.isClosed()) return;
            try {
                s.send(new DatagramPacket(data, data.length, target, port));
            } catch (Exception e) {
                final String m = e.getClass().getSimpleName() + "：" + e.getMessage();
                uiHandler.post(() -> setStatus("发送失败（" + m + "）"));
            }
        }

        @Override
        public void onState(int state) {
        }

        @Override
        public void onPaired() {
            uiHandler.post(() -> {
                addMessage("系统：已配对（仅文字，不支持传文件）");
                setStatus("已配对");
            });
        }

        @Override
        public void onMessage(String text) {
            uiHandler.post(() -> addMessage("对方：" + text));
        }

        @Override
        public void onDelivered(int seq) {
            uiHandler.post(() -> setStatus("已送达（对方已收到）"));
        }

        @Override
        public void onSendFailed(int seq, String text) {
            uiHandler.post(() -> {
                addMessage("系统：发送失败，对方未确认：" + text);
                setStatus("发送失败（未收到确认）");
            });
        }

        @Override
        public void onSent(String shownText, boolean truncated) {
            uiHandler.post(() -> {
                addMessage("我：" + shownText);
                setStatus(truncated
                        ? "已发送（超长部分已截断，单条最多 120 字节）"
                        : "已发送，等待确认…");
                msgEdit.setText("");
            });
        }

        @Override
        public void onNotice(String text) {
            uiHandler.post(() -> {
                addMessage("系统：" + text);
                setStatus(text);
                Toast.makeText(MainActivity.this, text, Toast.LENGTH_SHORT).show();
            });
        }
    }

    @Override
    protected void onDestroy() {
        running = false;
        Handler h = netHandler;
        if (h != null) h.removeCallbacksAndMessages(null);
        DatagramSocket s = sock;
        if (s != null) s.close();
        if (netThread != null) netThread.quitSafely();
        super.onDestroy();
    }
}