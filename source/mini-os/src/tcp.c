#include "tcp.h"
#include "net.h"
#include "string.h"
#include "serial.h"

/*
 * Polled TCP client.  Deliberately small: two connection slots, fixed MSS,
 * no options beyond MSS, retransmission by whole-segment resend.
 */

#define TCP_FIN 0x01u
#define TCP_SYN 0x02u
#define TCP_RST 0x04u
#define TCP_PSH 0x08u
#define TCP_ACK 0x10u

#define TCP_MSS       1460u
#define IP_PROTO_TCP  6u

#define ST_FREE  0
#define ST_SYN   1
#define ST_ESTAB 2
#define ST_CLOSE 3

struct tcp_conn {
    int      used;
    int      state;
    uint32_t rip;
    uint16_t rport;
    uint16_t lport;
    uint32_t iss;
    uint32_t snd_una;
    uint32_t snd_nxt;
    uint32_t rcv_nxt;
    int      got_fin;
    int      failed;
    uint8_t  rx[TCP_RX_BUFFER];
    uint32_t rx_len;
};

static struct tcp_conn conns[2];
static uint16_t next_port = 40100;
static uint8_t seg_buf[1600];

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static uint32_t rd32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static uint16_t tcp_checksum(uint32_t src, uint32_t dst,
                            const uint8_t *seg, uint32_t len)
{
    uint32_t sum = 0;
    uint32_t i;

    sum += (src >> 16) & 0xFFFFu;
    sum += src & 0xFFFFu;
    sum += (dst >> 16) & 0xFFFFu;
    sum += dst & 0xFFFFu;
    sum += IP_PROTO_TCP;
    sum += len;

    for (i = 0; i + 1 < len; i += 2) {
        sum += ((uint32_t)seg[i] << 8) | seg[i + 1];
    }
    if (len & 1u) {
        sum += (uint32_t)seg[len - 1] << 8;
    }
    while (sum >> 16) {
        sum = (sum & 0xFFFFu) + (sum >> 16);
    }
    return (uint16_t)(~sum);
}

static struct tcp_conn *find_conn(uint32_t rip, uint16_t rport, uint16_t lport)
{
    int i;

    for (i = 0; i < 2; i++) {
        if (conns[i].used && conns[i].rip == rip &&
            conns[i].rport == rport && conns[i].lport == lport) {
            return &conns[i];
        }
    }
    return 0;
}

static int tcp_emit(struct tcp_conn *c, uint8_t flags,
                    uint32_t seq, uint32_t ack,
                    const uint8_t *data, uint32_t len,
                    const uint8_t *opts, uint32_t opt_len)
{
    uint32_t header_len = 20u + opt_len;
    uint16_t window;

    if (header_len + len > sizeof(seg_buf) || (header_len & 3u)) {
        return -1;
    }

    memset(seg_buf, 0, header_len);
    wr16(seg_buf + 0, c->lport);
    wr16(seg_buf + 2, c->rport);
    wr32(seg_buf + 4, seq);
    wr32(seg_buf + 8, ack);
    seg_buf[12] = (uint8_t)((header_len / 4u) << 4);
    seg_buf[13] = flags;

    window = (uint16_t)(TCP_RX_BUFFER - c->rx_len);
    wr16(seg_buf + 14, window);
    wr16(seg_buf + 16, 0);  /* checksum placeholder */
    wr16(seg_buf + 18, 0);  /* urgent pointer */

    if (opt_len) {
        memcpy(seg_buf + 20, opts, opt_len);
    }
    if (len) {
        memcpy(seg_buf + header_len, data, len);
    }

    wr16(seg_buf + 16,
         tcp_checksum(net_local_ip(), c->rip, seg_buf, header_len + len));

    return net_ip_send(c->rip, IP_PROTO_TCP, seg_buf, header_len + len);
}

