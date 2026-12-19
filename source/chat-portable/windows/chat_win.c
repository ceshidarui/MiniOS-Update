/*
 * MiniOS Chat - Windows client (single self-contained Win32 exe), v1.0 release.
 *
 * Protocol (mirrors MiniOS src/chat.c exactly):
 *   UDP port 51515, packet:
 *     [0..3] "MCHT"  [4] type  [5] pad  [6..7] seq(BE16)
 *     [8..9] len(BE16) [10..11] pad  [12..] data (UTF-8, <=120 bytes)
 *   type: 1 HELLO, 2 MSG, 3 ACK.
 *   Both sides type the other machine's address; the first valid packet from
 *   the expected peer completes pairing.  MSG is ACKed and retried.
 *   Text only, no file transfer.
 *
 * v1.0 is the first public release.  What it contains (accumulated over the
 * v1/v2/v3 development iterations):
 *   - Pkt no longer overflows: sockaddr_storage instead of a 28-byte union.
 *   - Local addresses enumerated with GetAdaptersAddresses (all NICs), the old
 *     gethostbyname() path could report 127.0.0.1 or a virtual adapter.
 *   - bind() failures are surfaced instead of silently waiting forever;
 *     SO_REUSEADDR before bind so a restart is never blocked by TIME_WAIT.
 *   - Refuses to connect to one of this machine's own addresses, to 0.0.0.0
 *     and to the broadcast address.
 *   - Address input is trimmed; [IPv6] brackets and fe80::%%scope are accepted.
 *   - UTF-8 messages are truncated on a character boundary (no broken chars).
 *   - recv thread uses one select() over both sockets (no serial 50 ms stall).
 *   - "已送达（对方已收到，seq=N）" is logged when the peer ACKs a message.
 *   - First-run hint about allowing the program in Windows Firewall.
 */

#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0601
#include <stdint.h>
#include <windows.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>


/* MinGW's winsock2.h does not provide these short typedefs. */
typedef struct sockaddr_in  sockaddr_in;
typedef struct sockaddr_in6 sockaddr_in6;

#include "../common/chat_proto.h"

#define CHAT_PORT       MC_PORT
#define CHAT_HDR        MC_HDR
#define CHAT_MAX_DATA   MC_MAX_DATA
#define CHAT_PKT_MAX    MC_PKT_MAX

#define T_HELLO MC_T_HELLO
#define T_MSG   MC_T_MSG
#define T_ACK   MC_T_ACK

#define ST_SETUP   0
#define ST_WAITING 1
#define ST_PAIRED  2

#define WM_PKT      (WM_USER + 1)

#define IDC_LOCAL   1000
#define IDC_PEER    1001
#define IDC_CONNECT 1002
#define IDC_LOG     1003
#define IDC_MSG     1004
#define IDC_SEND    1005
#define IDC_STATUS  1006

struct Pkt {
    int family;                 /* 4 or 6 */
    int len;
    struct sockaddr_storage addr;
    unsigned char data[CHAT_PKT_MAX];
};

static SOCKET s4 = INVALID_SOCKET, s6 = INVALID_SOCKET;
static HANDLE  recv_handle = NULL;
static volatile LONG thread_run = 0;

static int g_state = ST_SETUP;
static int g_family = 0;
static sockaddr_in  g_p4;
static sockaddr_in6 g_p6;

static uint16_t g_seq = 1;
static mc_seen g_seen;

struct Pending {
    int      used;
    uint16_t seq;
    uint8_t  len;
    uint8_t  tries;
    DWORD    next_ms;
    char     text[CHAT_MAX_DATA + 1];
};
static struct Pending g_pend[4];

static HWND hMain, hPeer, hLog, hMsg, hSend, hConnect, hStatus, hLocal;
static WNDPROC oldPeerProc, oldMsgProc;

/* local addresses, collected once at start-up */
static char g_local4[512];
static char g_local6[512];

static LRESULT CALLBACK peerEditProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_KEYDOWN && w == VK_RETURN) {
        SendMessage(hMain, WM_COMMAND, IDC_CONNECT, 0);
        return 0;
    }
    return CallWindowProc(oldPeerProc, h, m, w, l);
}

static LRESULT CALLBACK msgEditProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_KEYDOWN && w == VK_RETURN) {
        SendMessage(hMain, WM_COMMAND, IDC_SEND, 0);
        return 0;
    }
    return CallWindowProc(oldMsgProc, h, m, w, l);
}

