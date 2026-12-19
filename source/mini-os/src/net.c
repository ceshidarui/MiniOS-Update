#include "net.h"
#include "nic.h"
#include "ports.h"
#include "vga.h"
#include "serial.h"
#include "string.h"

/*
 * Minimal IPv4/Ethernet stack for MiniOS, polled (no interrupts, no heap).
 *
 * Supported: Ethernet II, ARP, IPv4 (header checksum), ICMP echo, UDP and
 * a small DHCP client.  All packets live in static buffers.  Addresses are
 * stored in host byte order; wire bytes are handled with get/put_be*.
 */

#define ETH_ALEN   6
#define ETH_HLEN   14
#define ETH_P_IP   0x0800u
#define ETH_P_ARP  0x0806u
#define ETH_P_IPV6 0x86DDu

#define IP_PROTO_ICMP 1u
#define IP_PROTO_TCP  6u
#define IP_PROTO_UDP  17u
#define IP_PROTO_ICMP6 58u

#define DHCP_CLIENT_PORT 68u
#define DHCP_SERVER_PORT 67u

#define ARP_CACHE_SIZE 8

static const uint8_t broadcast_mac[ETH_ALEN] =
    { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

struct net_state {
    uint8_t  mac[ETH_ALEN];
    uint32_t ip;
    uint32_t netmask;
    uint32_t gateway;
    uint32_t dns;
    int      have_ip;
    uint8_t  ip6[16];
    int      have_ip6;
};

struct arp_entry {
    uint32_t ip;
    uint8_t  mac[ETH_ALEN];
    int      valid;
};

static struct net_state net;
static struct arp_entry arp_cache[ARP_CACHE_SIZE];

struct ndp_entry {
    uint8_t ip6[16];
    uint8_t mac[ETH_ALEN];
    int     valid;
};
static struct ndp_entry ndp_cache[8];

static volatile int dhcp_waiting;
static volatile int dhcp_offer_valid;
static volatile int dhcp_ack_valid;
static uint8_t  dhcp_msg_type;
static uint32_t dhcp_offer_ip;
static uint32_t dhcp_offer_mask;
static uint32_t dhcp_offer_gw;
static uint32_t dhcp_offer_dns;
static uint32_t dhcp_server_id;
static uint32_t dhcp_xid = 0x4D494F53u; /* "MIOS" */

static volatile int ping_active;
static volatile int ping_got_reply;
static uint32_t ping_reply_ip;
static uint16_t ping_id = 0x4D49u;
static uint16_t ping_seq;

static uint8_t eth_frame[1600];
static uint8_t arp_pkt[28];
static uint8_t ip_pkt[1600];
static uint8_t udp_pkt[1600];
static uint8_t dhcp_pkt[320];
static uint8_t icmp_pkt[128];
static uint8_t rx_frame[1600];

/* Forward declarations: the pump/wait helpers are defined later. */
static void net_pump(void);
static int net_wait_flag(volatile int *flag, int timeout_ms);

/* ---- small helpers ---------------------------------------------------- */

static uint16_t get_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static uint32_t get_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void put_be16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static uint16_t internet_checksum(const uint8_t *data, uint32_t len)
{
    uint32_t sum = 0;
    uint32_t i;

    for (i = 0; i + 1 < len; i += 2) {
        sum += ((uint32_t)data[i] << 8) | data[i + 1];
    }
    if (len & 1u) {
        sum += (uint32_t)data[len - 1] << 8;
    }
    while (sum >> 16) {
        sum = (sum & 0xFFFFu) + (sum >> 16);
    }
    return (uint16_t)(~sum);
}

/* vga_write() already mirrors every character to COM1 (see vga_putc) */
static void log_str(const char *s)
{
    vga_write(s);
}

static void log_line(const char *s)
{
    vga_writeln(s);
}

static void uint_to_str(uint32_t value, char *out)
{
    char tmp[16];
    int n = 0;
    int i;

    if (value == 0) {
        out[0] = '0';
        out[1] = '\0';
        return;
    }
    while (value > 0) {
        tmp[n++] = (char)('0' + value % 10);
        value /= 10;
    }
    i = 0;
    while (n > 0) {
        out[i++] = tmp[--n];
    }
    out[i] = '\0';
}

static void log_uint(uint32_t value)
{
    char buf[16];
    uint_to_str(value, buf);
    log_str(buf);
}

static void log_ip(uint32_t ip)
{
    log_uint((ip >> 24) & 0xFFu);
    log_str(".");
    log_uint((ip >> 16) & 0xFFu);
    log_str(".");
    log_uint((ip >> 8) & 0xFFu);
    log_str(".");
    log_uint(ip & 0xFFu);
}

static void log_mac(const uint8_t mac[ETH_ALEN])
{
    static const char digits[] = "0123456789ABCDEF";
    int i;

    for (i = 0; i < ETH_ALEN; i++) {
        char buf[3];
        buf[0] = digits[(mac[i] >> 4) & 0xF];
        buf[1] = digits[mac[i] & 0xF];
        buf[2] = '\0';
        log_str(buf);
        if (i < ETH_ALEN - 1) {
            log_str(":");
        }
    }
}

/*
 * Busy-wait timers were counted in loop iterations, which is useless once the
 * peer is a real internet host: SLIRP may take hundreds of milliseconds to
 * answer a SYN.  Drive the waits from the PIT instead.
 */
static uint16_t pit_prev;
static uint32_t pit_ticks;
static int pit_ready;

uint32_t net_millis(void)
{
    uint16_t v;
    uint16_t delta;

    outb(0x43, 0x00);
    v = (uint16_t)inb(0x40);
    v |= (uint16_t)((uint16_t)inb(0x40) << 8);
    if (!pit_ready) {
        pit_prev = v;
        pit_ready = 1;
        return 0;
    }
    delta = (uint16_t)(pit_prev - v);   /* PIT counts down */
    pit_ticks += delta;
    pit_prev = v;
    return pit_ticks / 1193u;
}

static void net_spin(void)
{
    for (volatile int i = 0; i < 2000; i++) {
    }
}

void net_idle(void)
{
    net_spin();
}

/* ---- Ethernet --------------------------------------------------------- */

static int eth_send(const uint8_t dst_mac[ETH_ALEN], uint16_t ethertype,
                    const uint8_t *payload, uint32_t len)
{
    uint32_t frame_len = ETH_HLEN + len;

    if (frame_len > sizeof(eth_frame)) {
        return -1;
    }
    memcpy(eth_frame, dst_mac, ETH_ALEN);
    memcpy(eth_frame + 6, net.mac, ETH_ALEN);
    put_be16(eth_frame + 12, ethertype);
    memcpy(eth_frame + ETH_HLEN, payload, len);

    /* Pad short frames (e.g. a 42-byte ARP packet) to the 60-byte minimum. */
    if (frame_len < 60u) {
        memset(eth_frame + frame_len, 0, 60u - frame_len);
        frame_len = 60u;
    }
    return nic_send(eth_frame, frame_len);
}

/* ---- ARP -------------------------------------------------------------- */

static void arp_cache_update(uint32_t ip, const uint8_t mac[ETH_ALEN])
{
    int i;
    int empty = -1;

    for (i = 0; i < ARP_CACHE_SIZE; i++) {
        if (arp_cache[i].valid && arp_cache[i].ip == ip) {
            memcpy(arp_cache[i].mac, mac, ETH_ALEN);
            return;
        }
        if (!arp_cache[i].valid && empty < 0) {
            empty = i;
        }
    }
    if (empty >= 0) {
        arp_cache[empty].valid = 1;
        arp_cache[empty].ip = ip;
        memcpy(arp_cache[empty].mac, mac, ETH_ALEN);
    }
}

static int arp_lookup(uint32_t ip, uint8_t mac_out[ETH_ALEN])
{
    int i;

    for (i = 0; i < ARP_CACHE_SIZE; i++) {
        if (arp_cache[i].valid && arp_cache[i].ip == ip) {
            memcpy(mac_out, arp_cache[i].mac, ETH_ALEN);
            return 0;
        }
    }
    return -1;
}

static int arp_send_request(uint32_t target_ip)
{
    memset(arp_pkt, 0, sizeof(arp_pkt));
    put_be16(arp_pkt + 0, 1);              /* hardware type: Ethernet */
    put_be16(arp_pkt + 2, ETH_P_IP);       /* protocol type: IPv4 */
    arp_pkt[4] = ETH_ALEN;
    arp_pkt[5] = 4;
    put_be16(arp_pkt + 6, 1);              /* opcode: request */
    memcpy(arp_pkt + 8, net.mac, ETH_ALEN);
    put_be32(arp_pkt + 14, net.ip);
    /* target MAC stays 00:00:00:00:00:00 */
    put_be32(arp_pkt + 24, target_ip);
    return eth_send(broadcast_mac, ETH_P_ARP, arp_pkt, 28);
}

static int arp_send_reply(uint32_t target_ip, const uint8_t target_mac[ETH_ALEN])
{
    memset(arp_pkt, 0, sizeof(arp_pkt));
    put_be16(arp_pkt + 0, 1);
    put_be16(arp_pkt + 2, ETH_P_IP);
    arp_pkt[4] = ETH_ALEN;
    arp_pkt[5] = 4;
    put_be16(arp_pkt + 6, 2);              /* opcode: reply */
    memcpy(arp_pkt + 8, net.mac, ETH_ALEN);
    put_be32(arp_pkt + 14, net.ip);
    memcpy(arp_pkt + 18, target_mac, ETH_ALEN);
    put_be32(arp_pkt + 24, target_ip);
    return eth_send(target_mac, ETH_P_ARP, arp_pkt, 28);
}

static void arp_handle(const uint8_t *pkt, uint32_t len)
{
    uint16_t opcode;
    uint32_t sender_ip;
    uint32_t target_ip;
    uint8_t sender_mac[ETH_ALEN];

    if (len < 28) {
        return;
    }
    opcode = get_be16(pkt + 6);
    memcpy(sender_mac, pkt + 8, ETH_ALEN);
    sender_ip = get_be32(pkt + 14);
    target_ip = get_be32(pkt + 24);

    if (opcode == 2) {
        arp_cache_update(sender_ip, sender_mac);
    } else if (opcode == 1 && net.have_ip && target_ip == net.ip) {
        arp_send_reply(sender_ip, sender_mac);
    }
}

static int arp_resolve(uint32_t ip, uint8_t mac_out[ETH_ALEN])
{
    int attempt;

    if (arp_lookup(ip, mac_out) == 0) {
        return 0;
    }

    for (attempt = 0; attempt < 3; attempt++) {
        uint32_t t0 = net_millis();

        arp_send_request(ip);
        while (net_millis() - t0 < 2000u) {
            net_pump();
            if (arp_lookup(ip, mac_out) == 0) {
                return 0;
            }
            net_spin();
        }
    }
    return -1;
}

/* ---- IPv4 ------------------------------------------------------------- */

static int ip_send_to(uint32_t src_ip, uint32_t dst_ip, uint8_t protocol,
                     const uint8_t *payload, uint32_t len,
                     const uint8_t *dst_mac)
{
    uint32_t total = 20 + len;

    if (total > sizeof(ip_pkt)) {
        return -1;
    }

    memset(ip_pkt, 0, sizeof(ip_pkt));
    ip_pkt[0] = 0x45; /* version 4, IHL 5 */
    ip_pkt[1] = 0x00; /* TOS */
    put_be16(ip_pkt + 2, (uint16_t)total);
    put_be16(ip_pkt + 4, 0x1234); /* identification */
    put_be16(ip_pkt + 6, 0x0000); /* flags + fragment offset */
    ip_pkt[8] = 64;               /* TTL */
    ip_pkt[9] = protocol;
    put_be16(ip_pkt + 10, 0);     /* checksum placeholder */
    put_be32(ip_pkt + 12, src_ip);
    put_be32(ip_pkt + 16, dst_ip);
    put_be16(ip_pkt + 10, internet_checksum(ip_pkt, 20));

    memcpy(ip_pkt + 20, payload, len);
    return eth_send(dst_mac, ETH_P_IP, ip_pkt, total);
}

static int ip_send(uint32_t dst_ip, uint8_t protocol,
                   const uint8_t *payload, uint32_t len)
{
    uint32_t next_hop = dst_ip;
    uint8_t dst_mac[ETH_ALEN];

    if (net.have_ip && net.gateway != 0) {
        if ((dst_ip & net.netmask) != (net.ip & net.netmask)) {
            next_hop = net.gateway;
        }
    }

    if (arp_resolve(next_hop, dst_mac) != 0) {
        log_line("ip: ARP resolution failed");
        return -1;
    }
    return ip_send_to(net.ip, dst_ip, protocol, payload, len, dst_mac);
}

/* ---- ICMP ------------------------------------------------------------- */

static void icmp_handle(uint32_t src_ip, const uint8_t *pkt, uint32_t len)
{
    uint8_t type;
    uint16_t id;

    if (len < 8) {
        return;
    }
    type = pkt[0];
    id = get_be16(pkt + 4);

    if (type == 0 && ping_active && id == ping_id) {
        ping_got_reply = 1;
        ping_reply_ip = src_ip;
    }
}

int net_ping(uint32_t dst_ip)
{
    uint32_t message_len;

    if (!nic_present()) {
        log_line("ping: no network card.");
        return -1;
    }
    if (!net.have_ip) {
        log_line("ping: no IP address; run dhcp first.");
        return -1;
    }

    memset(icmp_pkt, 0, sizeof(icmp_pkt));
    icmp_pkt[0] = 8; /* echo request */
    icmp_pkt[1] = 0;
    put_be16(icmp_pkt + 4, ping_id);
    put_be16(icmp_pkt + 6, ++ping_seq);
    {
        const char *message = "MiniOS-ping-0123456789";
        message_len = (uint32_t)strlen(message);
        memcpy(icmp_pkt + 8, message, message_len);
    }
    put_be16(icmp_pkt + 2,
             internet_checksum(icmp_pkt, 8 + message_len));

    ping_got_reply = 0;
    ping_active = 1;

    log_str("PING ");
    log_ip(dst_ip);
    log_str(" 32 bytes\n");

    if (ip_send(dst_ip, IP_PROTO_ICMP, icmp_pkt, 8 + message_len) != 0) {
        ping_active = 0;
        log_line("ping: send failed.");
        return -1;
    }

    {
        uint32_t t0 = net_millis();

        while (net_millis() - t0 < 3000u) {
            net_pump();
            if (ping_got_reply) {
                break;
            }
            net_spin();
        }
    }

    ping_active = 0;

    if (ping_got_reply) {
        log_str("Reply from ");
        log_ip(ping_reply_ip);
        log_line(": bytes=32 time<1ms TTL=64");
        return 0;
    }

    log_line("Request timed out.");
    return -1;
}

/* ---- UDP + DHCP ------------------------------------------------------- */

static int udp_send(uint32_t src_ip, uint32_t dst_ip,
                   uint16_t src_port, uint16_t dst_port,
                   const uint8_t *data, uint32_t len,
                   const uint8_t *dst_mac)
{
    uint32_t udp_len = 8 + len;

    if (udp_len > sizeof(udp_pkt)) {
        return -1;
    }
    put_be16(udp_pkt + 0, src_port);
    put_be16(udp_pkt + 2, dst_port);
    put_be16(udp_pkt + 4, (uint16_t)udp_len);
    put_be16(udp_pkt + 6, 0); /* UDP checksum optional for IPv4 */
    memcpy(udp_pkt + 8, data, len);

    return ip_send_to(src_ip, dst_ip, IP_PROTO_UDP,
                      udp_pkt, udp_len, dst_mac);
}

static int dhcp_build(uint8_t *buf, uint32_t buf_size, uint8_t message_type,
                      uint32_t requested_ip, uint32_t server_id)
{
    uint32_t offset = 240;

    memset(buf, 0, buf_size);

    buf[0] = 1;  /* BOOTREQUEST */
    buf[1] = 1;  /* Ethernet */
    buf[2] = ETH_ALEN;
    buf[3] = 0;  /* hops */
    put_be32(buf + 4, dhcp_xid);
    put_be16(buf + 8, 0);  /* seconds */
    put_be16(buf + 10, 0x8000); /* broadcast flag */
    /* ciaddr/yiaddr/siaddr/giaddr remain zero */
    memcpy(buf + 28, net.mac, ETH_ALEN); /* chaddr */
    /* sname/file remain zero */

    /* Magic cookie. */
    buf[236] = 0x63;
    buf[237] = 0x82;
    buf[238] = 0x53;
    buf[239] = 0x63;

    /* Option 53: DHCP message type. */
    buf[offset++] = 53;
    buf[offset++] = 1;
    buf[offset++] = message_type;

    /* Option 61: client identifier (hardware type + MAC). */
    buf[offset++] = 61;
    buf[offset++] = 7;
    buf[offset++] = 1;
    memcpy(buf + offset, net.mac, ETH_ALEN);
    offset += ETH_ALEN;

    /* Option 50: requested IP address. */
    if (requested_ip != 0) {
        buf[offset++] = 50;
        buf[offset++] = 4;
        put_be32(buf + offset, requested_ip);
        offset += 4;
    }

    /* Option 54: DHCP server identifier. */
    if (server_id != 0) {
        buf[offset++] = 54;
        buf[offset++] = 4;
        put_be32(buf + offset, server_id);
        offset += 4;
    }

    /* Option 55: parameter request list (mask, router, DNS, domain). */
    buf[offset++] = 55;
    buf[offset++] = 4;
    buf[offset++] = 1;
    buf[offset++] = 3;
    buf[offset++] = 6;
    buf[offset++] = 15;

    /* Option 255: end. */
    buf[offset++] = 255;

    return (int)offset;
}

static void dhcp_handle(const uint8_t *pkt, uint32_t len)
{
    uint32_t yiaddr;
    uint32_t offset;

    if (len < 240 || pkt[0] != 2) {
        return; /* not a BOOTREPLY */
    }
    if (get_be32(pkt + 4) != dhcp_xid) {
        return;
    }
    if (pkt[236] != 0x63 || pkt[237] != 0x82 ||
        pkt[238] != 0x53 || pkt[239] != 0x63) {
        return;
    }

    yiaddr = get_be32(pkt + 16);
    dhcp_offer_ip = yiaddr;
    dhcp_offer_mask = 0;
    dhcp_offer_gw = 0;
    dhcp_offer_dns = 0;
    dhcp_server_id = 0;
    dhcp_msg_type = 0;

    offset = 240;
    while (offset < len) {
        uint8_t option = pkt[offset++];
        uint8_t option_len;
        const uint8_t *value;

        if (option == 255) {
            break;
        }
        if (option == 0) {
            continue;
        }
        if (offset >= len) {
            break;
        }
        option_len = pkt[offset++];
        if (offset + option_len > len) {
            break;
        }
        value = pkt + offset;

        switch (option) {
        case 53:
            if (option_len >= 1) {
                dhcp_msg_type = value[0];
            }
            break;
        case 1: /* subnet mask */
            if (option_len >= 4) {
                dhcp_offer_mask = get_be32(value);
            }
            break;
        case 3: /* router */
            if (option_len >= 4) {
                dhcp_offer_gw = get_be32(value);
            }
            break;
        case 6: /* DNS */
            if (option_len >= 4) {
                dhcp_offer_dns = get_be32(value);
            }
            break;
        case 54: /* server identifier */
            if (option_len >= 4) {
                dhcp_server_id = get_be32(value);
            }
            break;
        default:
            break;
        }
        offset += option_len;
    }

    if (dhcp_msg_type == 2) {
        dhcp_offer_valid = 1;
    } else if (dhcp_msg_type == 5) {
        dhcp_ack_valid = 1;
    }
}

static void udp_handle(uint32_t src_ip, uint32_t dst_ip,
                      const uint8_t *pkt, uint32_t len)
{
    uint16_t src_port;
    uint16_t dst_port;

    (void)dst_ip;

    if (len < 8) {
        return;
    }
    src_port = get_be16(pkt + 0);
    dst_port = get_be16(pkt + 2);

    if (dst_port == DHCP_CLIENT_PORT) {
        dhcp_handle(pkt + 8, len - 8);
    } else if (dst_port == CHAT_PORT) {
        chat_udp_input(4, &src_ip, src_port, dst_port, pkt + 8, len - 8);
    } else {
        dns_input(src_ip, src_port, pkt + 8, len - 8);
    }
}

/* ---- IPv6 (link-local only, enough for LAN chat) ---------------------- */

static int ip6_equal(const uint8_t a[16], const uint8_t b[16])
{
    return memcmp(a, b, 16) == 0;
}

static int ip6_unspecified(const uint8_t a[16])
{
    int i;

    for (i = 0; i < 16; i++) {
        if (a[i] != 0) {
            return 0;
        }
    }
    return 1;
}

static int ip6_multicast(const uint8_t a[16])
{
    return a[0] == 0xFF;
}

static void ip6_make_linklocal(const uint8_t mac[6], uint8_t out[16])
{
    memset(out, 0, 16);
    out[0] = 0xFE;
    out[1] = 0x80;
    out[8] = (uint8_t)(mac[0] ^ 0x02u);
    out[9] = mac[1];
    out[10] = mac[2];
    out[11] = 0xFF;
    out[12] = 0xFE;
    out[13] = mac[3];
    out[14] = mac[4];
    out[15] = mac[5];
}

static void ndp_update(const uint8_t ip6[16], const uint8_t mac[6])
{
    int i;
    int empty = -1;

    for (i = 0; i < 8; i++) {
        if (ndp_cache[i].valid && ip6_equal(ndp_cache[i].ip6, ip6)) {
            memcpy(ndp_cache[i].mac, mac, 6);
            return;
        }
        if (!ndp_cache[i].valid && empty < 0) {
            empty = i;
        }
    }
    if (empty >= 0) {
        ndp_cache[empty].valid = 1;
        memcpy(ndp_cache[empty].ip6, ip6, 16);
        memcpy(ndp_cache[empty].mac, mac, 6);
    }
}

static int ndp_lookup(const uint8_t ip6[16], uint8_t mac_out[6])
{
    int i;

    for (i = 0; i < 8; i++) {
        if (ndp_cache[i].valid && ip6_equal(ndp_cache[i].ip6, ip6)) {
            memcpy(mac_out, ndp_cache[i].mac, 6);
            return 0;
        }
    }
    return -1;
}

static uint16_t ip6_checksum(const uint8_t src[16], const uint8_t dst[16],
                             uint8_t next_header,
                             const uint8_t *data, uint32_t len)
{
    uint32_t sum = 0;
    uint32_t i;

    for (i = 0; i < 16; i += 2) {
        sum += ((uint32_t)src[i] << 8) | src[i + 1];
        sum += ((uint32_t)dst[i] << 8) | dst[i + 1];
    }
    sum += (len >> 16) & 0xFFFFu;
    sum += len & 0xFFFFu;
    sum += next_header;
    for (i = 0; i + 1 < len; i += 2) {
        sum += ((uint32_t)data[i] << 8) | data[i + 1];
    }
    if (len & 1u) {
        sum += (uint32_t)data[len - 1] << 8;
    }
    while (sum >> 16) {
        sum = (sum & 0xFFFFu) + (sum >> 16);
    }
    return (uint16_t)(~sum);
}

static int ip6_send_ether(const uint8_t dst_mac[6], const uint8_t dst_ip6[16],
                          uint8_t next_header,
                          const uint8_t *payload, uint32_t len)
{
    uint32_t total = 40 + len;

    if (!net.have_ip6 || total > sizeof(ip_pkt)) {
        return -1;
    }
    memset(ip_pkt, 0, 40);
    ip_pkt[0] = 0x60;
    put_be16(ip_pkt + 4, (uint16_t)len);
    ip_pkt[6] = next_header;
    ip_pkt[7] = 64;
    memcpy(ip_pkt + 8, net.ip6, 16);
    memcpy(ip_pkt + 24, dst_ip6, 16);
    memcpy(ip_pkt + 40, payload, len);
    return eth_send(dst_mac, ETH_P_IPV6, ip_pkt, total);
}

static void ip6_mcast_mac(const uint8_t ip6[16], uint8_t mac[6])
{
    mac[0] = 0x33;
    mac[1] = 0x33;
    mac[2] = 0xFF;
    mac[3] = ip6[13];
    mac[4] = ip6[14];
    mac[5] = ip6[15];
}

static void ip6_solicited_node(const uint8_t target[16], uint8_t out[16])
{
    memset(out, 0, 16);
    out[0] = 0xFF;
    out[1] = 0x02;
    out[11] = 0x01;
    out[12] = 0xFF;
    out[13] = target[13];
    out[14] = target[14];
    out[15] = target[15];
}

static int ip6_send_ns(const uint8_t target[16])
{
    uint8_t mcast[16];
    uint8_t mac[6];
    uint8_t *p = icmp_pkt;
    uint16_t csum;

    memset(icmp_pkt, 0, 40);
    p[0] = 135; /* neighbor solicitation */
    memcpy(p + 8, target, 16);
    p[24] = 1;    /* source link-layer address option */
    p[25] = 1;
    memcpy(p + 26, net.mac, 6);
    ip6_solicited_node(target, mcast);
    csum = ip6_checksum(net.ip6, mcast, IP_PROTO_ICMP6, p, 32);
    put_be16(p + 2, csum);
    ip6_mcast_mac(mcast, mac);
    return ip6_send_ether(mac, mcast, IP_PROTO_ICMP6, p, 32);
}

static int ip6_ndp_resolve(const uint8_t dst[16], uint8_t mac_out[6])
{
    int attempt;

    if (ndp_lookup(dst, mac_out) == 0) {
        return 0;
    }
    for (attempt = 0; attempt < 3; attempt++) {
        uint32_t t0 = net_millis();

        ip6_send_ns(dst);
        while (net_millis() - t0 < 400u) {
            net_pump();
            if (ndp_lookup(dst, mac_out) == 0) {
                return 0;
            }
            net_spin();
        }
    }
    return -1;
}

static void icmp6_handle(const uint8_t *frame, const uint8_t *src_mac,
                         const uint8_t src_ip6[16], const uint8_t dst_ip6[16],
                         const uint8_t *pkt, uint32_t len)
{
    uint8_t type;

    (void)dst_ip6;
    if (len < 8) {
        return;
    }
    if (ip6_checksum(src_ip6, dst_ip6, IP_PROTO_ICMP6, pkt, len) != 0) {
        return;
    }
    type = pkt[0];
    if (type == 135 && len >= 24) { /* neighbor solicitation */
        const uint8_t *target = pkt + 8;

        if (ip6_equal(target, net.ip6)) {
            uint8_t reply[32];
            uint16_t csum;

            if (!ip6_unspecified(src_ip6)) {
                ndp_update(src_ip6, src_mac);
            }
            memset(reply, 0, sizeof(reply));
            reply[0] = 136; /* neighbor advertisement */
            reply[4] = 0x60; /* solicited + override */
            memcpy(reply + 8, net.ip6, 16);
            reply[24] = 2; /* target link-layer address option */
            reply[25] = 1;
            memcpy(reply + 26, net.mac, 6);
            csum = ip6_checksum(net.ip6, src_ip6, IP_PROTO_ICMP6, reply, 32);
            put_be16(reply + 2, csum);
            ip6_send_ether(src_mac, src_ip6, IP_PROTO_ICMP6, reply, 32);
        }
    } else if (type == 136 && len >= 24) { /* neighbor advertisement */
        uint8_t mac[6];
        int have_mac = 0;
        uint32_t off = 24;

        memcpy(mac, src_mac, 6);
        while (off + 2 <= len) {
            uint8_t opt_len = pkt[off + 1];

            if (opt_len == 0) {
                break;
            }
            if (pkt[off] == 1 && opt_len >= 1 && off + 8 <= len) {
                memcpy(mac, pkt + off + 2, 6);
                have_mac = 1;
            }
            off += (uint32_t)opt_len * 8u;
        }
        if (have_mac || !ip6_unspecified(pkt + 8)) {
            ndp_update(pkt + 8, mac);
        }
    }
}

static void ipv6_handle(const uint8_t *frame, uint32_t len)
{
    const uint8_t *src_mac = frame + 6;
    const uint8_t *pkt = frame + ETH_HLEN;
    uint32_t avail = len - ETH_HLEN;
    uint32_t payload_len;
    uint8_t next_header;
    const uint8_t *src_ip6;
    const uint8_t *dst_ip6;
    const uint8_t *payload;
    int for_me;

    if (avail < 40 || (pkt[0] >> 4) != 6) {
        return;
    }
    payload_len = get_be16(pkt + 4);
    if (payload_len > avail - 40) {
        payload_len = avail - 40;
    }
    next_header = pkt[6];
    src_ip6 = pkt + 8;
    dst_ip6 = pkt + 24;
    payload = pkt + 40;

    for_me = (net.have_ip6 && ip6_equal(dst_ip6, net.ip6)) ||
             ip6_multicast(dst_ip6);
    if (!for_me) {
        return;
    }
    if (!ip6_unspecified(src_ip6) && !ip6_multicast(src_ip6)) {
        ndp_update(src_ip6, src_mac);
    }

    if (next_header == IP_PROTO_ICMP6) {
        icmp6_handle(frame, src_mac, src_ip6, dst_ip6, payload, payload_len);
    } else if (next_header == IP_PROTO_UDP && payload_len >= 8) {
        uint16_t sport = get_be16(payload + 0);
        uint16_t dport = get_be16(payload + 2);

        if (dport == CHAT_PORT) {
            chat_udp_input(6, src_ip6, sport, dport,
                           payload + 8, payload_len - 8);
        }
    }
}

/* ---- frame dispatch --------------------------------------------------- */

static void ip_handle(const uint8_t *pkt, uint32_t len)
{
    uint8_t version;
    uint8_t ihl;
    uint16_t total_len;
    uint8_t protocol;
    uint32_t src_ip;
    uint32_t dst_ip;
    const uint8_t *payload;
    uint32_t payload_len;
    int for_me;

    if (len < 20) {
        return;
    }
    version = pkt[0] >> 4;
    ihl = (uint8_t)((pkt[0] & 0x0F) * 4);
    if (version != 4 || ihl < 20 || ihl > len) {
        return;
    }
    if (internet_checksum(pkt, ihl) != 0) {
        return; /* bad header checksum */
    }

    total_len = get_be16(pkt + 2);
    if (total_len < ihl || total_len > len) {
        total_len = (uint16_t)len;
    }

    protocol = pkt[9];
    src_ip = get_be32(pkt + 12);
    dst_ip = get_be32(pkt + 16);

    for_me = (net.have_ip && dst_ip == net.ip) ||
             dst_ip == 0xFFFFFFFFu || dst_ip == 0x00000000u;
    if (dhcp_waiting) {
        for_me = 1; /* accept the DHCP reply even if unicast to yiaddr */
    }
    if (!for_me) {
        return;
    }

    payload = pkt + ihl;
    payload_len = (uint32_t)total_len - ihl;

    if (protocol == IP_PROTO_ICMP) {
        icmp_handle(src_ip, payload, payload_len);
    } else if (protocol == IP_PROTO_UDP) {
        udp_handle(src_ip, dst_ip, payload, payload_len);
    } else if (protocol == IP_PROTO_TCP) {
        tcp_input(src_ip, dst_ip, payload, payload_len);
    }
}

static void net_handle_frame(const uint8_t *frame, uint32_t len)
{
    uint16_t ethertype;

    if (len < ETH_HLEN) {
        return;
    }
    ethertype = get_be16(frame + 12);

    if (ethertype == ETH_P_ARP) {
        arp_handle(frame + ETH_HLEN, len - ETH_HLEN);
    } else if (ethertype == ETH_P_IP) {
        ip_handle(frame + ETH_HLEN, len - ETH_HLEN);
    } else if (ethertype == ETH_P_IPV6) {
        ipv6_handle(frame, len);
    }
}

static void net_pump(void)
{
    int length = nic_poll(rx_frame, sizeof(rx_frame));

    if (length > 0) {
        net_handle_frame(rx_frame, (uint32_t)length);
    }
}

static int net_wait_flag(volatile int *flag, int timeout_ms)
{
    uint32_t t0 = net_millis();

    for (;;) {
        net_pump();
        if (*flag) {
            return 0;
        }
        if (net_millis() - t0 >= (uint32_t)timeout_ms) {
            return -1;
        }
        net_spin();
    }
}

/* ---- public API ------------------------------------------------------- */

void net_init(void)
{
    memset(&net, 0, sizeof(net));
    memset(arp_cache, 0, sizeof(arp_cache));
    memset(ndp_cache, 0, sizeof(ndp_cache));
    nic_get_mac(net.mac);
    ip6_make_linklocal(net.mac, net.ip6);
    net.have_ip6 = nic_present() ? 1 : 0;

    dhcp_waiting = 0;
    dhcp_offer_valid = 0;
    dhcp_ack_valid = 0;
    dhcp_msg_type = 0;
    ping_active = 0;
    ping_got_reply = 0;
}

int net_dhcp(void)
{
    int attempt;
    int length;

    if (!nic_present()) {
        log_line("dhcp: no network card detected.");
        return -1;
    }

    dhcp_waiting = 1;

    /* Stage 1: DISCOVER -> OFFER. */
    dhcp_offer_valid = 0;
    for (attempt = 0; attempt < 5 && !dhcp_offer_valid; attempt++) {
        length = dhcp_build(dhcp_pkt, sizeof(dhcp_pkt), 1, 0, 0);
        log_line("DHCP DISCOVER sent...");
        udp_send(0x00000000u, 0xFFFFFFFFu,
                 DHCP_CLIENT_PORT, DHCP_SERVER_PORT,
                 dhcp_pkt, (uint32_t)length, broadcast_mac);
        net_wait_flag(&dhcp_offer_valid, 5000);
    }

    if (!dhcp_offer_valid) {
        dhcp_waiting = 0;
        log_line("dhcp: no DHCP offer.");
        nic_debug_stats();
        return -1;
    }

    log_str("DHCP OFFER: ");
    log_ip(dhcp_offer_ip);
    log_str(" from ");
    log_ip(dhcp_server_id);
    log_str("\n");

    /* Stage 2: REQUEST -> ACK. */
    dhcp_ack_valid = 0;
    for (attempt = 0; attempt < 5 && !dhcp_ack_valid; attempt++) {
        length = dhcp_build(dhcp_pkt, sizeof(dhcp_pkt), 3,
                            dhcp_offer_ip, dhcp_server_id);
        log_line("DHCP REQUEST sent...");
        udp_send(0x00000000u, 0xFFFFFFFFu,
                 DHCP_CLIENT_PORT, DHCP_SERVER_PORT,
                 dhcp_pkt, (uint32_t)length, broadcast_mac);
        net_wait_flag(&dhcp_ack_valid, 5000);
    }

    if (!dhcp_ack_valid) {
        dhcp_waiting = 0;
        log_line("dhcp: no DHCP acknowledgement.");
        return -1;
    }

    net.ip = dhcp_offer_ip;
    net.netmask = dhcp_offer_mask;
    net.gateway = dhcp_offer_gw;
    net.dns = dhcp_offer_dns;
    net.have_ip = 1;
    dhcp_waiting = 0;

    log_line("DHCP ACK: address configured.");
    net_info();
    return 0;
}

void net_arp_dump(void)
{
    int i;
    int any = 0;

    log_line("ARP cache:");
    for (i = 0; i < ARP_CACHE_SIZE; i++) {
        if (arp_cache[i].valid) {
            log_str("  ");
            log_ip(arp_cache[i].ip);
            log_str(" -> ");
            log_mac(arp_cache[i].mac);
            log_str("\n");
            any = 1;
        }
    }
    if (!any) {
        log_line("  (empty)");
    }
}

void net_info(void)
{
    log_line("--- Network status ---");
    log_str("NIC: ");
    log_line(nic_name());
    log_str("MAC: ");
    log_mac(net.mac);
    log_str("\n");

    if (net.have_ip) {
        log_str("IP:      ");
        log_ip(net.ip);
        log_str("\n");
        log_str("Mask:    ");
        log_ip(net.netmask);
        log_str("\n");
        log_str("Gateway: ");
        log_ip(net.gateway);
        log_str("\n");
        log_str("DNS:     ");
        log_ip(net.dns);
        log_str("\n");
    } else {
        log_line("IP: not configured (run dhcp)");
    }
    net_arp_dump();
}

int net_parse_ip(const char *text, uint32_t *out)
{
    uint32_t ip = 0;
    int segments = 0; /* dots seen == completed segments */
    int value = 0;
    int has_digit = 0;
    const char *p = text;

    if (text == 0 || *text == '\0' || out == 0) {
        return -1;
    }

    for (;;) {
        char c = *p;

        if (c >= '0' && c <= '9') {
            value = value * 10 + (c - '0');
            has_digit = 1;
            if (value > 255) {
                return -1;
            }
        } else if (c == '.') {
            /* A dot finishes a segment; at most three dots (four segments). */
            if (!has_digit || segments >= 3) {
                return -1;
            }
            ip = (ip << 8) | (uint32_t)value;
            segments++;
            value = 0;
            has_digit = 0;
        } else if (c == '\0') {
            /* Final segment must be present and there must be exactly 3 dots. */
            if (!has_digit || segments != 3) {
                return -1;
            }
            ip = (ip << 8) | (uint32_t)value;
            *out = ip;
            return 0;
        } else {
            return -1;
        }
        p++;
    }
}

/* ---- public transport helpers ----------------------------------------- */

int net_have_ip(void)
{
    return net.have_ip;
}

uint32_t net_local_ip(void)
{
    return net.ip;
}

uint32_t net_netmask(void)
{
    return net.netmask;
}

uint32_t net_gateway_ip(void)
{
    return net.gateway;
}

uint32_t net_dns_ip(void)
{
    return net.dns;
}

void net_get_mac(uint8_t mac[6])
{
    memcpy(mac, net.mac, 6);
}

int net_ip_send(uint32_t dst_ip, uint8_t protocol,
                const uint8_t *payload, uint32_t len)
{
    return ip_send(dst_ip, protocol, payload, len);
}

int net_udp_send(uint32_t src_ip, uint32_t dst_ip,
                 uint16_t src_port, uint16_t dst_port,
                 const uint8_t *data, uint32_t len)
{
    uint32_t next_hop = dst_ip;
    uint8_t dst_mac[ETH_ALEN];

    if (net.have_ip && net.gateway != 0 &&
        (dst_ip & net.netmask) != (net.ip & net.netmask)) {
        next_hop = net.gateway;
    }
    if (arp_resolve(next_hop, dst_mac) != 0) {
        return -1;
    }
    return udp_send(src_ip, dst_ip, src_port, dst_port, data, len, dst_mac);
}

int net_have_ip6(void)
{
    return net.have_ip6;
}

void net_local_ip6(uint8_t out[16])
{
    memcpy(out, net.ip6, 16);
}

int net_udp6_send(const uint8_t dst[16], uint16_t src_port, uint16_t dst_port,
                  const uint8_t *data, uint32_t len)
{
    uint32_t udp_len = 8 + len;
    uint8_t dst_mac[6];
    uint16_t csum;

    if (!net.have_ip6 || udp_len > sizeof(udp_pkt)) {
        return -1;
    }
    if (ip6_multicast(dst)) {
        ip6_mcast_mac(dst, dst_mac);
    } else if (ip6_ndp_resolve(dst, dst_mac) != 0) {
        return -1;
    }
    put_be16(udp_pkt + 0, src_port);
    put_be16(udp_pkt + 2, dst_port);
    put_be16(udp_pkt + 4, (uint16_t)udp_len);
    put_be16(udp_pkt + 6, 0);
    memcpy(udp_pkt + 8, data, len);
    csum = ip6_checksum(net.ip6, dst, IP_PROTO_UDP, udp_pkt, udp_len);
    if (csum == 0) {
        csum = 0xFFFFu;
    }
    put_be16(udp_pkt + 6, csum);
    return ip6_send_ether(dst_mac, dst, IP_PROTO_UDP, udp_pkt, udp_len);
}

void net_pump_once(void)
{
    net_pump();
}

int net_wait_cond(int (*pred)(void *ctx), void *ctx, int timeout_ms)
{
    uint32_t t0 = net_millis();

    for (;;) {
        net_pump();
        if (pred != 0 && pred(ctx)) {
            return 0;
        }
        if (net_millis() - t0 >= (uint32_t)timeout_ms) {
            return -1;
        }
        net_spin();
    }
}

void net_ip_to_str(uint32_t ip, char *out)
{
    uint32_t parts[4];
    int pos = 0;
    int i;

    parts[0] = (ip >> 24) & 0xFFu;
    parts[1] = (ip >> 16) & 0xFFu;
    parts[2] = (ip >> 8) & 0xFFu;
    parts[3] = ip & 0xFFu;

    for (i = 0; i < 4; i++) {
        char tmp[16];
        int k;

        uint_to_str(parts[i], tmp);
        for (k = 0; tmp[k] != '\0'; k++) {
            out[pos++] = tmp[k];
        }
        if (i < 3) {
            out[pos++] = '.';
        }
    }
    out[pos] = '\0';
}

/* ---- IPv6 text helpers ------------------------------------------------ */

static int hex_value(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

int net_parse_ip6(const char *text, uint8_t out[16])
{
    uint16_t words[8];
    int nw = 0;
    int gap = -1;
    int i;
    const char *p = text;

    if (text == 0 || out == 0 || *p == '\0') {
        return -1;
    }
    if (*p == ':') {
        if (p[1] != ':') {
            return -1;
        }
        gap = 0;
        p += 2;
        if (*p == '\0') {
            memset(out, 0, 16);
            return 0;
        }
    }
    while (*p != '\0') {
        uint32_t v = 0;
        int digits = 0;

        if (nw >= 8) {
            return -1;
        }
        while (*p != '\0' && *p != ':') {
            int h = hex_value(*p);

            if (h < 0 || digits >= 4) {
                return -1;
            }
            v = (v << 4) | (uint32_t)h;
            digits++;
            p++;
        }
        if (digits == 0) {
            return -1;
        }
        words[nw++] = (uint16_t)v;
        if (*p == ':') {
            p++;
            if (*p == ':') {
                if (gap >= 0) {
                    return -1;
                }
                gap = nw;
                p++;
                if (*p == '\0') {
                    break;
                }
            } else if (*p == '\0') {
                return -1;
            }
        }
    }

    if (gap < 0) {
        if (nw != 8) {
            return -1;
        }
    } else {
        int zeros;

        if (nw >= 8) {
            return -1;
        }
        zeros = 8 - nw;
        for (i = nw - 1; i >= gap; i--) {
            words[i + zeros] = words[i];
        }
        for (i = 0; i < zeros; i++) {
            words[gap + i] = 0;
        }
    }
    for (i = 0; i < 8; i++) {
        out[i * 2] = (uint8_t)(words[i] >> 8);
        out[i * 2 + 1] = (uint8_t)(words[i] & 0xFF);
    }
    return 0;
}

void net_ip6_to_str(const uint8_t addr[16], char *out)
{
    uint16_t w[8];
    int best_start = -1;
    int best_len = 0;
    int i;
    int pos = 0;

    for (i = 0; i < 8; i++) {
        w[i] = (uint16_t)(((uint16_t)addr[i * 2] << 8) | addr[i * 2 + 1]);
    }
    for (i = 0; i < 8; ) {
        if (w[i] == 0) {
            int j = i;

            while (j < 8 && w[j] == 0) {
                j++;
            }
            if (j - i > best_len) {
                best_len = j - i;
                best_start = i;
            }
            i = j;
        } else {
            i++;
        }
    }
    if (best_len < 2) {
        best_start = -1;
    }
    for (i = 0; i < 8; ) {
        if (i == best_start) {
            out[pos++] = ':';
            out[pos++] = ':';
            i += best_len;
            continue;
        }
        if (pos > 0 && out[pos - 1] != ':') {
            out[pos++] = ':';
        }
        {
            const char *digits = "0123456789abcdef";
            uint16_t v = w[i];
            int started = 0;
            int shift;

            for (shift = 12; shift >= 0; shift -= 4) {
                uint8_t nib = (uint8_t)((v >> shift) & 0xF);

                if (nib != 0 || started || shift == 0) {
                    out[pos++] = digits[nib];
                    started = 1;
                }
            }
        }
        i++;
    }
    out[pos] = '\0';
}