static void tcp_ack(struct tcp_conn *c, uint8_t extra)
{
    tcp_emit(c, (uint8_t)(TCP_ACK | extra), c->snd_nxt, c->rcv_nxt, 0, 0, 0, 0);
}

void tcp_input(uint32_t src_ip, uint32_t dst_ip,
               const uint8_t *pkt, uint32_t len)
{
    struct tcp_conn *c;
    uint16_t sport;
    uint16_t dport;
    uint32_t seq;
    uint32_t ack;
    uint32_t header_len;
    uint8_t flags;
    uint32_t data_len;
    const uint8_t *data;

    (void)dst_ip;
    if (len < 20) {
        return;
    }
    sport = rd16(pkt + 0);
    dport = rd16(pkt + 2);
    seq = rd32(pkt + 4);
    ack = rd32(pkt + 8);
    header_len = (uint32_t)(pkt[12] >> 4) * 4u;
    flags = pkt[13];

    if (header_len < 20u || header_len > len) {
        return;
    }
    data = pkt + header_len;
    data_len = len - header_len;

    c = find_conn(src_ip, sport, dport);
    if (c == 0) {
        return;
    }

    if (flags & TCP_RST) {
        c->failed = 1;
        c->state = ST_CLOSE;
        return;
    }

    /* Our SYN was answered. */
    if (c->state == ST_SYN && (flags & TCP_SYN) && (flags & TCP_ACK)) {
        c->snd_una = ack;
        c->snd_nxt = c->iss + 1u;
        c->rcv_nxt = seq + 1u;
        c->state = ST_ESTAB;
        tcp_ack(c, 0);
        return;
    }

    if (c->state != ST_ESTAB && c->state != ST_CLOSE) {
        return;
    }

    /* Advance the send window. */
    if (flags & TCP_ACK) {
        if ((int32_t)(ack - c->snd_una) > 0 && (int32_t)(ack - c->snd_nxt) <= 0) {
            c->snd_una = ack;
        }
    }

    if (data_len > 0) {
        if (seq == c->rcv_nxt) {
            if (c->rx_len + data_len <= TCP_RX_BUFFER) {
                memcpy(c->rx + c->rx_len, data, data_len);
                c->rx_len += data_len;
                c->rcv_nxt += data_len;
                tcp_ack(c, 0);
            } else {
                /* No room: keep the old ack so the peer retries later. */
                tcp_ack(c, 0);
            }
        } else if ((int32_t)(seq - c->rcv_nxt) < 0) {
            /* Already have this data (retransmission): re-acknowledge. */
            tcp_ack(c, 0);
        } else {
            /* Out of order: ask again for the missing bytes. */
            tcp_ack(c, 0);
        }
    }

    if (flags & TCP_FIN) {
        uint32_t fin_seq = seq + data_len;
        if (fin_seq == c->rcv_nxt) {
            c->rcv_nxt += 1u;
        }
        c->got_fin = 1;
        tcp_ack(c, 0);
    }
}

/* ---- predicates for net_wait_cond -------------------------------- */

int tcp_connect(uint32_t ip, uint16_t port)
{
    struct tcp_conn *c = 0;
    uint8_t options[4];
    int i;

    for (i = 0; i < 2; i++) {
        if (!conns[i].used) {
            c = &conns[i];
            break;
        }
    }
    if (c == 0) {
        return -1;
    }

    memset(c, 0, sizeof(*c));
    c->used = 1;
    c->state = ST_SYN;
    c->rip = ip;
    c->rport = port;
    c->lport = next_port++;
    if (next_port < 40100) {
        next_port = 40100;
    }
    c->iss = 0x10000000u + ((uint32_t)c->lport << 8);
    c->snd_una = c->iss;
    c->snd_nxt = c->iss;
    c->rcv_nxt = 0;

    /* MSS option: kind 2, length 4, value 1460. */
    options[0] = 2;
    options[1] = 4;
    wr16(options + 2, TCP_MSS);

    for (i = 0; i < 3; i++) {
        if (tcp_emit(c, TCP_SYN, c->iss, 0, 0, 0, options, 4) != 0) {
            break;
        }
        {
            uint32_t t0 = net_millis();

            while (net_millis() - t0 < 5000u) {
                net_pump_once();
                if (c->state == ST_ESTAB) {
                    return (int)(c - conns);
                }
                if (c->failed) {
                    break;
                }
                net_idle();
            }
        }
        if (c->failed) {
            break;
        }
    }

    c->used = 0;
    return -1;
}