/* ------------------------------------------------------------------ */

static DWORD now_ms(void) { return GetTickCount(); }

static void append_w(wchar_t *dst, int cap, const wchar_t *src);

static void append_w(wchar_t *dst, int cap, const wchar_t *src)
{
    int have = (int)wcslen(dst);
    if (have >= cap - 1) return;
    wcsncat(dst, src, (size_t)(cap - 1 - have));
}

/* ---------------- local address discovery (all adapters) ---------------- */

static void collect_local_addrs(void)
{
    ULONG size = 16 * 1024;
    IP_ADAPTER_ADDRESSES *buf = NULL;
    IP_ADAPTER_ADDRESSES *ai;
    ULONG rc;
    int first4 = 1, first6 = 1;

    g_local4[0] = '\0';
    g_local6[0] = '\0';

    buf = (IP_ADAPTER_ADDRESSES *)malloc(size);
    if (!buf) return;

    rc = GetAdaptersAddresses(AF_UNSPEC,
                              GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST |
                              GAA_FLAG_SKIP_DNS_SERVER,
                              NULL, buf, &size);
    if (rc == ERROR_BUFFER_OVERFLOW) {
        free(buf);
        buf = (IP_ADAPTER_ADDRESSES *)malloc(size);
        if (!buf) return;
        rc = GetAdaptersAddresses(AF_UNSPEC,
                                  GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST |
                                  GAA_FLAG_SKIP_DNS_SERVER,
                                  NULL, buf, &size);
    }
    if (rc != NO_ERROR) { free(buf); return; }

    for (ai = buf; ai != NULL; ai = ai->Next) {
        IP_ADAPTER_UNICAST_ADDRESS *ua;
        if (ai->OperStatus != IfOperStatusUp) continue;

        for (ua = ai->FirstUnicastAddress; ua != NULL; ua = ua->Next) {
            struct sockaddr *sa = ua->Address.lpSockaddr;
            char ip[64];

            if (!sa) continue;
            if (sa->sa_family == AF_INET) {
                struct sockaddr_in *v4 = (struct sockaddr_in *)sa;
                if (v4->sin_addr.s_addr == htonl(INADDR_LOOPBACK)) continue;
                if (inet_ntop(AF_INET, &v4->sin_addr, ip, sizeof(ip)) == NULL) continue;
                if (!first4) strncat(g_local4, "  ", sizeof(g_local4) - strlen(g_local4) - 1);
                strncat(g_local4, ip, sizeof(g_local4) - strlen(g_local4) - 1);
                first4 = 0;
            } else if (sa->sa_family == AF_INET6) {
                struct sockaddr_in6 *v6 = (struct sockaddr_in6 *)sa;
                if (IN6_IS_ADDR_LOOPBACK(&v6->sin6_addr)) continue;
                if (IN6_IS_ADDR_LINKLOCAL(&v6->sin6_addr)) continue; /* needs scope id */
                if (inet_ntop(AF_INET6, &v6->sin6_addr, ip, sizeof(ip)) == NULL) continue;
                if (!first6) strncat(g_local6, "  ", sizeof(g_local6) - strlen(g_local6) - 1);
                strncat(g_local6, ip, sizeof(g_local6) - strlen(g_local6) - 1);
                first6 = 0;
            }
        }
    }
    free(buf);
}

static int is_own_addr(int family, const void *addr)
{
    if (family == 4) {
        ULONG size = 16 * 1024;
        IP_ADAPTER_ADDRESSES *buf = (IP_ADAPTER_ADDRESSES *)malloc(size);
        int found = 0;
        ULONG rc;
        if (!buf) return 0;
        rc = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST |
                                  GAA_FLAG_SKIP_DNS_SERVER, NULL, buf, &size);
        if (rc == NO_ERROR) {
            IP_ADAPTER_ADDRESSES *ai;
            for (ai = buf; ai && !found; ai = ai->Next) {
                IP_ADAPTER_UNICAST_ADDRESS *ua;
                for (ua = ai->FirstUnicastAddress; ua; ua = ua->Next) {
                    struct sockaddr_in *v4 = (struct sockaddr_in *)ua->Address.lpSockaddr;
                    if (v4 && v4->sin_family == AF_INET &&
                        v4->sin_addr.s_addr == *(const uint32_t *)addr) {
                        found = 1;
                        break;
                    }
                }
            }
        }
        free(buf);
        return found;
    }
    return 0; /* global IPv6 self-check is not reliable; skipped */
}

