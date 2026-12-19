#ifndef MINIOS_DNS_H
#define MINIOS_DNS_H

#include <stdint.h>

/*
 * Resolve a hostname to an IPv4 address (host byte order) with a single
 * A-record query against the DNS server learned over DHCP.
 * Returns 0 on success, -1 on failure/timeout.
 */
int dns_resolve(const char *name, uint32_t *out_ip);

#endif
