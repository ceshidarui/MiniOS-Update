#include "chat.h"
#include "net.h"
#include "nic.h"
#include "vga.h"
#include "keyboard.h"
#include "ime.h"
#include "lang.h"
#include "string.h"

/*
 * LanChat: text-only chat over UDP (port 51515).
 *
 * Both sides type the other side's IPv4 address or IPv6 link-local address.
 * Each side sends HELLO periodically; as soon as a valid packet arrives from
 * the expected peer the two are paired.  Text messages are acknowledged and
 * retransmitted a few times.  There is deliberately no file transfer path.
 */

#define CHAT_HDR        12
#define CHAT_MAX_DATA   120
#define CHAT_PKT_MAX    (CHAT_HDR + CHAT_MAX_DATA)
#define CHAT_LOG_LINES  15
#define CHAT_INPUT_MAX  110
#define CHAT_PEER_MAX   64
#define CHAT_INPUT_CELLS 68

#define CHAT_T_HELLO    1
#define CHAT_T_MSG      2
#define CHAT_T_ACK      3

#define CHAT_S_YOU      0
#define CHAT_S_PEER     1
#define CHAT_S_SYSTEM   2

#define CHAT_INPUT_ROW  22
#define CHAT_STATUS_ROW 23
#define CHAT_IME_ROW    24

#define CHAT_TOP_ROW    5

enum { CHAT_SETUP = 0, CHAT_WAITING = 1, CHAT_PAIRED = 2 };

static int chat_state;
static int peer_family;            /* 4 or 6 */
static uint32_t peer_ip4;
static uint8_t peer_ip6[16];
static char peer_text[CHAT_PEER_MAX];

static char setup_input[CHAT_PEER_MAX];
static int setup_len;
static char msg_input[CHAT_INPUT_MAX];
static int msg_len;

static char log_text[CHAT_LOG_LINES][CHAT_MAX_DATA + 4];
static uint8_t log_from[CHAT_LOG_LINES];
static int log_count;

static uint16_t next_seq = 1;
static uint16_t ack_seq;
static int ack_valid;
static uint16_t seen_seq[8];
static int seen_count;

struct ChatPending {
    int used;
    uint16_t seq;
    uint8_t len;
    uint8_t tries;
    uint32_t next_ms;
    char text[CHAT_MAX_DATA + 1];
};
static struct ChatPending pending[4];

/* ---- tiny helpers ----------------------------------------------------- */

static uint16_t cget16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static void cput16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void chat_fill_row(int row, char c, uint8_t color)
{
    vga_fill_rect(row, 0, 1, VGA_WIDTH, c, color);
}

static void chat_status(const char *text)
{
    chat_fill_row(CHAT_STATUS_ROW, ' ', 0x07);
    vga_draw_string(CHAT_STATUS_ROW, 0, text, 0x0E);
}

static int text_cells(const char *s)
{
    int cells = 0;
    const unsigned char *p = (const unsigned char *)s;

    while (*p != '\0') {
        if (*p < 0x80) {
            p++;
            cells++;
        } else if (*p >= 0xF0) {
            p += 4;
            cells += 2;
        } else if (*p >= 0xE0) {
            p += 3;
            cells += 2;
        } else if (*p >= 0xC0) {
            p += 2;
            cells += 2;
        } else {
            p++;
            cells++;
        }
    }
    return cells;
}

static void input_backspace(char *buf, int *len)
{
    if (*len <= 0) {
        return;
    }
    (*len)--;
    while (*len > 0 && (((unsigned char)buf[*len]) & 0xC0) == 0x80) {
        (*len)--;
    }
}