int tcp_send(int id, const void *data, uint32_t length)
{
    struct tcp_conn *c;
    const uint8_t *p = (const uint8_t *)data;

    if (id < 0 || id > 1) {
        return -1;
    }
    c = &conns[id];
    if (!c->used || c->state != ST_ESTAB) {
        return -1;
    }

    while (length > 0) {
        uint32_t chunk = (length > TCP_MSS) ? TCP_MSS : length;
        int attempt;

        for (attempt = 0; attempt < 4; attempt++) {
            if (tcp_emit(c, TCP_PSH | TCP_ACK, c->snd_nxt, c->rcv_nxt,
                         p, chunk, 0, 0) != 0) {
                return -1;
            }
            c->snd_nxt += chunk;
            {
                uint32_t t0 = net_millis();

                while ((int32_t)(c->snd_nxt - c->snd_una) > 0 && !c->failed &&
                       net_millis() - t0 < 8000u) {
                    net_pump_once();
                    net_idle();
                }
            }
            if ((int32_t)(c->snd_nxt - c->snd_una) <= 0) {
                break;
            }
            if (c->failed) {
                return -1;
            }
            /* Retransmit from the last acknowledged sequence. */
            c->snd_nxt = c->snd_una;
        }
        if ((int32_t)(c->snd_nxt - c->snd_una) > 0) {
            return -1;
        }

        p += chunk;
        length -= chunk;
    }
    return 0;
}

static int pred_data(void *ctx)
{
    struct tcp_conn *c = (struct tcp_conn *)ctx;
    return c->rx_len > 0 || c->got_fin || c->failed;
}

int tcp_recv(int id, void *buf, uint32_t max_length)
{
    struct tcp_conn *c;
    uint32_t take;
    uint32_t i;

    if (id < 0 || id > 1) {
        return -1;
    }
    c = &conns[id];
    if (!c->used) {
        return -1;
    }

    if (c->rx_len == 0 && !c->got_fin && !c->failed) {
        /* Real milliseconds: a slow international link / retransmit must not
           be cut off after a few hundred thousand busy-loop iterations. */
        net_wait_cond(pred_data, c, 20000);
    }

    if (c->failed) {
        return -1;
    }
    if (c->rx_len == 0) {
        return c->got_fin ? 0 : -1;
    }

    take = (c->rx_len < max_length) ? c->rx_len : max_length;
    memcpy(buf, c->rx, take);
    for (i = take; i < c->rx_len; i++) {
        c->rx[i - take] = c->rx[i];
    }
    c->rx_len -= take;

    /*
     * Advertise the freed space straight away.  Without this the peer keeps
     * the zero window it was given while the buffer was full and the transfer
     * deadlocks until the 20 s timeout fires - the classic "download stops at
     * 8 KB" symptom.
     */
    tcp_ack(c, 0);
    return (int)take;
}

int tcp_eof(int id)
{
    if (id < 0 || id > 1) {
        return 1;
    }
    return conns[id].got_fin || conns[id].failed || !conns[id].used;
}

void tcp_close(int id)
{
    struct tcp_conn *c;

    if (id < 0 || id > 1) {
        return;
    }
    c = &conns[id];
    if (!c->used) {
        return;
    }
    if (c->state == ST_ESTAB) {
        tcp_emit(c, TCP_FIN | TCP_ACK, c->snd_nxt, c->rcv_nxt, 0, 0, 0, 0);
        c->snd_nxt += 1u;
    }
    c->used = 0;
}
