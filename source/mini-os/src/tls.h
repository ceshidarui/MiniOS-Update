#ifndef MINIOS_TLS_H
#define MINIOS_TLS_H

#include <stdint.h>

/*
 * Minimal TLS 1.2 client: ECDHE_ECDSA_WITH_AES_128_GCM_SHA256 over P-256
 * only, with a single leaf certificate.  No session resumption, no
 * renegotiation, no client certificates.
 */
typedef struct Tls Tls;

/* Handshake with `host` (used for SNI and the certificate SAN check). */
int tls_connect(Tls **out, uint32_t ip, uint16_t port, const char *host,
                int insecure, char *err, uint32_t err_cap);

int tls_send(Tls *t, const void *data, uint32_t len);
int tls_recv(Tls *t, void *buf, uint32_t max);
void tls_close(Tls *t);

#endif