static int input_append(char *buf, int *len, int max, const char *extra)
{
    int elen = (int)strlen(extra);
    int current_cells = text_cells(buf);
    const unsigned char *p = (const unsigned char *)extra;
    int used = 0;

    while (*p != '\0') {
        int bytes = 1;
        int cells = 1;

        if (*p >= 0xF0) {
            bytes = 4;
            cells = 2;
        } else if (*p >= 0xE0) {
            bytes = 3;
            cells = 2;
        } else if (*p >= 0xC0) {
            bytes = 2;
            cells = 2;
        }
        if (*len + bytes >= max) {
            break;
        }
        if (current_cells + cells > CHAT_INPUT_CELLS) {
            break;
        }
        for (used = 0; used < bytes; used++) {
            if (p[used] == '\0') {
                break;
            }
            buf[(*len)++] = (char)p[used];
        }
        buf[*len] = '\0';
        current_cells += cells;
        p += bytes;
        (void)elen;
    }
    return *len;
}

/* ---- drawing ---------------------------------------------------------- */

static void chat_draw_title(void)
{
    const char *title = tr(" MiniOS Chat - text only (file transfer is not supported) ",
                           " MiniOS 聊天 - 仅文字（不支持传文件） ");
    chat_fill_row(0, ' ', 0x70);
    vga_draw_string(0, 1, title, 0x70);
    chat_fill_row(24, ' ', 0x07);
}

static void chat_draw_local_info(void)
{
    char ip4[48];
    char ip6[48];
    char line[128];
    uint8_t local6[16];

    chat_fill_row(1, ' ', 0x07);
    chat_fill_row(2, ' ', 0x07);
    if (net_have_ip()) {
        net_ip_to_str(net_local_ip(), ip4);
    } else {
        strcpy(ip4, tr("not set (press D for DHCP)", "未设置（按 D 获取 DHCP）"));
    }
    if (net_have_ip6()) {
        net_local_ip6(local6);
        net_ip6_to_str(local6, ip6);
    } else {
        strcpy(ip6, tr("unavailable", "不可用"));
    }
    strcpy(line, tr("Your IPv4: ", "本机 IPv4："));
    strcat(line, ip4);
    vga_draw_string(1, 1, line, 0x0A);
    strcpy(line, tr("Your IPv6: ", "本机 IPv6："));
    strcat(line, ip6);
    vga_draw_string(2, 1, line, 0x0A);
}

static void chat_draw_setup(void)
{
    chat_fill_row(4, ' ', 0x07);
    chat_fill_row(5, ' ', 0x07);
    chat_fill_row(6, ' ', 0x07);
    chat_fill_row(7, ' ', 0x07);
    vga_draw_string(4, 1, tr("Enter the other computer's IPv4 or IPv6 address:",
                             "请输入对方电脑的 IPv4 或 IPv6 地址："), 0x07);
    vga_draw_string(5, 1, tr("Both sides must enter each other's address to pair.",
                             "双方都要填对方的地址才能配对。"), 0x07);
    vga_draw_string(6, 1, "> ", 0x0A);
    vga_draw_string(6, 3, setup_input, 0x07);
    vga_draw_string(7, 1, tr("Enter=next   Esc=exit   D (empty line)=run DHCPv4",
                             "回车=下一步   Esc=退出   空行按 D=运行 DHCPv4"), 0x07);
    vga_set_cursor(6, 3 + text_cells(setup_input));
}

static void chat_draw_waiting(void)
{
    char line[110];

    chat_fill_row(4, ' ', 0x07);
    chat_fill_row(5, ' ', 0x07);
    chat_fill_row(6, ' ', 0x07);
    chat_fill_row(7, ' ', 0x07);
    strcpy(line, tr("Peer: ", "对方："));
    strcat(line, peer_text);
    vga_draw_string(4, 1, line, 0x0E);
    vga_draw_string(6, 1, tr("Waiting for the other side...", "等待对方响应……"), 0x0A);
    vga_draw_string(7, 1, tr("Both sides must enter each other's address. Esc=cancel.",
                             "双方都必须填对方地址。Esc=取消。"), 0x07);
    vga_set_cursor(24, 0);
}

