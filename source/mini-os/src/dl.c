#include "dl.h"
#include "dns.h"
#include "fat12.h"
#include "http.h"
#include "lang.h"
#include "net.h"
#include "nic.h"
#include "string.h"
#include "tcp.h"
#include "tls.h"
#include "update.h"
#include "vga.h"

/*
 * Wget-style downloader.
 *
 * update.c owns the "is there a newer kernel" logic and keeps the whole image
 * in RAM; this module is the opposite: it takes any http(s) link and writes
 * the body to disk as it arrives, so file size is bounded by the partition
 * rather than by free RAM.
 */

#define DL_HDR_CAP  1024
#define DL_HOST_CAP 160
#define DL_PATH_CAP 512
#define DL_BODY_CAP 1024
#define DL_MAX_HOPS 4
#define DL_ATTEMPTS 3

static uint8_t dl_hdr[DL_HDR_CAP];

typedef struct {
    int id;
    Tls *tls;
} Conn;

/* ------------------------------------------------------------------ *
 * small helpers
 * ------------------------------------------------------------------ */

static void out(const char *text)
{
    vga_write(text);
}

static void outln(const char *text)
{
    out(text);
    out("\n");
}

static void out_num(uint32_t value)
{
    char tmp[12];
    int n = 0;

    if (value == 0) {
        out("0");
        return;
    }
    while (value > 0 && n < 11) {
        tmp[n++] = (char)('0' + value % 10);
        value /= 10;
    }
    while (n > 0) {
        char one[2];
        one[0] = tmp[--n];
        one[1] = '\0';
        out(one);
    }
}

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

/* ------------------------------------------------------------------ *
 * URL parsing
 * ------------------------------------------------------------------ */

typedef struct {
    int tls;
    uint16_t port;
    char host[DL_HOST_CAP];
    char path[DL_PATH_CAP];
} Url;

static int url_parse(const char *text, Url *url)
{
    const char *p = text;
    uint32_t h = 0;
    uint32_t q = 0;

    memset(url, 0, sizeof(*url));
    url->tls = 1;
    url->port = 443;

    if (starts_with_ci((const uint8_t *)p, (uint32_t)strlen(p), "https://")) {
        p += 8;
    } else if (starts_with_ci((const uint8_t *)p, (uint32_t)strlen(p),
                              "http://")) {
        p += 7;
        url->tls = 0;
        url->port = 80;
    } else if (strchr(p, '/') != 0 && strchr(p, ':') != 0) {
        /* Bare host/path without a scheme: assume HTTPS. */
    }

    while (*p && *p != '/' && *p != ':' && *p != '?' && h + 1 < DL_HOST_CAP) {
        url->host[h++] = *p++;
    }
    url->host[h] = '\0';

    if (h == 0) {
        return -1;
    }

    if (*p == ':') {
        uint32_t port = 0;

        p++;
        while (*p >= '0' && *p <= '9') {
            port = port * 10u + (uint32_t)(*p - '0');
            p++;
        }
        if (port == 0 || port > 65535u) {
            return -1;
        }
        url->port = (uint16_t)port;
    }

    if (*p != '/') {
        url->path[q++] = '/';
    }
    while (*p && q + 1 < DL_PATH_CAP) {
        url->path[q++] = *p++;
    }
    url->path[q] = '\0';
    if (url->path[0] == '\0') {
        strcpy(url->path, "/");
    }
    return 0;
}

/* ------------------------------------------------------------------ *
 * connection glue (plain TCP or TLS behind one pair of calls)
 * ------------------------------------------------------------------ */

static int conn_send(void *ctx, const void *data, uint32_t len)
{
    Conn *c = (Conn *)ctx;

    if (c->tls != 0) {
        return tls_send(c->tls, data, len) == 0 ? 0 : -1;
    }
    return tcp_send(c->id, data, len) == 0 ? 0 : -1;
}

static int conn_recv(void *ctx, void *buf, uint32_t max)
{
    Conn *c = (Conn *)ctx;

    if (c->tls != 0) {
        return tls_recv(c->tls, buf, max);
    }
    return tcp_recv(c->id, buf, max);
}

static void conn_close(void *ctx)
{
    Conn *c = (Conn *)ctx;

    if (c->tls != 0) {
        tls_close(c->tls);
        c->tls = 0;
    } else if (c->id >= 0) {
        tcp_close(c->id);
        c->id = -1;
    }
}

static int resolve_host(const char *host, uint32_t *ip)
{
    if (net_parse_ip(host, ip) == 0) {
        return 0;
    }
    return dns_resolve(host, ip);
}

