/*
 * MiniOS Chat — Linux 终端版客户端（纯文字，不支持传文件）
 *
 * 与 MiniOS 内置 chat.c / Windows 客户端 / Android 客户端 使用同一套 UDP 51515
 * 协议（帧头见 ../common/chat_proto.h）：
 *   [0..3] "MCHT" [4] type [5] pad [6..7] seq(BE16)
 *   [8..9] len(BE16) [10..11] pad [12..] data(UTF-8, <=120B)
 *   type: 1 HELLO / 2 MSG / 3 ACK
 *
 * 用法：
 *   ./chat_linux <对方IPv4或IPv6地址> [选项]
 *     --bind <本机地址>        只在该地址上监听（默认 0.0.0.0 / :: 全地址）
 *     --target <地址[:端口]>   把包发到指定地址（默认 = 对方地址:51515）
 *     --any-source             不校验来源地址（仅用于 QEMU/SLIRP 端口转发等调试）
 *     --reply-source           回包发给“最近一次收到有效包的对端地址”（供 frp 等 UDP 隧道使用）
 *     --list                   打印本机所有 IPv4/IPv6 地址后退出
 *
 * 交互：输入一行回车即发送；/quit 退出。
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>
#include <poll.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/types.h>

#include "../common/chat_proto.h"

#define CHAT_PORT     MC_PORT
#define CHAT_HDR      MC_HDR
#define CHAT_MAX_DATA MC_MAX_DATA
#define CHAT_PKT_MAX  MC_PKT_MAX

#define T_HELLO MC_T_HELLO
#define T_MSG   MC_T_MSG
#define T_ACK   MC_T_ACK

enum { ST_SETUP = 0, ST_WAITING = 1, ST_PAIRED = 2 };

static int s4 = -1, s6 = -1;
static int g_family = 0;              /* 4 or 6 */
static struct sockaddr_in  g_peer4;
static struct sockaddr_in6 g_peer6;   /* 对方地址（用于来源匹配） */
static struct sockaddr_in  g_tgt4;    /* 发送目标（默认同对方:51515） */
static struct sockaddr_in6 g_tgt6;
static int g_any_source = 0;
static int g_reply_source = 0;
static struct sockaddr_storage g_last_src;
static socklen_t g_last_src_len = 0;
static int g_state = ST_SETUP;
static uint16_t g_seq = 1;
static mc_seen g_seen;

struct Pending {
    int used;
    uint16_t seq;
    int len;
    int tries;
    long long next_ms;
    char text[CHAT_MAX_DATA + 1];
};
static struct Pending g_pend[4];

static long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void log_line(const char *s)
{
    printf("%s\n", s);
    fflush(stdout);
}

/* --------------------------- 本机地址 ---------------------------- */

static void list_local_addrs(void)
{
    struct ifaddrs *ifs = NULL, *a;
    int v4n = 0, v6n = 0;
    if (getifaddrs(&ifs) != 0) { printf("(cannot list addresses: %s)\n", strerror(errno)); return; }
    for (a = ifs; a; a = a->ifa_next) {
        char buf[INET6_ADDRSTRLEN];
        if (!a->ifa_addr) continue;
        if (a->ifa_addr->sa_family == AF_INET) {
            struct sockaddr_in *si = (struct sockaddr_in *)a->ifa_addr;
            if (inet_ntop(AF_INET, &si->sin_addr, buf, sizeof(buf))) {
                printf("Your IPv4: %s  (%s)\n", buf, a->ifa_name);
                v4n++;
            }
        } else if (a->ifa_addr->sa_family == AF_INET6) {
            struct sockaddr_in6 *si6 = (struct sockaddr_in6 *)a->ifa_addr;
            if (inet_ntop(AF_INET6, &si6->sin6_addr, buf, sizeof(buf))) {
                printf("Your IPv6: %s  (%s)\n", buf, a->ifa_name);
                v6n++;
            }
        }
    }
    if (!v4n) printf("Your IPv4: (none)\n");
    if (!v6n) printf("Your IPv6: (none)\n");
    freeifaddrs(ifs);
}