static void chat_draw_log(void)
{
    int i;

    for (i = 0; i < CHAT_LOG_LINES; i++) {
        int row = CHAT_TOP_ROW + i;
        const char *prefix = "";
        uint8_t color = 0x07;

        chat_fill_row(row, ' ', 0x07);
        if (i >= log_count) {
            continue;
        }
        if (log_from[i] == CHAT_S_YOU) {
            prefix = tr("You: ", "我：");
            color = 0x0A;
        } else if (log_from[i] == CHAT_S_PEER) {
            prefix = tr("Peer: ", "对方：");
            color = 0x0E;
        } else {
            color = 0x0C;
        }
        vga_draw_string(row, 1, prefix, 0x70);
        vga_draw_string(row, 1 + text_cells(prefix), log_text[i], color);
    }
}

static void chat_draw_msg_input(void)
{
    chat_fill_row(CHAT_INPUT_ROW, ' ', 0x07);
    vga_draw_string(CHAT_INPUT_ROW, 1, "> ", 0x0A);
    vga_draw_string(CHAT_INPUT_ROW, 3, msg_input, 0x07);
    vga_set_cursor(CHAT_INPUT_ROW, 3 + text_cells(msg_input));
}

static void chat_draw_paired(void)
{
    char line[110];

    chat_fill_row(1, ' ', 0x07);
    chat_fill_row(2, ' ', 0x07);
    chat_fill_row(3, ' ', 0x07);
    chat_fill_row(4, ' ', 0x07);
    chat_draw_local_info();
    strcpy(line, tr("Peer: ", "对方："));
    strcat(line, peer_text);
    strcat(line, tr("   [PAIRED]", "   [已配对]"));
    vga_draw_string(3, 1, line, 0x0E);
    chat_fill_row(4, '-', 0x07);
    chat_draw_log();
    chat_fill_row(20, '-', 0x07);
    chat_fill_row(21, ' ', 0x07);
    vga_draw_string(21, 1, tr("Enter=send   Esc=exit   Ctrl+Space=IME",
                              "回车=发送   Esc=退出   Ctrl+空格=拼音输入"), 0x07);
    chat_draw_msg_input();
    chat_fill_row(CHAT_STATUS_ROW, ' ', 0x07);
}

static void chat_draw_all(void)
{
    vga_fill_rect(0, 0, VGA_HEIGHT, VGA_WIDTH, ' ', 0x07);
    chat_draw_title();
    if (chat_state == CHAT_SETUP) {
        chat_draw_local_info();
        chat_draw_setup();
        chat_status("");
    } else if (chat_state == CHAT_WAITING) {
        chat_draw_local_info();
        chat_draw_waiting();
        chat_status("");
    } else {
        chat_draw_paired();
    }
    vga_set_color(0x07);
}

static void chat_log_clear(void)
{
    log_count = 0;
}

static void chat_log_add(int from, const char *text)
{
    int i;
    int n;

    if (log_count >= CHAT_LOG_LINES) {
        for (i = 1; i < CHAT_LOG_LINES; i++) {
            memcpy(log_text[i - 1], log_text[i], sizeof(log_text[0]));
            log_from[i - 1] = log_from[i];
        }
        log_count = CHAT_LOG_LINES - 1;
    }
    n = (int)strlen(text);
    if (n > CHAT_MAX_DATA) {
        n = CHAT_MAX_DATA;
    }
    memcpy(log_text[log_count], text, (uint32_t)n);
    log_text[log_count][n] = '\0';
    log_from[log_count] = (uint8_t)from;
    log_count++;
    if (chat_state == CHAT_PAIRED) {
        chat_draw_log();
    }
}

/* ---- protocol --------------------------------------------------------- */

static void chat_send_packet(uint8_t type, uint16_t seq,
                             const uint8_t *data, uint32_t len)
{
    uint8_t pkt[CHAT_PKT_MAX];

    if (len > CHAT_MAX_DATA) {
        return;
    }
    memcpy(pkt, "MCHT", 4);
    pkt[4] = type;
    pkt[5] = 0;
    cput16(pkt + 6, seq);
    cput16(pkt + 8, (uint16_t)len);
    pkt[10] = 0;
    pkt[11] = 0;
    if (len > 0 && data != 0) {
        memcpy(pkt + CHAT_HDR, data, len);
    }
    if (peer_family == 4) {
        (void)net_udp_send(net_local_ip(), peer_ip4, CHAT_PORT, CHAT_PORT,
                           pkt, CHAT_HDR + len);
    } else if (peer_family == 6) {
        (void)net_udp6_send(peer_ip6, CHAT_PORT, CHAT_PORT,
                            pkt, CHAT_HDR + len);
    }
}

