#include "http.h"
#include "tcp.h"
#include "tls.h"

/* The TLS client is always linked in this build. */
#ifndef MINIOS_TLS
#define MINIOS_TLS 1
#endif
#include "string.h"

/*
 * Minimal HTTP/1.1 client.  Handles Content-Length and chunked bodies; the
 * connection is always closed after one request.
 */

#define HTTP_HEADER_CAP 3072
#define HTTP_REQUEST_CAP 2048

static uint8_t header[HTTP_HEADER_CAP];
static char request[HTTP_REQUEST_CAP];
static uint8_t chunk_scratch[512];

static int lower(int c)
{
    if (c >= 'A' && c <= 'Z') {
        return c - 'A' + 'a';
    }
    return c;
}

static int starts_with_ci(const uint8_t *p, uint32_t len, const char *prefix)
{
    uint32_t i = 0;

    while (prefix[i]) {
        if (i >= len || lower(p[i]) != lower((unsigned char)prefix[i])) {
            return 0;
        }
        i++;
    }
    return 1;
}

static void append(char *dst, uint32_t cap, const char *src)
{
    uint32_t pos = (uint32_t)strlen(dst);

    while (*src && pos + 1 < cap) {
        dst[pos++] = *src++;
    }
    dst[pos] = '\0';
}

static uint32_t parse_uint(const uint8_t *p, uint32_t len)
{
    uint32_t value = 0;
    uint32_t i = 0;

    while (i < len && p[i] == ' ') {
        i++;
    }
    while (i < len && p[i] >= '0' && p[i] <= '9') {
        value = value * 10u + (uint32_t)(p[i] - '0');
        i++;
    }
    return value;
}

static int hex_digit(uint8_t c)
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

/* Decode a chunked body in place; output never overtakes input. */
static uint32_t dechunk(uint8_t *data, uint32_t len)
{
    uint32_t in = 0;
    uint32_t out = 0;

    while (in < len) {
        uint32_t size = 0;
        int digit;
        int any = 0;

        while (in < len) {
            digit = hex_digit(data[in]);
            if (digit < 0) {
                break;
            }
            size = size * 16u + (uint32_t)digit;
            in++;
            any = 1;
        }
        if (!any) {
            break;
        }
        /* Skip the CRLF (and any chunk extensions) after the size. */
        while (in < len && data[in] != '\n') {
            in++;
        }
        if (in < len) {
            in++;
        }
        if (size == 0) {
            break;
        }
        if (in + size > len) {
            size = len - in;
        }
        memcpy(data + out, data + in, size);
        out += size;
        in += size;
        while (in < len && (data[in] == '\r' || data[in] == '\n')) {
            in++;
        }
    }
    return out;
}

static int tcp_stream_send(void *ctx, const void *data, uint32_t len)
{
    return tcp_send(*(int *)ctx, data, len);
}

static int tcp_stream_recv(void *ctx, void *data, uint32_t max)
{
    return tcp_recv(*(int *)ctx, data, max);
}

static void tcp_stream_close(void *ctx)
{
    tcp_close(*(int *)ctx);
}

void http_tcp_stream(HttpStream *stream, int *tcp_id)
{
    stream->ctx = tcp_id;
    stream->send = tcp_stream_send;
    stream->recv = tcp_stream_recv;
    stream->close = tcp_stream_close;
}

/* ---- connection that hides TCP vs TLS behind HttpStream ---------- */

static int conn_send(void *ctx, const void *data, uint32_t len)
{
    HttpConn *c = (HttpConn *)ctx;

    if (c->tls != 0) {
        return tls_send((Tls *)c->tls, data, len) == 0 ? 0 : -1;
    }
    return tcp_send(c->id, data, len) == 0 ? 0 : -1;
}

static int conn_recv(void *ctx, void *buf, uint32_t max)
{
    HttpConn *c = (HttpConn *)ctx;

    if (c->tls != 0) {
        return tls_recv((Tls *)c->tls, buf, max);
    }
    return tcp_recv(c->id, buf, max);
}

