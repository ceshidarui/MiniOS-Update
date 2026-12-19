#ifndef MINIOS_HTTP_H
#define MINIOS_HTTP_H

#include <stdint.h>

/*
 * Transport abstraction: an HTTP request can run over plain TCP today and
 * over a TLS record layer later without touching the HTTP code.
 */
typedef struct {
    void *ctx;
    int (*send)(void *ctx, const void *data, uint32_t len);
    int (*recv)(void *ctx, void *data, uint32_t max);
    void (*close)(void *ctx);
} HttpStream;

/* Build a stream that speaks plain TCP on top of a tcp_connect() id. */
void http_tcp_stream(HttpStream *stream, int *tcp_id);

/* A connection that is either plain TCP or TLS, hidden behind HttpStream. */
typedef struct {
    int id;
    void *tls;
} HttpConn;

/*
 * Connect to `ip`:`port`.  With `use_tls` the TLS handshake runs first and
 * `host` is used for SNI and the certificate name check.  Returns 0 on
 * success, -2 when the certificate is valid but names another host (usually
 * an intercepting proxy), -1 otherwise; `err` gets a human readable reason.
 */
int http_open(HttpConn *conn, const char *host, uint32_t ip, uint16_t port,
              int use_tls, int insecure, HttpStream *stream,
              char *err, uint32_t err_cap);

void http_close(HttpConn *conn);

/*
 * GET `path` from `host`.  On success the body lands in `out` (at most
 * `cap` bytes) and `*out_len` receives its length.  `location` is filled
 * for 3xx responses.  Returns the HTTP status code, or -1 on a transport
 * failure.
 */
int http_download(HttpStream *stream, const char *host, const char *path,
                  uint8_t *out, uint32_t cap, uint32_t *out_len,
                  char *location, uint32_t location_cap);

/*
 * Generic request: any method, extra header lines (`extra_headers` is
 * appended verbatim, each line must end with CRLF) and an optional body.
 * On a 2xx response the decoded body lands in `out`; for a non-2xx status
 * `out` still holds up to `cap` bytes of the error body so the caller can
 * print what the server complained about.
 */
int http_request(HttpStream *stream, const char *method, const char *host,
                 const char *path, const char *extra_headers,
                 const uint8_t *body, uint32_t body_len,
                 uint8_t *out, uint32_t cap, uint32_t *out_len,
                 char *location, uint32_t location_cap);

#endif