void chat_udp_input(int family, const void *src_addr,
                    uint16_t src_port, uint16_t dst_port,
                    const uint8_t *data, uint32_t len)
{
    uint8_t type;
    uint16_t seq;
    uint16_t plen;

    (void)dst_port;
    if (chat_state == CHAT_SETUP || family != peer_family) {
        return;
    }
    if (src_port != CHAT_PORT || len < CHAT_HDR || len > CHAT_PKT_MAX) {
        return;
    }
    if (data[0] != 'M' || data[1] != 'C' || data[2] != 'H' || data[3] != 'T') {
        return;
    }
    if (family == 4) {
        uint32_t ip = *(const uint32_t *)src_addr;

        if (ip != peer_ip4) {
            return;
        }
    } else if (family == 6) {
        if (memcmp(src_addr, peer_ip6, 16) != 0) {
            return;
        }
    } else {
        return;
    }
    plen = cget16(data + 8);
    if (plen > CHAT_MAX_DATA || (uint32_t)plen > len - CHAT_HDR) {
        return;
    }
    type = data[4];
    seq = cget16(data + 6);

    if (chat_state == CHAT_WAITING) {
        /* First valid packet from the peer completes pairing. */
        chat_state = CHAT_PAIRED;
        chat_log_clear();
        seen_count = 0;
        chat_draw_paired();
        chat_log_add(CHAT_S_SYSTEM, tr("Paired. Text-only chat (no file transfer).",
                                       "已配对。仅支持文字聊天（不支持传文件）。"));
        chat_status(tr("Paired!", "已配对！"));
    }
    if (type == CHAT_T_HELLO) {
        return;
    }
    if (type == CHAT_T_MSG) {
        char text[CHAT_MAX_DATA + 1];
        int i;
        int duplicate = 0;

        ack_seq = seq;
        ack_valid = 1;
        if (plen == 0) {
            return;
        }
        for (i = 0; i < seen_count; i++) {
            if (seen_seq[i] == seq) {
                duplicate = 1;
                break;
            }
        }
        if (duplicate) {
            return;
        }
        if (seen_count < 8) {
            seen_seq[seen_count++] = seq;
        } else {
            for (i = 1; i < 8; i++) {
                seen_seq[i - 1] = seen_seq[i];
            }
            seen_seq[7] = seq;
        }
        memcpy(text, data + CHAT_HDR, plen);
        text[plen] = '\0';
        chat_log_add(CHAT_S_PEER, text);
    } else if (type == CHAT_T_ACK) {
        int i;
        int left = 0;

        for (i = 0; i < 4; i++) {
            if (pending[i].used && pending[i].seq == seq) {
                pending[i].used = 0;
            }
            if (pending[i].used) {
                left = 1;
            }
        }
        if (!left && chat_state == CHAT_PAIRED) {
            chat_status(tr("Delivered.", "已送达。"));
        }
    }
}

static void chat_send_message(const char *text, int len)
{
    int i;
    int slot = -1;

    for (i = 0; i < 4; i++) {
        if (!pending[i].used) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        chat_status(tr("Too many unacknowledged messages, wait a moment.",
                       "未确认的消息太多，请稍候。"));
        return;
    }
    if (next_seq == 0) {
        next_seq = 1;
    }
    pending[slot].used = 1;
    pending[slot].seq = next_seq++;
    pending[slot].len = (uint8_t)len;
    pending[slot].tries = 1;
    pending[slot].next_ms = net_millis() + 500u;
    memcpy(pending[slot].text, text, (uint32_t)len);
    pending[slot].text[len] = '\0';

    chat_log_add(CHAT_S_YOU, text);
    chat_send_packet(CHAT_T_MSG, pending[slot].seq,
                     (const uint8_t *)text, (uint32_t)len);
    chat_status(tr("Sent, waiting for acknowledgement...", "已发送，等待对方确认……"));
}