static int conn_open(const Url *url, uint32_t ip, Conn *conn)
{
    char err[96];

    conn->id = -1;
    conn->tls = 0;

    if (url->tls) {
        int rc;

        out("tls: handshake with ");
        out(url->host);
        outln(" ...");
        err[0] = '\0';
        rc = tls_connect(&conn->tls, ip, url->port, url->host, 0, err,
                         sizeof(err));
        if (rc != 0 || conn->tls == 0) {
            out("tls: ");
            outln(err[0] ? err : "handshake failed");
            return -1;
        }
        outln("tls: handshake done");
    } else {
        conn->id = tcp_connect(ip, url->port);
        if (conn->id < 0) {
            outln("tcp: connect failed");
            return -1;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ *
 * buffered reader
 * ------------------------------------------------------------------ */

typedef struct {
    Conn *conn;
    uint8_t buf[DL_BODY_CAP];
    uint32_t pos;
    uint32_t len;
    int eof;
} Reader;

static int rd_more(Reader *r)
{
    int n;

    if (r->eof) {
        return 0;
    }
    n = conn_recv(r->conn, r->buf, sizeof(r->buf));
    if (n <= 0) {
        r->eof = 1;
        return 0;
    }
    r->pos = 0;
    r->len = (uint32_t)n;
    return n;
}

/* Read up to `want` bytes; returns how many landed. */
static uint32_t rd_read(Reader *r, void *dst, uint32_t want)
{
    uint8_t *p = (uint8_t *)dst;
    uint32_t got = 0;

    while (got < want) {
        uint32_t avail;

        if (r->pos >= r->len && rd_more(r) == 0) {
            break;
        }
        avail = r->len - r->pos;
        if (avail > want - got) {
            avail = want - got;
        }
        memcpy(p + got, r->buf + r->pos, avail);
        r->pos += avail;
        got += avail;
    }
    return got;
}

/* Read one CRLF-terminated line, without the terminator. */
static int rd_line(Reader *r, char *dst, uint32_t cap)
{
    uint32_t n = 0;
    int any = 0;

    for (;;) {
        uint8_t c;

        if (r->pos >= r->len && rd_more(r) == 0) {
            break;
        }
        c = r->buf[r->pos++];
        any = 1;
        if (c == '\n') {
            break;
        }
        if (c == '\r') {
            continue;
        }
        if (n + 1 < cap) {
            dst[n++] = (char)c;
        }
    }
    dst[n] = '\0';
    return any;
}

/* ------------------------------------------------------------------ *
 * request + headers
 * ------------------------------------------------------------------ */

typedef struct {
    int status;
    uint32_t content_length;
    int chunked;
    int have_length;
    char location[DL_PATH_CAP];
} Response;

static int build_request(const Url *url, char *dl_req, uint32_t cap)
{
    uint32_t n = 0;
    const char *parts[8];
    int i;

    dl_req[0] = '\0';
    parts[0] = "GET ";
    parts[1] = url->path;
    parts[2] = " HTTP/1.1\r\nHost: ";
    parts[3] = url->host;
    parts[4] = "\r\nUser-Agent: MiniOS/";
    parts[5] = MINIOS_VERSION;
    parts[6] = "\r\nAccept: */*\r\nConnection: close\r\n\r\n";
    parts[7] = 0;

    for (i = 0; parts[i] != 0; i++) {
        const char *s = parts[i];

        while (*s && n + 1 < cap) {
            dl_req[n++] = *s++;
        }
    }
    dl_req[n] = '\0';
    return 0;
}

static int read_response(Reader *r, Response *resp)
{
    uint32_t got = 0;
    uint32_t body_start = 0;
    uint32_t i;

    memset(resp, 0, sizeof(*resp));

    for (;;) {
        int n;

        if (got >= DL_HDR_CAP) {
            return -1;
        }
        n = conn_recv(r->conn, dl_hdr + got, DL_HDR_CAP - got);
        if (n <= 0) {
            return -1;
        }
        got += (uint32_t)n;
        for (i = 0; i + 3 < got; i++) {
            if (dl_hdr[i] == '\r' && dl_hdr[i + 1] == '\n' &&
                dl_hdr[i + 2] == '\r' && dl_hdr[i + 3] == '\n') {
                body_start = i + 4;
                break;
            }
        }
        if (body_start != 0) {
            break;
        }
    }

    if (got < 12 || !starts_with_ci(dl_hdr, got, "HTTP/")) {
        return -1;
    }
    resp->status = (int)parse_uint(dl_hdr + 9, 3);

    i = 0;
    while (i < body_start) {
        uint32_t line_start = i;
        uint32_t line_end;

        while (i < body_start && dl_hdr[i] != '\n') {
            i++;
        }
        line_end = i;
        if (i < body_start) {
            i++;
        }
        if (line_end > line_start && dl_hdr[line_end - 1] == '\r') {
            line_end--;
        }

        {
            const uint8_t *line = dl_hdr + line_start;
            uint32_t len = line_end - line_start;

            if (starts_with_ci(line, len, "content-length:")) {
                resp->content_length = parse_uint(line + 15, len - 15);
                resp->have_length = 1;
            } else if (starts_with_ci(line, len, "transfer-encoding:")) {
                if (starts_with_ci(line + 18, len - 18, " chunked")) {
                    resp->chunked = 1;
                }
            } else if (starts_with_ci(line, len, "location:")) {
                uint32_t k = 9;
                uint32_t o = 0;

                while (k < len && line[k] == ' ') {
                    k++;
                }
                while (k < len && o + 1 < sizeof(resp->location)) {
                    resp->location[o++] = (char)line[k++];
                }
                resp->location[o] = '\0';
            }
        }
    }

    /* Whatever body bytes arrived with the header belong to the reader. */
    memcpy(r->buf, dl_hdr + body_start, got - body_start);
    r->pos = 0;
    r->len = got - body_start;
    r->eof = 0;
    return 0;
}

/* ------------------------------------------------------------------ *
 * body streaming
 * ------------------------------------------------------------------ */

typedef struct {
    FatWriter *w;
    uint32_t total;
    uint32_t mark;
    int failed;
} Sink;

static int sink_push(Sink *s, const void *data, uint32_t len)
{
    if (len == 0) {
        return 0;
    }
    if (fat_writer_write(s->w, data, len) != 0) {
        s->failed = 1;
        return -1;
    }
    s->total += len;
    if (s->total - s->mark >= 32768u) {
        out(".");
        s->mark = s->total;
    }
    return 0;
}

static int stream_body(Reader *r, const Response *resp, Sink *sink)
{
    uint8_t scratch[1024];

    if (resp->chunked) {
        for (;;) {
            char line[64];
            uint32_t size = 0;
            int any = 0;
            uint32_t i = 0;

            if (!rd_line(r, line, sizeof(line))) {
                break;
            }
            while (line[i]) {
                int d = hex_digit((uint8_t)line[i]);

                if (d < 0) {
                    break;
                }
                size = size * 16u + (uint32_t)d;
                any = 1;
                i++;
            }
            if (!any) {
                continue;
            }
            if (size == 0) {
                break;
            }
            while (size > 0) {
                uint32_t take = size < sizeof(scratch) ? size : sizeof(scratch);
                uint32_t got = rd_read(r, scratch, take);

                if (got == 0) {
                    return -1;
                }
                if (sink_push(sink, scratch, got) != 0) {
                    return -1;
                }
                size -= got;
            }
            rd_line(r, line, sizeof(line));   /* trailing CRLF */
        }
        return 0;
    }

    if (resp->have_length) {
        uint32_t left = resp->content_length;

        while (left > 0) {
            uint32_t take = left < sizeof(scratch) ? left : sizeof(scratch);
            uint32_t got = rd_read(r, scratch, take);

            if (got == 0) {
                return -1;
            }
            if (sink_push(sink, scratch, got) != 0) {
                return -1;
            }
            left -= got;
        }
        return 0;
    }

    for (;;) {
        uint32_t got = rd_read(r, scratch, sizeof(scratch));

        if (got == 0) {
            break;
        }
        if (sink_push(sink, scratch, got) != 0) {
            return -1;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ *
 * entry point
 * ------------------------------------------------------------------ */

#define ONE_OK       0
#define ONE_RETRY    1
#define ONE_GIVE_UP  2

static int one_fetch(const Url *start, uint32_t directory_cluster,
                     const char *name, uint32_t *bytes_out)
{
    Url url = *start;
    int hop;

    for (hop = 0; hop < DL_MAX_HOPS; hop++) {
        uint32_t ip;
        char ip_text[20];
        Reader reader;
        Response resp;
        Conn conn;

        if (resolve_host(url.host, &ip) != 0) {
            out(tr("wget: cannot resolve ", "wget：无法解析域名 "));
            outln(url.host);
            return ONE_GIVE_UP;
        }
        net_ip_to_str(ip, ip_text);
        out("wget: ");
        out(url.host);
        out(" -> ");
        outln(ip_text);

        if (conn_open(&url, ip, &conn) != 0) {
            return ONE_RETRY;
        }

        memset(&reader, 0, sizeof(reader));
        reader.conn = &conn;

        {
            char request[DL_PATH_CAP + DL_HOST_CAP + 96];

            build_request(&url, request, sizeof(request));
            if (conn_send(&conn, request, (uint32_t)strlen(request)) != 0) {
                outln(tr("wget: send failed.", "wget：发送请求失败。"));
                conn_close(&conn);
                return ONE_RETRY;
            }
        }

        if (read_response(&reader, &resp) != 0) {
            outln(tr("wget: bad response.", "wget：响应无法解析。"));
            conn_close(&conn);
            return ONE_RETRY;
        }

        out(tr("wget: HTTP ", "wget：HTTP 状态码 "));
        out_num((uint32_t)resp.status);
        outln("");

        if (resp.status >= 300 && resp.status < 400 && resp.location[0]) {
            Url next;

            conn_close(&conn);
            if (url_parse(resp.location, &next) != 0 ||
                next.host[0] == '\0') {
                /* Relative Location: keep host, replace path. */
                next = url;
                if (resp.location[0] == '/') {
                    strncpy(next.path, resp.location, DL_PATH_CAP - 1);
                    next.path[DL_PATH_CAP - 1] = '\0';
                } else {
                    uint32_t k = 0;
                    uint32_t cut = 0;
                    int slash = -1;

                    while (next.path[k]) {
                        if (next.path[k] == '/') {
                            slash = (int)k;
                        }
                        k++;
                    }
                    if (slash <= 0) {
                        next.path[0] = '/';
                        next.path[1] = '\0';
                    } else {
                        cut = (uint32_t)slash + 1u;
                        next.path[cut] = '\0';
                    }
                    strncat(next.path, resp.location,
                            DL_PATH_CAP - strlen(next.path) - 1);
                }
            }
            url = next;
            out(tr("wget: redirect to ", "wget：跳转到 "));
            outln(url.path);
            continue;
        }

        if (resp.status != 200) {
            conn_close(&conn);
            outln(tr("wget: server did not return 200.",
                     "wget：服务器没有返回 200。"));
            return ONE_GIVE_UP;
        }

        {
            FatWriter writer;
            Sink sink;
            int rc;

            if (fat_writer_open(directory_cluster, name, &writer) != 0) {
                conn_close(&conn);
                outln(tr("wget: cannot create the target file.",
                         "wget：无法创建目标文件。"));
                return ONE_GIVE_UP;
            }

            sink.w = &writer;
            sink.total = 0;
            sink.mark = 0;
            sink.failed = 0;

            rc = stream_body(&reader, &resp, &sink);
            conn_close(&conn);
            if (sink.total > 0) {
                outln("");
            }
            if (rc != 0 || sink.failed) {
                fat_writer_close(&writer, 0);
                return ONE_RETRY;
            }
            if (fat_writer_close(&writer, 1) != 0) {
                return ONE_RETRY;
            }
            if (bytes_out != 0) {
                *bytes_out = sink.total;
            }
            return ONE_OK;
        }
    }

    outln(tr("wget: too many redirects.", "wget：重定向次数过多。"));
    return ONE_GIVE_UP;
}

int dl_fetch_to(uint32_t directory_cluster, const char *name,
                const char *url_text, uint32_t *bytes_out)
{
    Url url;
    int attempt;

    if (bytes_out != 0) {
        *bytes_out = 0;
    }

    if (url_parse(url_text, &url) != 0) {
        outln(tr("wget: bad URL (need http:// or https://).",
                 "wget：链接格式不对（需要 http:// 或 https://）。"));
        return -1;
    }
    if (!nic_present()) {
        outln(tr("wget: no NIC present.", "wget：没有检测到网卡。"));
        return -1;
    }
    if (!net_have_ip()) {
        outln(tr("wget: no IP yet, running DHCP...",
                 "wget：还没有 IP，正在运行 DHCP……"));
        if (net_dhcp() != 0) {
            outln(tr("wget: DHCP failed.", "wget：DHCP 失败。"));
            return -1;
        }
    }

    for (attempt = 0; attempt < DL_ATTEMPTS; attempt++) {
        int rc;

        if (attempt > 0) {
            outln(tr("wget: retrying from scratch...",
                     "wget：从头重试……"));
        }
        rc = one_fetch(&url, directory_cluster, name, bytes_out);
        if (rc == ONE_OK) {
            return 0;
        }
        if (rc == ONE_GIVE_UP) {
            return -1;
        }
        outln(tr("wget: transfer interrupted, partial file removed.",
                 "wget：传输中断，已删除半截文件。"));
    }
    return -1;
}