/* ------------------------------------------------------------------ */

static void set_last_send_error(void);

static void chat_send_packet(int type, uint16_t seq,
                             const unsigned char *data, int len)
{
    unsigned char pkt[CHAT_PKT_MAX];
    int total;

    total = mc_build(pkt, type, seq, data, len);

    if (g_family == 4 && s4 != INVALID_SOCKET) {
        if (sendto(s4, (const char *)pkt, total, 0,
                   (struct sockaddr *)&g_p4, sizeof(g_p4)) == SOCKET_ERROR) {
            set_last_send_error();
        }
    } else if (g_family == 6 && s6 != INVALID_SOCKET) {
        if (sendto(s6, (const char *)pkt, total, 0,
                   (struct sockaddr *)&g_p6, sizeof(g_p6)) == SOCKET_ERROR) {
            set_last_send_error();
        }
    }
}

/* ---------------------------- receive ----------------------------- */

static DWORD WINAPI recv_thread(void *arg)
{
    (void)arg;

    while (InterlockedCompareExchange(&thread_run, 1, 1)) {
        fd_set rfds;
        struct timeval tv;
        struct sockaddr_storage ss;
        int slen = (int)sizeof(ss);
        int n;
        SOCKET s = INVALID_SOCKET;
        int family = 0;
        struct Pkt *p;
        unsigned char buf[1500];

        FD_ZERO(&rfds);
        if (s4 != INVALID_SOCKET) FD_SET(s4, &rfds);
        if (s6 != INVALID_SOCKET) FD_SET(s6, &rfds);
        if (s4 == INVALID_SOCKET && s6 == INVALID_SOCKET) break;

        tv.tv_sec = 0;
        tv.tv_usec = 100000;
        if (select(0, &rfds, NULL, NULL, &tv) <= 0) continue;

        if (s4 != INVALID_SOCKET && FD_ISSET(s4, &rfds)) { s = s4; family = 4; }
        else if (s6 != INVALID_SOCKET && FD_ISSET(s6, &rfds)) { s = s6; family = 6; }
        if (s == INVALID_SOCKET) continue;

        n = recvfrom(s, (char *)buf, sizeof(buf), 0,
                     (struct sockaddr *)&ss, &slen);
        if (n < CHAT_HDR || n > CHAT_PKT_MAX) continue;   /* chat.c uses the same bound */
        if (buf[0] != 'M' || buf[1] != 'C' || buf[2] != 'H' || buf[3] != 'T')
            continue;

        /* Trust the source address family, not the socket that delivered it. */
        family = (ss.ss_family == AF_INET6) ? 6 : 4;

        p = (struct Pkt *)malloc(sizeof(*p));
        if (!p) continue;
        p->family = family;
        p->len = n;
        /* sockaddr_storage is 128 bytes; Pkt::addr is the same type now. */
        memcpy(&p->addr, &ss, sizeof(ss));
        memcpy(p->data, buf, (size_t)(n < (int)sizeof(p->data) ? n : (int)sizeof(p->data)));
        PostMessage(hMain, WM_PKT, 0, (LPARAM)p);
    }
    return 0;
}

/* ------------------------------ UI -------------------------------- */

static void log_add(int from, const char *utf8)
{
    int need = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, NULL, 0);
    const wchar_t *prefix = from == 0 ? L"我: " : from == 1 ? L"对方: " : L"系统: ";
    int pn = (int)wcslen(prefix);
    wchar_t *line;
    if (need <= 0) return;
    line = (wchar_t *)malloc((size_t)(pn + need) * sizeof(wchar_t));
    if (!line) return;
    memcpy(line, prefix, (size_t)pn * sizeof(wchar_t));
    MultiByteToWideChar(CP_UTF8, 0, utf8, -1, line + pn, need);
    SendMessageW(hLog, LB_ADDSTRING, 0, (LPARAM)line);
    SendMessageW(hLog, LB_SETTOPINDEX,
                 (WPARAM)(SendMessageW(hLog, LB_GETCOUNT, 0, 0) - 1), 0);
    free(line);
}