/* --------------------------- 地址解析 ---------------------------- */

static int parse_addr(const char *text, int *out_family,
                      struct sockaddr_in *o4, struct sockaddr_in6 *o6)
{
    char tmp[256];
    char *pct;
    memset(o4, 0, sizeof(*o4));
    memset(o6, 0, sizeof(*o6));

    if (strlen(text) >= sizeof(tmp)) return -1;
    strcpy(tmp, text);
    pct = strchr(tmp, '%');                /* IPv6 链接本地地址带 scope: fe80::1%eth0 */
    if (pct) *pct = '\0';

    if (strchr(tmp, ':') != NULL) {
        o6->sin6_family = AF_INET6;
        o6->sin6_port = htons(CHAT_PORT);
        if (inet_pton(AF_INET6, tmp, &o6->sin6_addr) != 1) return -1;
        if (pct) {
            unsigned idx = if_nametoindex(pct + 1);
            if (idx == 0) { fprintf(stderr, "unknown interface: %s\n", pct + 1); return -1; }
            o6->sin6_scope_id = idx;
        }
        *out_family = 6;
        return 0;
    }
    o4->sin_family = AF_INET;
    o4->sin_port = htons(CHAT_PORT);
    if (inet_pton(AF_INET, tmp, &o4->sin_addr) != 1) return -1;
    *out_family = 4;
    return 0;
}

/* --------------------------- 套接字 ------------------------------ */