static void conn_close(void *ctx)
{
    HttpConn *c = (HttpConn *)ctx;

    if (c->tls != 0) {
        tls_close((Tls *)c->tls);
        c->tls = 0;
    } else if (c->id >= 0) {
        tcp_close(c->id);
        c->id = -1;
    }
}

int http_open(HttpConn *conn, const char *host, uint32_t ip, uint16_t port,
              int use_tls, int insecure, HttpStream *stream,
              char *err, uint32_t err_cap)
{
    conn->id = -1;
    conn->tls = 0;
    if (err != 0 && err_cap > 0) {
        err[0] = '\0';
    }

    if (use_tls) {
#if MINIOS_TLS
        int rc;

        rc = tls_connect((Tls **)&conn->tls, ip, port, host, insecure, err, err_cap);
        if (rc != 0 || conn->tls == 0) {
            /* Surface the raw code: the TLS layer may leave err empty. */
            if (err != 0 && err_cap > 4 && err[0] == '\0') {
                err[0] = 'r';
                err[1] = 'c';
                err[2] = '=';
                err[3] = (char)('0' + (rc < 0 ? -rc : rc) % 10);
                err[4] = '\0';
            }
            return rc == -2 ? -2 : -1;
        }
#else
        return -1;
#endif
    } else {
        conn->id = tcp_connect(ip, port);
        if (conn->id < 0) {
            return -1;
        }
    }

    stream->ctx = conn;
    stream->send = conn_send;
    stream->recv = conn_recv;
    stream->close = conn_close;
    return 0;
}

void http_close(HttpConn *conn)
{
    conn_close(conn);
}

/* ---- request / response ------------------------------------------ */

static void append_uint(char *dst, uint32_t cap, uint32_t value)
{
    char tmp[12];
    int n = 0;

    if (value == 0) {
        tmp[n++] = '0';
    }
    while (value > 0) {
        tmp[n++] = (char)('0' + (int)(value % 10u));
        value /= 10u;
    }
    while (n > 0) {
        uint32_t pos = (uint32_t)strlen(dst);

        if (pos + 1 >= cap) {
            break;
        }
        dst[pos] = tmp[--n];
        dst[pos + 1] = '\0';
    }
}

static int has_header(const char *headers, const char *name)
{
    uint32_t i = 0;

    if (headers == 0) {
        return 0;
    }
    while (headers[i]) {
        uint32_t j = 0;

        while (name[j] && headers[i + j] &&
               lower((unsigned char)headers[i + j]) ==
               lower((unsigned char)name[j])) {
            j++;
        }
        if (name[j] == '\0') {
            return 1;
        }
        /* advance to the next line */
        while (headers[i] && headers[i] != '\n') {
            i++;
        }
        if (headers[i]) {
            i++;
        }
    }
    return 0;
}