static void set_status(const wchar_t *w)
{
    SetWindowTextW(hStatus, w);
}

static void set_last_send_error(void)
{
    wchar_t buf[160];
    wsprintfW(buf, L"发送失败：WinSock 错误 %d", WSAGetLastError());
    set_status(buf);
}

static int parse_peer(const char *input)
{
    char text[128];
    size_t n;
    const char *scope = NULL;

    memset(&g_p4, 0, sizeof(g_p4));
    memset(&g_p6, 0, sizeof(g_p6));

    /* trim leading/trailing spaces, tabs, CR/LF and surrounding quotes */
    while (*input == ' ' || *input == '\t' || *input == '\r' || *input == '\n') input++;
    n = strlen(input);
    while (n > 0 && (input[n - 1] == ' ' || input[n - 1] == '\t' ||
                     input[n - 1] == '\r' || input[n - 1] == '\n')) n--;
    if (n >= sizeof(text)) return -1;
    memcpy(text, input, n);
    text[n] = '\0';

    if (strchr(text, ':') != NULL) {
        char *pct;
        size_t tl = strlen(text);
        /* optional [addr] brackets and %scope suffix (link-local IPv6, e.g. fe80::1%12) */
        if (tl >= 2 && text[0] == '[' && text[tl - 1] == ']') {
            memmove(text, text + 1, tl - 2); text[tl - 2] = '\0';
        }
        pct = strchr(text, '%');
        if (pct) { *pct = '\0'; scope = pct + 1; }
        g_p6.sin6_family = AF_INET6;
        g_p6.sin6_port = htons(CHAT_PORT);
        if (inet_pton(AF_INET6, text, &g_p6.sin6_addr) != 1) return -1;
        if (scope && *scope) {
            int idx = atoi(scope);
            if (idx <= 0) return -1;
            g_p6.sin6_scope_id = (ULONG)idx;
        }
        g_family = 6;
        return 0;
    }
    g_p4.sin_family = AF_INET;
    g_p4.sin_port = htons(CHAT_PORT);
    if (inet_pton(AF_INET, text, &g_p4.sin_addr) != 1) return -1;
    if (g_p4.sin_addr.s_addr == htonl(INADDR_ANY) ||
        g_p4.sin_addr.s_addr == htonl(INADDR_BROADCAST)) return -1;
    g_family = 4;
    return 0;
}

static int peer_matches(const struct Pkt *p)
{
    if (p->family != g_family) return 0;
    if (g_family == 4) {
        const sockaddr_in *a = (const sockaddr_in *)&p->addr;
        return a->sin_addr.s_addr == g_p4.sin_addr.s_addr;
    }
    {
        const sockaddr_in6 *a = (const sockaddr_in6 *)&p->addr;
        return memcmp(&a->sin6_addr, &g_p6.sin6_addr, 16) == 0;
    }
}

static void handle_packet(struct Pkt *p)
{
    unsigned char *data = p->data;
    int plen = 0, type = 0;
    uint16_t seq = 0;

    if (p->family != g_family || !peer_matches(p)) { free(p); return; }
    if (mc_parse(data, p->len, &type, &seq, &plen) != 0) { free(p); return; }

    if (g_state == ST_WAITING) {
        g_state = ST_PAIRED;
        mc_seen_clear(&g_seen);
        log_add(2, "已配对（仅文字，不支持传文件）。");
        set_status(L"已配对");
    }

    if (type == T_HELLO) { free(p); return; }

    if (type == T_MSG) {
        char text[CHAT_MAX_DATA + 1];
        if (!mc_seen_put(&g_seen, seq)) {
            memcpy(text, data + CHAT_HDR, (size_t)plen);
            text[plen] = '\0';
            log_add(1, text);
        }
        chat_send_packet(T_ACK, seq, 0, 0);
    } else if (type == T_ACK) {
        int i;
        for (i = 0; i < 4; i++)
            if (g_pend[i].used && g_pend[i].seq == seq) {
                char line[64];
                g_pend[i].used = 0;
                sprintf(line, "已送达（对方已收到，seq=%u）", (unsigned)seq);
                log_add(2, line);
            }
    }
    free(p);
}