/* ---- key handling ----------------------------------------------------- */

static void chat_setup_key(int c)
{
    if (c == KEY_ESC) {
        chat_state = -1;
        return;
    }
    if (c == '\n') {
        char line[CHAT_PEER_MAX];
        int i;

        if (setup_len == 0) {
            return;
        }
        for (i = 0; i < setup_len; i++) {
            line[i] = setup_input[i];
            if (line[i] >= 'A' && line[i] <= 'F') {
                line[i] = (char)(line[i] - 'A' + 'a');
            }
        }
        line[setup_len] = '\0';
        if (strchr(line, ':') != 0) {
            if (!net_have_ip6()) {
                chat_status(tr("No IPv6 address available (no network card?).",
                               "没有可用的 IPv6 地址（没有网卡？）。"));
                return;
            }
            if (net_parse_ip6(line, peer_ip6) != 0) {
                chat_status(tr("Invalid IPv6 address.", "IPv6 地址格式不对。"));
                return;
            }
            peer_family = 6;
            net_ip6_to_str(peer_ip6, peer_text);
        } else {
            if (!net_have_ip()) {
                chat_status(tr("No local IPv4 address. Press D on an empty line for DHCP.",
                               "本机还没有 IPv4 地址：清空输入按 D 运行 DHCP。"));
                return;
            }
            if (net_parse_ip(line, &peer_ip4) != 0) {
                chat_status(tr("Invalid IPv4 or IPv6 address.", "IPv4 / IPv6 地址格式不对。"));
                return;
            }
            peer_family = 4;
            net_ip_to_str(peer_ip4, peer_text);
        }
        chat_state = CHAT_WAITING;
        chat_draw_all();
        return;
    }
    if (c == '\b') {
        input_backspace(setup_input, &setup_len);
        chat_draw_setup();
        return;
    }
    if ((c == 'd' || c == 'D') && setup_len == 0) {
        chat_status(tr("Running DHCPv4...", "正在运行 DHCPv4……"));
        if (net_dhcp() == 0) {
            chat_draw_all();
            chat_status(tr("DHCPv4 succeeded.", "DHCPv4 成功。"));
        } else {
            chat_draw_all();
            chat_status(tr("DHCPv4 failed: no server answered. IPv6 still works.",
                           "DHCPv4 失败：没有服务器响应。IPv6 仍可用。"));
        }
        return;
    }
    if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
        (c >= 'A' && c <= 'F') || c == ':' || c == '.') {
        if (setup_len < CHAT_PEER_MAX - 1) {
            setup_input[setup_len++] = (char)c;
            setup_input[setup_len] = '\0';
            chat_draw_setup();
        }
    }
}

static void chat_paired_key(int c)
{
    if (c == KEY_ESC) {
        chat_state = -1;
        return;
    }
    if (c == KEY_CTRL_SPACE) {
        int on = ime_toggle();

        if (on) {
            ime_render_bar(CHAT_IME_ROW);
            chat_status(tr("IME on (Ctrl+Space toggles).", "中文输入已开启（Ctrl+空格 切换）。"));
        } else {
            ime_clear_bar(CHAT_IME_ROW);
            chat_status(tr("IME off.", "中文输入已关闭。"));
        }
        chat_draw_all();
        if (on) {
            ime_render_bar(CHAT_IME_ROW);
        }
        return;
    }
    if (ime_active()) {
        char commit[24];
        int consumed = ime_feed(c, commit, sizeof(commit));

        if (consumed) {
            int commit_len = 0;
            int passthrough;

            while (commit[commit_len] != '\0') {
                commit_len++;
            }
            if (commit_len > 0) {
                input_append(msg_input, &msg_len, sizeof(msg_input), commit);
            }
            passthrough = ime_take_passthrough();
            if (passthrough >= 0) {
                if (passthrough == '\b') {
                    input_backspace(msg_input, &msg_len);
                } else if (passthrough >= 32 && passthrough < 127) {
                    char one[2];

                    one[0] = (char)passthrough;
                    one[1] = '\0';
                    input_append(msg_input, &msg_len, sizeof(msg_input), one);
                }
            }
            chat_draw_msg_input();
            if (ime_composing()) {
                vga_ime_prepare_bar();
            }
            ime_render_bar(CHAT_IME_ROW);
            return;
        }
        /* not consumed: fall through to normal editing */
    }
    if (c == '\n') {
        if (msg_len > 0) {
            chat_send_message(msg_input, msg_len);
            msg_len = 0;
            msg_input[0] = '\0';
            chat_draw_msg_input();
        }
    } else if (c == '\b') {
        input_backspace(msg_input, &msg_len);
        chat_draw_msg_input();
    } else if (c >= 32 && c < 127) {
        char one[2];

        one[0] = (char)c;
        one[1] = '\0';
        input_append(msg_input, &msg_len, sizeof(msg_input), one);
        chat_draw_msg_input();
    }
}

