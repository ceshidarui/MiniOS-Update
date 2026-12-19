#ifndef MINIOS_TCP_H
#define MINIOS_TCP_H

#include <stdint.h>

/*
 * Minimal polled TCP client: one connection at a time, no SACK, no
 * window scaling, MSS 1460, a single 16 KiB receive buffer.
 * Sequence numbers are handled modulo 2^32.
 */

#define TCP_RX_BUFFER 8192

/* Open a connection.  Returns an id >= 0, or -1 on failure. */
int  tcp_connect(uint32_t ip, uint16_t port);

/* Send length bytes; returns 0 once acknowledged by the peer. */
int  tcp_send(int id, const void *data, uint32_t length);

/* Receive into buf. Returns bytes read (>0), 0 on EOF, -1 on timeout. */
int  tcp_recv(int id, void *buf, uint32_t max_length);

/* Send FIN and release the connection. */
void tcp_close(int id);

/* True once the peer has closed (FIN received). */
int  tcp_eof(int id);

#endif