static void do_send(void)
{
    wchar_t wmsg[512];
    int need;
    char *utf8;
    int ulen, cut;

    GetWindowTextW(hMsg, wmsg, 512);
    if (wmsg[0] == L'\0') return;

    need = WideCharToMultiByte(CP_UTF8, 0, wmsg, -1, NULL, 0, NULL, NULL);
    if (need <= 1) return;
    utf8 = (char *)malloc((size_t)need);
    if (!utf8) return;
    WideCharToMultiByte(CP_UTF8, 0, wmsg, -1, utf8, need, NULL, NULL);
    ulen = need - 1;

    if (g_state != ST_PAIRED) {
        MessageBoxW(hMain, L"尚未与对方配对，请先填对方地址并点“连接”。",
                    L"提示", MB_OK);
        free(utf8);
        return;
    }

    cut = mc_utf8_clip(utf8, CHAT_MAX_DATA);
    {
        int slot = -1, i;
        for (i = 0; i < 4; i++) if (!g_pend[i].used) { slot = i; break; }
        if (slot < 0) {
            set_status(L"待确认消息过多，请稍候。");
            free(utf8);
            return;
        }
        g_pend[slot].used = 1;
        g_pend[slot].seq = g_seq++;
        g_pend[slot].len = (uint8_t)cut;
        g_pend[slot].tries = 1;
        g_pend[slot].next_ms = now_ms() + 500;
        memcpy(g_pend[slot].text, utf8, (size_t)cut);
        g_pend[slot].text[cut] = '\0';

        log_add(0, g_pend[slot].text);
        chat_send_packet(T_MSG, g_pend[slot].seq,
                         (const unsigned char *)g_pend[slot].text, cut);
    }
    if (cut < ulen) {
        set_status(L"已发送（超长部分已截断，单条最多 120 字节）");
    } else {
        set_status(L"已发送，等待确认...");
    }
    SetWindowTextW(hMsg, L"");
    free(utf8);
}

static void do_connect(void)
{
    wchar_t wpeer[128];
    char peer[128];

    GetWindowTextW(hPeer, wpeer, 128);
    WideCharToMultiByte(CP_UTF8, 0, wpeer, -1, peer, sizeof(peer), NULL, NULL);

    if (peer[0] == '\0') {
        set_status(L"请先填对方的 IPv4 / IPv6 地址。");
        return;
    }
    if (parse_peer(peer) != 0) {
        MessageBoxW(hMain, L"无效的 IPv4 / IPv6 地址。\n例如 192.168.1.10 或 2408:xxxx::1",
                    L"错误", MB_OK);
        return;
    }
    if (g_family == 4 && is_own_addr(4, &g_p4.sin_addr)) {
        MessageBoxW(hMain,
                    L"你填的是本机自己的地址。\n\n"
                    L"这一栏要填“对方电脑”的地址，\n"
                    L"你自己这一侧的地址在上方黑色框里，发给对方用。",
                    L"提示", MB_OK);
        set_status(L"这是本机地址，请填对方的地址。");
        return;
    }
    if ((g_family == 4 && s4 == INVALID_SOCKET) ||
        (g_family == 6 && s6 == INVALID_SOCKET)) {
        MessageBoxW(hMain,
                    L"本机没能占用 UDP 51515 端口，收不到对方消息。\n"
                    L"常见原因：已经开了一个本程序，或被别的程序占用。",
                    L"端口不可用", MB_OK);
        return;
    }

    g_state = ST_WAITING;
    mc_seen_clear(&g_seen);
    {
        int i;
        for (i = 0; i < 4; i++) g_pend[i].used = 0;
    }
    {
        wchar_t buf[200];
        wsprintfW(buf, L"等待 %s 响应…（对方也要填你这一侧的地址）", wpeer);
        set_status(buf);
    }
}

static void on_timer(void)
{
    DWORD now = now_ms();
    static DWORD last_hello = 0;

    if (g_state == ST_WAITING) {
        if (last_hello == 0 || now - last_hello >= 500) {
            chat_send_packet(T_HELLO, 0, 0, 0);
            last_hello = now;
        }
    } else if (g_state == ST_PAIRED) {
        int i;
        if (last_hello == 0 || now - last_hello >= 2000) {
            chat_send_packet(T_HELLO, 0, 0, 0);
            last_hello = now;
        }
        for (i = 0; i < 4; i++) {
            if (!g_pend[i].used) continue;
            if ((LONG)(now - g_pend[i].next_ms) < 0) continue;
            if (g_pend[i].tries >= 6) {
                g_pend[i].used = 0;
                log_add(2, "发送失败：对方未确认。");
                set_status(L"发送失败（未收到确认）。");
            } else {
                g_pend[i].tries++;
                g_pend[i].next_ms = now + 500;
                chat_send_packet(T_MSG, g_pend[i].seq,
                                 (const unsigned char *)g_pend[i].text,
                                 g_pend[i].len);
            }
        }
    }
}