/* ---- main entry ------------------------------------------------------- */

void chat_run(void)
{
    uint32_t last_hello = 0;
    int i;

    chat_state = CHAT_SETUP;
    peer_family = 0;
    peer_ip4 = 0;
    memset(peer_ip6, 0, sizeof(peer_ip6));
    peer_text[0] = '\0';
    setup_len = 0;
    setup_input[0] = '\0';
    msg_len = 0;
    msg_input[0] = '\0';
    log_count = 0;
    next_seq = 1;
    ack_valid = 0;
    seen_count = 0;
    for (i = 0; i < 4; i++) {
        pending[i].used = 0;
    }

    keyboard_flush();
    ime_clear_bar(CHAT_IME_ROW);
    vga_clear();
    chat_draw_all();

    if (!nic_present()) {
        chat_status(tr("No supported network card detected. Press Esc to return.",
                       "没有检测到受支持的网卡，按 Esc 返回。"));
    }

    while (chat_state >= 0) {
        int c = keyboard_poll_char();
        uint32_t now;

        net_pump_once();
        now = net_millis();

        if (ack_valid) {
            ack_valid = 0;
            chat_send_packet(CHAT_T_ACK, ack_seq, 0, 0);
        }
        if (chat_state == CHAT_WAITING) {
            if (last_hello == 0 || now - last_hello >= 500u) {
                chat_send_packet(CHAT_T_HELLO, 0, 0, 0);
                last_hello = now;
            }
        } else if (chat_state == CHAT_PAIRED) {
            if (last_hello == 0 || now - last_hello >= 2000u) {
                chat_send_packet(CHAT_T_HELLO, 0, 0, 0);
                last_hello = now;
            }
            for (i = 0; i < 4; i++) {
                if (pending[i].used && (int32_t)(now - pending[i].next_ms) >= 0) {
                    if (pending[i].tries >= 6) {
                        pending[i].used = 0;
                        chat_log_add(CHAT_S_SYSTEM, tr("Send failed: no acknowledgement from peer.",
                                                   "发送失败：对方没有确认。"));
                        chat_status(tr("Send failed (no acknowledgement).", "发送失败（未收到确认）。"));
                    } else {
                        pending[i].tries++;
                        pending[i].next_ms = now + 500u;
                        chat_send_packet(CHAT_T_MSG, pending[i].seq,
                                         (const uint8_t *)pending[i].text,
                                         pending[i].len);
                    }
                }
            }
        }

        if (c >= 0) {
            if (chat_state == CHAT_SETUP) {
                chat_setup_key(c);
            } else if (chat_state == CHAT_WAITING) {
                if (c == KEY_ESC) {
                    chat_state = CHAT_SETUP;
                    chat_draw_all();
                }
            } else if (chat_state == CHAT_PAIRED) {
                chat_paired_key(c);
            }
        } else {
            net_idle();
        }
    }

    ime_clear_bar(CHAT_IME_ROW);
    vga_set_color(0x07);
}