int http_request(HttpStream *stream, const char *method, const char *host,
                 const char *path, const char *extra_headers,
                 const uint8_t *body, uint32_t body_len,
                 uint8_t *out, uint32_t cap, uint32_t *out_len,
                 char *location, uint32_t location_cap)
{
    uint32_t got = 0;
    uint32_t header_len = 0;
    uint32_t body_start = 0;
    uint32_t content_length = 0;
    uint32_t body_have;
    int chunked = 0;
    int status = 0;
    uint32_t i;
    int n;

    if (location != 0 && location_cap > 0) {
        location[0] = '\0';
    }
    *out_len = 0;

    request[0] = '\0';
    append(request, sizeof(request), method);
    append(request, sizeof(request), " ");
    append(request, sizeof(request), path);
    append(request, sizeof(request), " HTTP/1.1\r\nHost: ");
    append(request, sizeof(request), host);
    append(request, sizeof(request), "\r\nUser-Agent: MiniOS\r\n");
    if (!has_header(extra_headers, "accept:")) {
        append(request, sizeof(request), "Accept: */*\r\n");
    }
    if (body != 0 && body_len > 0) {
        append(request, sizeof(request), "Content-Length: ");
        append_uint(request, sizeof(request), body_len);
        append(request, sizeof(request), "\r\n");
    }
    if (extra_headers != 0 && extra_headers[0]) {
        append(request, sizeof(request), extra_headers);
    }
    append(request, sizeof(request), "Connection: close\r\n\r\n");

    if (stream->send(stream->ctx, request, (uint32_t)strlen(request)) != 0) {
        return -1;
    }
    if (body != 0 && body_len > 0) {
        if (stream->send(stream->ctx, body, body_len) != 0) {
            return -1;
        }
    }

    /* Read until the header terminator is complete. */
    for (;;) {
        if (got >= HTTP_HEADER_CAP) {
            return -1;
        }
        n = stream->recv(stream->ctx, header + got, HTTP_HEADER_CAP - got);
        if (n <= 0) {
            return -1;
        }
        got += (uint32_t)n;

        for (i = 0; i + 3 < got; i++) {
            if (header[i] == '\r' && header[i + 1] == '\n' &&
                header[i + 2] == '\r' && header[i + 3] == '\n') {
                body_start = i + 4;
                header_len = body_start;
                break;
            }
        }
        if (header_len) {
            break;
        }
    }

    if (got < 12 || !starts_with_ci(header, got, "HTTP/")) {
        return -1;
    }
    status = (int)parse_uint(header + 9, 3);

    /* Walk the header lines. */
    i = 0;
    while (i < body_start) {
        uint32_t line_start = i;
        uint32_t line_end;

        while (i < body_start && header[i] != '\n') {
            i++;
        }
        line_end = i;
        if (i < body_start) {
            i++;
        }
        if (line_end > line_start && header[line_end - 1] == '\r') {
            line_end--;
        }

        {
            const uint8_t *line = header + line_start;
            uint32_t line_len = line_end - line_start;

            if (starts_with_ci(line, line_len, "content-length:")) {
                content_length = parse_uint(line + 15, line_len - 15);
            } else if (starts_with_ci(line, line_len, "transfer-encoding:")) {
                if (starts_with_ci(line + 18, line_len - 18, " chunked")) {
                    chunked = 1;
                }
            } else if (starts_with_ci(line, line_len, "location:") &&
                       location != 0 && location_cap > 1) {
                uint32_t k = 9;
                uint32_t o = 0;
                while (k < line_len && line[k] == ' ') {
                    k++;
                }
                while (k < line_len && o + 1 < location_cap) {
                    location[o++] = (char)line[k++];
                }
                location[o] = '\0';
            }
        }
    }

    /* Copy whatever part of the body arrived together with the header. */
    body_have = got - body_start;
    if (body_have > cap) {
        body_have = cap;
    }
    memcpy(out, header + body_start, body_have);
    got = body_have;

    if (chunked) {
        while (got < cap) {
            n = stream->recv(stream->ctx, out + got, cap - got);
            if (n <= 0) {
                break;
            }
            got += (uint32_t)n;
        }
        *out_len = dechunk(out, got);
        return status;
    }

    if (content_length > 0) {
        while (got < content_length) {
            uint32_t want = content_length - got;

            if (want > cap - got) {
                want = cap - got;
            }
            if (want == 0) {
                break;
            }
            n = stream->recv(stream->ctx, out + got, want);
            if (n <= 0) {
                break;
            }
            got += (uint32_t)n;
        }
    } else {
        /* No Content-Length: read until the peer closes. */
        while (got < cap) {
            n = stream->recv(stream->ctx, out + got, cap - got);
            if (n <= 0) {
                break;
            }
            got += (uint32_t)n;
        }
    }

    *out_len = got;
    (void)chunk_scratch;
    return status;
}

int http_download(HttpStream *stream, const char *host, const char *path,
                  uint8_t *out, uint32_t cap, uint32_t *out_len,
                  char *location, uint32_t location_cap)
{
    int status = http_request(stream, "GET", host, path, 0, 0, 0,
                              out, cap, out_len, location, location_cap);

    /* Keep the old contract: only 2xx bodies are meaningful to callers. */
    if (status < 200 || status >= 300) {
        *out_len = 0;
    }
    return status;
}