/* ---------------------------- window -------------------------------- */

static void layout(HWND hwnd)
{
    RECT rc;
    int w, h;
    GetClientRect(hwnd, &rc);
    w = rc.right > 420 ? rc.right : 420;
    h = rc.bottom > 320 ? rc.bottom : 320;

    MoveWindow(hLocal,   12, 8, w - 24, 32, TRUE);
    MoveWindow(hPeer,    12, 46, w - 156, 26, TRUE);
    MoveWindow(hConnect, w - 136, 44, 124, 30, TRUE);
    MoveWindow(hLog,     12, 82, w - 24, h - 82 - 76, TRUE);
    MoveWindow(hMsg,     12, h - 66, w - 140, 26, TRUE);
    MoveWindow(hSend,    w - 120, h - 68, 108, 30, TRUE);
    MoveWindow(hStatus,  12, h - 32, w - 24, 22, TRUE);
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE: {
        hLocal   = CreateWindowW(L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_LEFT,
                                 12, 8, 600, 32, hwnd, (HMENU)IDC_LOCAL, NULL, NULL);
        hPeer    = CreateWindowW(L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_BORDER |
                                 ES_AUTOHSCROLL, 12, 46, 460, 26, hwnd,
                                 (HMENU)IDC_PEER, NULL, NULL);
        hConnect = CreateWindowW(L"BUTTON", L"连接", WS_CHILD | WS_VISIBLE |
                                 BS_PUSHBUTTON, 482, 44, 124, 30, hwnd,
                                 (HMENU)IDC_CONNECT, NULL, NULL);
        hLog     = CreateWindowW(L"LISTBOX", L"", WS_CHILD | WS_VISIBLE |
                                 WS_BORDER | WS_VSCROLL | LBS_NOINTEGRALHEIGHT,
                                 12, 82, 600, 240, hwnd, (HMENU)IDC_LOG, NULL, NULL);
        hMsg     = CreateWindowW(L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_BORDER |
                                 ES_AUTOHSCROLL, 12, 330, 460, 26, hwnd,
                                 (HMENU)IDC_MSG, NULL, NULL);
        hSend    = CreateWindowW(L"BUTTON", L"发送", WS_CHILD | WS_VISIBLE |
                                 BS_PUSHBUTTON, 482, 328, 108, 30, hwnd,
                                 (HMENU)IDC_SEND, NULL, NULL);
        hStatus  = CreateWindowW(L"STATIC", L"填对方地址后点“连接”。",
                                 WS_CHILD | WS_VISIBLE, 12, 366, 600, 22, hwnd,
                                 (HMENU)IDC_STATUS, NULL, NULL);

        oldPeerProc = (WNDPROC)SetWindowLongPtrW(hPeer, GWLP_WNDPROC,
                                                 (LONG_PTR)peerEditProc);
        oldMsgProc = (WNDPROC)SetWindowLongPtrW(hMsg, GWLP_WNDPROC,
                                                (LONG_PTR)msgEditProc);

        {
            wchar_t line[1024];
            wchar_t w4[600], w6[600];
            MultiByteToWideChar(CP_UTF8, 0, g_local4[0] ? g_local4 : "无", -1, w4, 600);
            MultiByteToWideChar(CP_UTF8, 0, g_local6[0] ? g_local6 : "不可用", -1, w6, 600);
            line[0] = L'\0';
            append_w(line, 1024, L"你这一侧的地址  IPv4: ");
            append_w(line, 1024, w4);
            append_w(line, 1024, L"   IPv6: ");
            append_w(line, 1024, w6);
            SetWindowTextW(hLocal, line);
        }

        SetTimer(hwnd, 1, 200, NULL);
        return 0;
    }
    case WM_PKT:
        handle_packet((struct Pkt *)lp);
        return 0;
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IDC_CONNECT: do_connect(); break;
        case IDC_SEND:    do_send(); break;
        }
        return 0;
    case WM_TIMER:
        on_timer();
        return 0;
    case WM_SIZE:
        layout(hwnd);
        return 0;
    case WM_CLOSE:
        InterlockedExchange(&thread_run, 0);
        if (recv_handle) WaitForSingleObject(recv_handle, 800);
        if (s4 != INVALID_SOCKET) { closesocket(s4); s4 = INVALID_SOCKET; }
        if (s6 != INVALID_SOCKET) { closesocket(s6); s6 = INVALID_SOCKET; }
        WSACleanup();
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE hPrev, LPWSTR lpCmd, int nShow)
{
    WNDCLASSW wc;
    WSADATA wsa;
    int err4 = 0, err6 = 0;

    (void)hPrev;
    (void)lpCmd;

    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = L"MiniOSChatWin";
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    RegisterClassW(&wc);

    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        MessageBoxW(NULL, L"WinSock 初始化失败。", L"错误", MB_ICONERROR);
        return 1;
    }

    collect_local_addrs();

    s4 = socket(AF_INET, SOCK_DGRAM, 0);
    if (s4 != INVALID_SOCKET) {
        sockaddr_in a;
        int reuse = 1;
        setsockopt(s4, SOL_SOCKET, SO_REUSEADDR, (const char *)&reuse, sizeof(reuse));
        memset(&a, 0, sizeof(a));
        a.sin_family = AF_INET;
        a.sin_port = htons(CHAT_PORT);
        a.sin_addr.s_addr = htonl(INADDR_ANY);
        if (bind(s4, (struct sockaddr *)&a, sizeof(a)) == SOCKET_ERROR) {
            err4 = WSAGetLastError();
            closesocket(s4);
            s4 = INVALID_SOCKET;
        }
    } else {
        err4 = WSAGetLastError();
    }

    s6 = socket(AF_INET6, SOCK_DGRAM, 0);
    if (s6 != INVALID_SOCKET) {
        int one = 1;
        sockaddr_in6 a6;
        setsockopt(s6, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof(one));
        setsockopt(s6, IPPROTO_IPV6, IPV6_V6ONLY, (char *)&one, sizeof(one));
        memset(&a6, 0, sizeof(a6));
        a6.sin6_family = AF_INET6;
        a6.sin6_port = htons(CHAT_PORT);
        if (bind(s6, (struct sockaddr *)&a6, sizeof(a6)) == SOCKET_ERROR) {
            err6 = WSAGetLastError();
            closesocket(s6);
            s6 = INVALID_SOCKET;
        }
    } else {
        err6 = WSAGetLastError();
    }

    hMain = CreateWindowW(L"MiniOSChatWin", L"MiniOS Chat v1.0 - Windows 端（仅文字）",
                          WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                          720, 470, NULL, NULL, hInst, NULL);
    if (!hMain) return 1;

    /* Report port problems in the log instead of failing silently. */
    if (s4 == INVALID_SOCKET) {
        char line[200];
        sprintf(line, "IPv4 端口 UDP %d 绑定失败（错误 %d）：可能已有一个本程序在运行，或被其他程序占用。",
                CHAT_PORT, err4);
        log_add(2, line);
    }
    if (s6 == INVALID_SOCKET && err6 != 0) {
        char line[200];
        sprintf(line, "IPv6 端口 UDP %d 绑定失败（错误 %d）：IPv6 收发将不可用。",
                CHAT_PORT, err6);
        log_add(2, line);
    }
    if (s4 == INVALID_SOCKET && s6 == INVALID_SOCKET) {
        set_status(L"UDP 51515 无法占用，收不到消息，请关掉占用的程序后重开。");
    } else {
        log_add(2, "MiniOS Chat v1.0（Windows 端，仅文字，UDP 51515）");
        log_add(2, "填对方电脑的地址，点“连接”；对方也要填你这一侧的地址。");
        log_add(2, "若双方都在等待：请在 Windows 防火墙弹窗里允许本程序（UDP 51515）。");
    }

    InterlockedExchange(&thread_run, 1);
    recv_handle = CreateThread(NULL, 0, recv_thread, NULL, 0, NULL);

    ShowWindow(hMain, nShow);
    UpdateWindow(hMain);

    {
        MSG m;
        while (GetMessage(&m, NULL, 0, 0) > 0) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
    }
    return 0;
}