static int make_sockets(const char *bind_addr)
{
    int one = 1;

    if (g_family == 4) {
        s4 = socket(AF_INET, SOCK_DGRAM, 0);
        if (s4 < 0) { perror("socket4"); return -1; }
        setsockopt(s4, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        struct sockaddr_in b;
        memset(&b, 0, sizeof(b));
        b.sin_family = AF_INET;
        b.sin_port = htons(CHAT_PORT);
        if (bind_addr) {
            if (inet_pton(AF_INET, bind_addr, &b.sin_addr) != 1) { fprintf(stderr, "bad --bind IPv4\n"); return -1; }
        } else {
            b.sin_addr.s_addr = htonl(INADDR_ANY);
        }
        if (bind(s4, (struct sockaddr *)&b, sizeof(b)) < 0) {
            fprintf(stderr, "bind UDP %d failed: %s\n", CHAT_PORT, strerror(errno));
            return -1;
        }
    } else {
        s6 = socket(AF_INET6, SOCK_DGRAM, 0);
        if (s6 < 0) { perror("socket6"); return -1; }
        setsockopt(s6, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        setsockopt(s6, IPPROTO_IPV6, IPV6_V6ONLY, &one, sizeof(one));
        struct sockaddr_in6 b;
        memset(&b, 0, sizeof(b));
        b.sin6_family = AF_INET6;
        b.sin6_port = htons(CHAT_PORT);
        if (bind_addr) {
            if (inet_pton(AF_INET6, bind_addr, &b.sin6_addr) != 1) { fprintf(stderr, "bad --bind IPv6\n"); return -1; }
        } else {
            b.sin6_addr = in6addr_any;
        }
        if (bind(s6, (struct sockaddr *)&b, sizeof(b)) < 0) {
            fprintf(stderr, "bind UDP %d failed: %s\n", CHAT_PORT, strerror(errno));
            return -1;
        }
    }
    return 0;
}

/* --------------------------- 收发 --------------------------------- */

static void chat_send_packet(int type, uint16_t seq, const unsigned char *data, int len)
{
    unsigned char pkt[CHAT_PKT_MAX];
    int total = mc_build(pkt, type, seq, data, len);
    ssize_t r;

    if (g_reply_source && g_last_src_len > 0) {
        if (g_family == 4 && s4 >= 0) {
            r = sendto(s4, pkt, (size_t)total, 0, (struct sockaddr *)&g_last_src, g_last_src_len);
        } else if (g_family == 6 && s6 >= 0) {
            r = sendto(s6, pkt, (size_t)total, 0, (struct sockaddr *)&g_last_src, g_last_src_len);
        } else {
            return;
        }
    } else if (g_family == 4 && s4 >= 0) {
        r = sendto(s4, pkt, (size_t)total, 0, (struct sockaddr *)&g_tgt4, sizeof(g_tgt4));
    } else if (g_family == 6 && s6 >= 0) {
        r = sendto(s6, pkt, (size_t)total, 0, (struct sockaddr *)&g_tgt6, sizeof(g_tgt6));
    } else {
        return;
    }
    if (r < 0) fprintf(stderr, "\n[send error: %s]\n", strerror(errno));
}

static int source_matches(struct sockaddr_storage *ss)
{
    if (g_any_source) return 1;
    if (g_family == 4) {
        struct sockaddr_in *a = (struct sockaddr_in *)ss;
        return a->sin_addr.s_addr == g_peer4.sin_addr.s_addr;
    } else {
        struct sockaddr_in6 *a = (struct sockaddr_in6 *)ss;
        return memcmp(&a->sin6_addr, &g_peer6.sin6_addr, 16) == 0;
    }
}

static void handle_datagram(unsigned char *buf, int n, struct sockaddr_storage *ss)
{
    int type = 0, plen = 0;
    uint16_t seq = 0;

    if (n < CHAT_HDR || n > CHAT_PKT_MAX) return;
    if (memcmp(buf, "MCHT", 4) != 0) return;
    if (!source_matches(ss)) return;
    if (mc_parse(buf, n, &type, &seq, &plen) != 0) return;
    if (g_reply_source && ((g_family == 4 && ss->ss_family == AF_INET) ||
                           (g_family == 6 && ss->ss_family == AF_INET6))) {
        g_last_src = *ss;
        g_last_src_len = (g_family == 4) ? (socklen_t)sizeof(struct sockaddr_in)
                                         : (socklen_t)sizeof(struct sockaddr_in6);
    }

    if (g_state == ST_WAITING) {
        g_state = ST_PAIRED;
        mc_seen_clear(&g_seen);
        log_line("");
        log_line("*** PAIRED — 已配对（仅文字，不支持传文件）***");
        printf("> "); fflush(stdout);
    }
    if (type == T_HELLO) return;

    if (type == T_MSG) {
        char text[CHAT_MAX_DATA + 1];
        if (!mc_seen_put(&g_seen, seq)) {
            memcpy(text, buf + CHAT_HDR, (size_t)plen);
            text[plen] = '\0';
            printf("\n对方: %s\n> ", text);
            fflush(stdout);
        }
        chat_send_packet(T_ACK, seq, NULL, 0);
    } else if (type == T_ACK) {
        int i;
        for (i = 0; i < 4; i++)
            if (g_pend[i].used && g_pend[i].seq == seq) {
                g_pend[i].used = 0;
                printf("\n[已送达 seq=%u]\n> ", (unsigned)seq);
                fflush(stdout);
            }
    }
}

static void send_text(const char *line)
{
    int slen = (int)strlen(line);
    int cut, slot = -1, i;

    if (g_state != ST_PAIRED) {
        log_line("[尚未配对] 请等待对方也填入你这一侧的地址。");
        return;
    }
    if (slen == 0) return;
    for (i = 0; i < 4; i++) if (!g_pend[i].used) { slot = i; break; }
    if (slot < 0) { log_line("[待确认消息过多，请稍候]"); return; }

    cut = mc_utf8_clip(line, CHAT_MAX_DATA);
    g_pend[slot].used = 1;
    g_pend[slot].seq = g_seq++;
    g_pend[slot].len = cut;
    g_pend[slot].tries = 1;
    g_pend[slot].next_ms = now_ms() + 500;
    memcpy(g_pend[slot].text, line, (size_t)cut);
    g_pend[slot].text[cut] = '\0';

    printf("我: %s\n", g_pend[slot].text);
    if (cut < slen) log_line("（超长部分已截断，单条最多 120 字节）");
    chat_send_packet(T_MSG, g_pend[slot].seq,
                     (const unsigned char *)g_pend[slot].text, cut);
}

static void tick(void)
{
    static long long last_hello = 0;
    long long now = now_ms();
    int i;

    if (g_state == ST_WAITING) {
        if (last_hello == 0 || now - last_hello >= 500) {
            chat_send_packet(T_HELLO, 0, NULL, 0);
            last_hello = now;
        }
    } else if (g_state == ST_PAIRED) {
        if (last_hello == 0 || now - last_hello >= 2000) {
            chat_send_packet(T_HELLO, 0, NULL, 0);
            last_hello = now;
        }
        for (i = 0; i < 4; i++) {
            if (!g_pend[i].used) continue;
            if (now < g_pend[i].next_ms) continue;
            if (g_pend[i].tries >= 6) {
                g_pend[i].used = 0;
                printf("\n[发送失败：对方未确认 seq=%u]\n> ", (unsigned)g_pend[i].seq);
                fflush(stdout);
            } else {
                g_pend[i].tries++;
                g_pend[i].next_ms = now + 500;
                chat_send_packet(T_MSG, g_pend[i].seq,
                                 (const unsigned char *)g_pend[i].text, g_pend[i].len);
            }
        }
    }
}

int main(int argc, char **argv)
{
    const char *peer_arg = NULL, *bind_arg = NULL, *target_arg = NULL;
    int list_only = 0;
    char peer_buf[256];
    int i;

    setvbuf(stdout, NULL, _IOLBF, 0);

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--bind") == 0 && i + 1 < argc) bind_arg = argv[++i];
        else if (strcmp(argv[i], "--target") == 0 && i + 1 < argc) target_arg = argv[++i];
        else if (strcmp(argv[i], "--any-source") == 0) g_any_source = 1;
        else if (strcmp(argv[i], "--reply-source") == 0) g_reply_source = 1;
        else if (strcmp(argv[i], "--list") == 0) list_only = 1;
        else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            printf("Usage: %s <peer IPv4/IPv6> [--bind ADDR] [--target ADDR[:PORT]] [--any-source] [--reply-source] [--list]\n", argv[0]);
            return 0;
        }
        else if (peer_arg == NULL) peer_arg = argv[i];
        else { fprintf(stderr, "unknown arg: %s\n", argv[i]); return 2; }
    }

    printf("MiniOS Chat — Linux terminal edition (text only, UDP %d)\n", CHAT_PORT);
    printf("-----------------------------------------------------------\n");
    list_local_addrs();
    if (list_only) return 0;
    if (peer_arg == NULL) {
        fprintf(stderr, "missing peer address. Usage: %s <peer IPv4/IPv6>\n", argv[0]);
        return 2;
    }
    snprintf(peer_buf, sizeof(peer_buf), "%s", peer_arg);
    if (parse_addr(peer_buf, &g_family, &g_peer4, &g_peer6) != 0) {
        fprintf(stderr, "invalid peer address: %s\n", peer_arg);
        return 2;
    }
    /* 默认发送目标就是对方地址:51515 */
    g_tgt4 = g_peer4;
    g_tgt6 = g_peer6;
    if (target_arg) {
        int tfam = 0, port = 0;
        char host[256];
        struct sockaddr_in t4; struct sockaddr_in6 t6;
        memset(&t4, 0, sizeof(t4)); memset(&t6, 0, sizeof(t6));
        /* 支持 "addr:port" / "[v6]:port" / 裸地址 */
        if (target_arg[0] == '[') {
            const char *rb = strchr(target_arg, ']');
            if (!rb) { fprintf(stderr, "bad target: %s\n", target_arg); return 2; }
            size_t hl = (size_t)(rb - target_arg - 1);
            if (hl >= sizeof(host)) return 2;
            memcpy(host, target_arg + 1, hl); host[hl] = '\0';
            if (rb[1] == ':') port = atoi(rb + 2);
        } else if (strchr(target_arg, ':') && strchr(target_arg, ':') == strrchr(target_arg, ':')) {
            const char *c = strchr(target_arg, ':');
            size_t hl = (size_t)(c - target_arg);
            if (hl >= sizeof(host)) return 2;
            memcpy(host, target_arg, hl); host[hl] = '\0';
            port = atoi(c + 1);
        } else {
            snprintf(host, sizeof(host), "%s", target_arg);
        }
        if (parse_addr(host, &tfam, &t4, &t6) != 0) { fprintf(stderr, "invalid target: %s\n", target_arg); return 2; }
        if (tfam != g_family) { fprintf(stderr, "target family mismatch\n"); return 2; }
        g_tgt4 = t4; g_tgt6 = t6;
        if (port > 0 && port < 65536) { g_tgt4.sin_port = htons((uint16_t)port); g_tgt6.sin6_port = htons((uint16_t)port); }
    }

    if (make_sockets(bind_arg) != 0) return 1;

    printf("Peer: %s\n", peer_arg);
    g_state = ST_WAITING;
    printf("Waiting for the other side... (both sides must enter each other's address)\n");
    printf("Type a message and press Enter to send; /quit to exit.\n> ");
    fflush(stdout);

    {
        char inbuf[1024];
        int inlen = 0;
        for (;;) {
            struct pollfd pfds[2];
            int nf = 0;
            int sock_r = (g_family == 4) ? s4 : s6;
            long long t0, elapsed;
            int timeout_ms;

            pfds[nf].fd = sock_r; pfds[nf].events = POLLIN; pfds[nf].revents = 0; nf++;
            pfds[nf].fd = STDIN_FILENO; pfds[nf].events = POLLIN; pfds[nf].revents = 0; nf++;

            t0 = now_ms();
            int pr = poll(pfds, (nfds_t)nf, 100);
            (void)pr;
            elapsed = now_ms() - t0;
            timeout_ms = 100 - (int)elapsed; if (timeout_ms < 1) timeout_ms = 1;
            (void)timeout_ms;

            if (pfds[0].revents & POLLIN) {
                struct sockaddr_storage ss;
                socklen_t sl = sizeof(ss);
                unsigned char buf[1500];
                ssize_t n = recvfrom(sock_r, buf, sizeof(buf), 0, (struct sockaddr *)&ss, &sl);
                if (n > 0) handle_datagram(buf, (int)n, &ss);
            }
            if (pfds[1].revents & (POLLIN | POLLHUP)) {
                char tmp[256];
                ssize_t n = read(STDIN_FILENO, tmp, sizeof(tmp));
                if (n <= 0) { /* stdin closed */
                    if (inlen > 0) { inbuf[inlen] = '\0'; send_text(inbuf); inlen = 0; }
                    break;
                }
                for (ssize_t k = 0; k < n; k++) {
                    char c = tmp[k];
                    if (c == '\n' || c == '\r') {
                        if (inlen == 0) continue;
                        inbuf[inlen] = '\0';
                        inlen = 0;
                        if (strcmp(inbuf, "/quit") == 0 || strcmp(inbuf, "/exit") == 0) {
                            printf("\nbye\n");
                            return 0;
                        }
                        send_text(inbuf);
                        printf("> "); fflush(stdout);
                    } else if (inlen < (int)sizeof(inbuf) - 1) {
                        inbuf[inlen++] = c;
                    }
                }
            }
            tick();
        }
    }
    return 0;
}
