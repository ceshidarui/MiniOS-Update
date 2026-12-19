#ifndef MINIOS_NET_H
#define MINIOS_NET_H

#include <stdint.h>

/* Initialise protocol-stack state (call after nic_init()). */
void net_init(void);

/* Run the DHCP client. Returns 0 once an address is configured. */
int net_dhcp(void);

/* Send an ICMP echo request and wait for a reply. 0 on reply. */
int net_ping(uint32_t ip);

/* Print NIC / IP / ARP status. */
void net_info(void);
void net_arp_dump(void);

/* Parse "a.b.c.d" into a host-byte-order IPv4 address. 0 on success. */
int net_parse_ip(const char *text, uint32_t *out);

/* Format a host-order address as "a.b.c.d". */
void net_ip_to_str(uint32_t ip, char *out);

/* ------------------------------------------------------------------ *
 * Transport layer, shared by DNS / TCP / HTTP / the updater.
 * All addresses are in host byte order.
 * ------------------------------------------------------------------ */

int      net_have_ip(void);
uint32_t net_local_ip(void);
uint32_t net_netmask(void);
uint32_t net_gateway_ip(void);
uint32_t net_dns_ip(void);
void     net_get_mac(uint8_t mac[6]);

/* Send one IPv4 packet (ARP is resolved automatically). 0 on success. */
int net_ip_send(uint32_t dst_ip, uint8_t protocol,
                const uint8_t *payload, uint32_t len);

/* Send one UDP datagram. 0 on success. */
int net_udp_send(uint32_t src_ip, uint32_t dst_ip,
                 uint16_t src_port, uint16_t dst_port,
                 const uint8_t *data, uint32_t len);

/* Poll the NIC once (dispatch any queued frames). */
void net_pump_once(void);

/*
 * Pump the receiver until pred(ctx) is non-zero or timeout_ms elapses.
 * Time is measured from the PIT (real milliseconds), not loop iterations.
 * Returns 0 when pred became true, -1 on timeout.
 */
uint32_t net_millis(void);
void net_idle(void);

int net_wait_cond(int (*pred)(void *ctx), void *ctx, int timeout_ms);

/* UDP port used by the LAN text chat program (both sides listen here). */
#define CHAT_PORT 51515u

/* IPv6 link-local (derived from the NIC MAC address; always available when
 * a supported NIC is present).  Addresses are 16 bytes, network byte order. */
int  net_have_ip6(void);
void net_local_ip6(uint8_t out[16]);
int  net_parse_ip6(const char *text, uint8_t out[16]);
void net_ip6_to_str(const uint8_t addr[16], char *out);

/* Send one IPv6 UDP datagram over the link-local segment. 0 on success. */
int net_udp6_send(const uint8_t dst[16], uint16_t src_port, uint16_t dst_port,
                  const uint8_t *data, uint32_t len);

/* Hooks invoked by net.c when a datagram/segment arrives. */
void dns_input(uint32_t src_ip, uint16_t src_port,
               const uint8_t *payload, uint32_t len);
void chat_udp_input(int family, const void *src_addr,
                    uint16_t src_port, uint16_t dst_port,
                    const uint8_t *data, uint32_t len);
void tcp_input(uint32_t src_ip, uint32_t dst_ip,
               const uint8_t *payload, uint32_t len);

#endif
