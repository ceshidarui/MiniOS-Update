#include "dns.h"
#include "net.h"
#include "string.h"

/*
 * Tiny DNS resolver: one A query against the DHCP-provided server, with a
 * 3-try retry loop.  Runs on UDP port 45053.
 */

#define DNS_PORT       53u
#define DNS_LOCAL_PORT 45053u

static volatile int dns_done;
static volatile int dns_ok;
static uint32_t dns_answer;
static uint16_t dns_id;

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

/* Skip a (possibly compressed) DNS name; returns the next offset. */
static uint32_t skip_name(const uint8_t *pkt, uint32_t len, uint32_t off)
{
    while (off < len) {
        uint8_t c = pkt[off];
        if (c == 0) {
            return off + 1;
        }
        if ((c & 0xC0u) == 0xC0u) {
            return off + 2;
        }
        off += 1u + c;
    }
    return len;
}

static int build_query(const char *name, uint8_t *buf, uint32_t cap)
{
    uint32_t off = 12;
    const char *p = name;

    if (cap < 32) {
        return -1;
    }
    memset(buf, 0, cap);
    wr16(buf + 0, dns_id);
    wr16(buf + 2, 0x0100); /* standard query, recursion desired */
    wr16(buf + 4, 1);      /* QDCOUNT */
    wr16(buf + 6, 0);
    wr16(buf + 8, 0);
    wr16(buf + 10, 0);

    while (*p) {
        const char *dot = p;
        uint32_t label_len;

        while (*dot && *dot != '.') {
            dot++;
        }
        label_len = (uint32_t)(dot - p);
        if (label_len == 0 || label_len > 63 || off + label_len + 1 >= cap) {
            return -1;
        }
        buf[off++] = (uint8_t)label_len;
        memcpy(buf + off, p, label_len);
        off += label_len;
        p = (*dot == '.') ? dot + 1 : dot;
    }
    buf[off++] = 0;              /* root label */
    wr16(buf + off, 1);          /* QTYPE A */
    off += 2;
    wr16(buf + off, 1);          /* QCLASS IN */
    off += 2;
    return (int)off;
}

void dns_input(uint32_t src_ip, uint16_t src_port,
               const uint8_t *pkt, uint32_t len)
{
    uint32_t off;
    uint16_t ancount;
    uint16_t i;

    (void)src_ip;
    if (src_port != DNS_PORT || len < 12) {
        return;
    }
    if (rd16(pkt) != dns_id) {
        return;
    }
    if ((pkt[2] & 0x80u) == 0) {
        return; /* not a response */
    }
    if (rd16(pkt + 6) == 0) {
        return; /* no answer records */
    }

    ancount = rd16(pkt + 6);
    off = skip_name(pkt, len, 12);   /* skip QNAME */
    off += 4;                        /* QTYPE + QCLASS */

    for (i = 0; i < ancount && off + 10 <= len; i++) {
        uint16_t type;
        uint16_t class_code;
        uint16_t rdlength;

        off = skip_name(pkt, len, off);
        if (off + 10 > len) {
            break;
        }
        type = rd16(pkt + off);
        class_code = rd16(pkt + off + 2);
        rdlength = rd16(pkt + off + 8);
        off += 10;

        if (off + rdlength > len) {
            break;
        }
        if (type == 1 && class_code == 1 && rdlength == 4) {
            dns_answer = rd32(pkt + off);
            dns_ok = 1;
            dns_done = 1;
            return;
        }
        off += rdlength;
    }

    dns_done = 1; /* answered, but no usable A record */
}

static int dns_pred(void *ctx)
{
    (void)ctx;
    return dns_done;
}

int dns_resolve(const char *name, uint32_t *out_ip)
{
    static uint8_t query[512];
    int length;
    int attempt;

    if (!net_have_ip() || name == 0 || *name == '\0') {
        return -1;
    }

    for (attempt = 0; attempt < 3; attempt++) {
        dns_id = (uint16_t)(0x4D10u + attempt);
        length = build_query(name, query, sizeof(query));
        if (length < 0) {
            return -1;
        }

        dns_done = 0;
        dns_ok = 0;

        if (net_udp_send(net_local_ip(), net_dns_ip(), DNS_LOCAL_PORT,
                         DNS_PORT, query, (uint32_t)length) != 0) {
            continue;
        }
        net_wait_cond(dns_pred, 0, 4000);

        if (dns_done && dns_ok) {
            *out_ip = dns_answer;
            return 0;
        }
    }
    return -1;
}
