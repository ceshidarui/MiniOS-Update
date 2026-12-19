#include "tls.h"
#include "aes.h"
#include "p256.h"
#include "ports.h"
#include "sha256.h"
#include "string.h"
#include "tcp.h"
#include "rsa.h"


/*
 * TLS 1.2 client for one cipher suite: TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256
 * (0xC02B) over NIST P-256.
 *
 * Certificate handling is deliberately narrow: the leaf certificate must be
 * currently valid, must name the host we asked for (dNSName or IP SAN), and
 * its public key must verify the ServerKeyExchange signature.  The chain up
 * to a root is NOT validated yet - see the note in README.
 */

#define TLS_RECORD_MAX 6144u
#define TLS_HS_MAX 9216u

#define RT_CCS 20
#define RT_ALERT 21
#define RT_HANDSHAKE 22
#define RT_APPDATA 23

#define HS_CLIENT_HELLO 1
#define HS_SERVER_HELLO 2
#define HS_CERTIFICATE 11
#define HS_SERVER_KEY_EXCHANGE 12
#define HS_SERVER_HELLO_DONE 14
#define HS_CLIENT_KEY_EXCHANGE 16
#define HS_FINISHED 20

#define CIPHER_ECDHE_ECDSA_AES128_GCM 0xC02Bu
#define CIPHER_ECDHE_RSA_AES128_GCM 0xC02Fu
#define SIG_RSA_SHA256 0x0401u
#define SIG_ECDSA_SHA256 0x0403u

struct Tls {
    int tcp;
    uint8_t client_random[32];
    uint8_t server_random[32];
    uint8_t master[48];
    uint8_t client_key[16];
    uint8_t server_key[16];
    uint8_t client_iv[4];
    uint8_t server_iv[4];
    uint64_t seq_out;
    uint64_t seq_in;
    int enc_out;
    int enc_in;
    Sha256 transcript;

    uint8_t record[TLS_RECORD_MAX + 512];
    uint32_t record_len;
    uint32_t record_pos;

    uint8_t hs[TLS_HS_MAX];
    uint32_t hs_len;

    uint8_t out[TLS_RECORD_MAX + 512];   /* handshake message scratch */
    uint8_t wire[TLS_RECORD_MAX + 512];  /* encrypted record scratch */
    uint8_t our_pub[65];
    uint16_t cipher;
    uint8_t cert_n[512];
    uint32_t cert_n_len;
    uint8_t cert_e[8];
    uint32_t cert_e_len;
};

static Tls tls_instance;

/* ------------------------------------------------------------------ *
 * byte helpers
 * ------------------------------------------------------------------ */

static uint16_t get16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static uint32_t get24(const uint8_t *p)
{
    return ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
}

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void put24(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 16);
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)v;
}

/* ------------------------------------------------------------------ *
 * PRF (P_SHA256)
 * ------------------------------------------------------------------ */

static void prf(const uint8_t *secret, uint32_t secret_len, const char *label,
                const uint8_t *seed1, uint32_t seed1_len,
                const uint8_t *seed2, uint32_t seed2_len,
                uint8_t *out, uint32_t out_len)
{
    uint8_t seed[256];
    uint32_t slen = 0;
    uint32_t i;
    uint8_t a[32];
    uint8_t block[32];
    uint32_t filled = 0;

    while (label[slen] && slen < 200) {
        seed[slen] = (uint8_t)label[slen];
        slen++;
    }
    for (i = 0; i < seed1_len && slen < sizeof(seed); i++) {
        seed[slen++] = seed1[i];
    }
    for (i = 0; i < seed2_len && slen < sizeof(seed); i++) {
        seed[slen++] = seed2[i];
    }

    hmac_sha256(secret, secret_len, seed, slen, a);

    while (filled < out_len) {
        uint8_t input[288];
        uint32_t n = 0;

        for (i = 0; i < 32; i++) {
            input[n++] = a[i];
        }
        for (i = 0; i < slen; i++) {
            input[n++] = seed[i];
        }
        hmac_sha256(secret, secret_len, input, n, block);

        for (i = 0; i < 32 && filled < out_len; i++) {
            out[filled++] = block[i];
        }
        hmac_sha256(secret, secret_len, a, 32, a);
    }
}

/* ------------------------------------------------------------------ *
 * DER / X.509
 * ------------------------------------------------------------------ */

typedef struct {
    uint8_t tag;
    const uint8_t *value;
    uint32_t len;
    const uint8_t *next;
} Der;

static int der_read(const uint8_t *p, const uint8_t *end, Der *out)
{
    uint32_t len = 0;
    uint32_t count;
    uint32_t i;

    if (p >= end) {
        return -1;
    }
    out->tag = *p++;
    if (p >= end) {
        return -1;
    }
    if ((*p & 0x80) == 0) {
        len = *p++;
    } else {
        count = *p & 0x7F;
        p++;
        if (count == 0 || count > 3) {
            return -1;
        }
        for (i = 0; i < count; i++) {
            if (p >= end) {
                return -1;
            }
            len = (len << 8) | *p++;
        }
    }
    if ((uint32_t)(end - p) < len) {
        return -1;
    }
    out->value = p;
    out->len = len;
    out->next = p + len;
    return 0;
}

typedef struct {
    const uint8_t *not_before;
    uint32_t not_before_len;
    const uint8_t *not_after;
    uint32_t not_after_len;
    const uint8_t *point; /* 65 byte uncompressed P-256 point */
    const uint8_t *rsa_n;
    uint32_t rsa_n_len;
    const uint8_t *rsa_e;
    uint32_t rsa_e_len;
    int key_type; /* 1 = id-ecPublicKey, 2 = rsaEncryption */
    const uint8_t *san;
    uint32_t san_len;
} CertInfo;

static const uint8_t *find_bit_string_point(const uint8_t *val, uint32_t len)
{
    /* SubjectPublicKeyInfo BIT STRING: unused-bits byte then 0x04||X||Y */
    if (len >= 66 && val[0] == 0x00 && val[1] == 0x04) {
        return val + 1;
    }
    return 0;
}

static int x509_parse(const uint8_t *cert, uint32_t len, CertInfo *info)
{
    Der tbs;
    Der field;
    const uint8_t *p;
    const uint8_t *end;
    int step = 0;

    {
        uint8_t *zero = (uint8_t *)info;
        uint32_t i;

        for (i = 0; i < sizeof(*info); i++) {
            zero[i] = 0;
        }
    }

    /* `cert` points at the contents of the Certificate SEQUENCE, which
       begins with tbsCertificate. */
    if (der_read(cert, cert + len, &tbs) != 0 || tbs.tag != 0x30) {
        return -1;
    }

    p = tbs.value;
    end = tbs.value + tbs.len;

    while (p < end) {
        if (der_read(p, end, &field) != 0) {
            return -1;
        }
        p = field.next;

        if (field.tag == 0xA0) { /* version */
            continue;
        }
        step++;
        if (step == 1) { /* serialNumber */
            continue;
        }
        if (step == 2) { /* signature algorithm */
            continue;
        }
        if (step == 3) { /* issuer */
            continue;
        }
        if (step == 4) { /* validity */
            Der time;

            if (der_read(field.value, field.next, &time) != 0) {
                return -1;
            }
            info->not_before = time.value;
            info->not_before_len = time.len;
            if (der_read(time.next, field.next, &time) != 0) {
                return -1;
            }
            info->not_after = time.value;
            info->not_after_len = time.len;
            continue;
        }
        if (step == 5) { /* subject */
            continue;
        }
        if (step == 6) { /* subjectPublicKeyInfo */
            Der alg;
            Der bits;

            if (der_read(field.value, field.next, &alg) != 0) {
                return -1;
            }
            if (der_read(alg.next, field.next, &bits) != 0) {
                return -1;
            }
            if (bits.tag != 0x03) {
                return -1;
            }
            {
                static const uint8_t oid_rsa[9] = { 0x2A, 0x86, 0x48, 0x86,
                                                    0xF7, 0x0D, 0x01, 0x01,
                                                    0x01 };
                static const uint8_t oid_ec[7] = { 0x2A, 0x86, 0x48, 0xCE,
                                                   0x3D, 0x02, 0x01 };
                Der oid;

                if (der_read(alg.value, alg.value + alg.len, &oid) != 0 ||
                    oid.tag != 0x06) {
                    return -1;
                }
                if (oid.len == 9 && memcmp(oid.value, oid_rsa, 9) == 0) {
                    Der seq;
                    Der part;
                    uint32_t skip;

                    info->key_type = 2;
                    if (bits.len < 3 || bits.value[0] != 0) {
                        return -1;
                    }
                    if (der_read(bits.value + 1, bits.value + bits.len,
                                 &seq) != 0 || seq.tag != 0x30) {
                        return -1;
                    }
                    if (der_read(seq.value, seq.value + seq.len, &part) != 0 ||
                        part.tag != 0x02) {
                        return -1;
                    }
                    skip = 0;
                    while (skip + 1 < part.len && part.value[skip] == 0) {
                        skip++;
                    }
                    info->rsa_n = part.value + skip;
                    info->rsa_n_len = part.len - skip;
                    if (der_read(part.next, seq.value + seq.len, &part) != 0 ||
                        part.tag != 0x02) {
                        return -1;
                    }
                    skip = 0;
                    while (skip + 1 < part.len && part.value[skip] == 0) {
                        skip++;
                    }
                    info->rsa_e = part.value + skip;
                    info->rsa_e_len = part.len - skip;
                    continue;
                }
                if (oid.len != 7 || memcmp(oid.value, oid_ec, 7) != 0) {
                    return -1;
                }
                info->key_type = 1;
            }
            info->point = find_bit_string_point(bits.value, bits.len);
            continue;
        }
        if (field.tag == 0xA3) { /* extensions */
            Der list;
            Der ext;

            if (der_read(field.value, field.next, &list) != 0 ||
                list.tag != 0x30) {
                return -1;
            }
            {
                const uint8_t *q = list.value;
                const uint8_t *qend = list.value + list.len;

                while (q < qend) {
                    Der oid;
                    Der value;

                    if (der_read(q, qend, &ext) != 0 || ext.tag != 0x30) {
                        return -1;
                    }
                    q = ext.next;
                    if (der_read(ext.value, ext.next, &oid) != 0 ||
                        oid.tag != 0x06) {
                        return -1;
                    }
                    /* skip optional critical BOOLEAN */
                    if (der_read(oid.next, ext.next, &value) != 0) {
                        return -1;
                    }
                    if (value.tag == 0x01) {
                        if (der_read(value.next, ext.next, &value) != 0) {
                            return -1;
                        }
                    }
                    if (value.tag != 0x04) {
                        return -1;
                    }
                    /* 2.5.29.17 = subjectAltName */
                    if (oid.len == 3 && oid.value[0] == 0x55 &&
                        oid.value[1] == 0x1D && oid.value[2] == 0x11) {
                        info->san = value.value;
                        info->san_len = value.len;
                    }
                }
            }
        }
    }

    return (info->point != 0 || info->key_type == 2) ? 0 : -1;
}

/* ------------------------------------------------------------------ *
 * clock (CMOS RTC)
 * ------------------------------------------------------------------ */

static uint8_t cmos(uint8_t reg)
{
    outb(0x70, reg);
    return inb(0x71);
}

static uint32_t cmos_bcd(uint8_t reg)
{
    uint8_t v = cmos(reg);

    return (uint32_t)((v >> 4) * 10 + (v & 0x0F));
}

static int32_t days_from_civil(int32_t y, int32_t m, int32_t d)
{
    int32_t era;
    uint32_t yoe;
    uint32_t doy;
    uint32_t doe;

    y -= m <= 2;
    era = (y >= 0 ? y : y - 399) / 400;
    yoe = (uint32_t)(y - era * 400);
    doy = (uint32_t)((153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1);
    doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int32_t)doe - 719468;
}

static uint32_t rtc_now(void)
{
#ifdef TLS_HOST_TEST
    return 1797076800u; /* 2026-12-12 12:00 UTC, for host side tests */
#endif
    uint32_t sec = cmos_bcd(0x00);
    uint32_t min = cmos_bcd(0x02);
    uint32_t hour = cmos_bcd(0x04);
    uint32_t day = cmos_bcd(0x07);
    uint32_t mon = cmos_bcd(0x08);
    uint32_t year = cmos_bcd(0x09);
    int32_t days;

    if (year > 79) {
        year += 1900;
    } else {
        year += 2000;
    }
    days = days_from_civil((int32_t)year, (int32_t)mon, (int32_t)day);
    return (uint32_t)days * 86400u + hour * 3600u + min * 60u + sec;
}

/* UTCTime "YYMMDDHHMMSSZ" or GeneralizedTime "YYYYMMDDHHMMSSZ" */
static int parse_cert_time(const uint8_t *p, uint32_t len, uint32_t *out)
{
    int year;
    uint32_t idx;
    uint32_t mon;
    uint32_t day;
    uint32_t hour;
    uint32_t min;
    uint32_t sec;
    int32_t days;

    if (len < 12) {
        return -1;
    }
    if (len >= 15 && p[len - 1] == 'Z' && p[0] == '2' && p[1] == '0' &&
        p[2] < '9') {
        year = (p[0] - '0') * 1000 + (p[1] - '0') * 100 + (p[2] - '0') * 10 +
               (p[3] - '0');
        idx = 4;
    } else {
        year = (p[0] - '0') * 10 + (p[1] - '0');
        year += (year < 50) ? 2000 : 1900;
        idx = 2;
    }
    if (idx + 10 > len) {
        return -1;
    }
    mon = (uint32_t)((p[idx] - '0') * 10 + (p[idx + 1] - '0'));
    day = (uint32_t)((p[idx + 2] - '0') * 10 + (p[idx + 3] - '0'));
    hour = (uint32_t)((p[idx + 4] - '0') * 10 + (p[idx + 5] - '0'));
    min = (uint32_t)((p[idx + 6] - '0') * 10 + (p[idx + 7] - '0'));
    sec = (uint32_t)((p[idx + 8] - '0') * 10 + (p[idx + 9] - '0'));

    days = days_from_civil(year, (int32_t)mon, (int32_t)day);
    *out = (uint32_t)days * 86400u + hour * 3600u + min * 60u + sec;
    return 0;
}

static int cert_time_ok(const CertInfo *info)
{
    uint32_t now = rtc_now();
    uint32_t from;
    uint32_t to;

    if (parse_cert_time(info->not_before, info->not_before_len, &from) != 0 ||
        parse_cert_time(info->not_after, info->not_after_len, &to) != 0) {
        return 0;
    }
    return now >= from && now <= to;
}

static uint8_t ascii_lower(uint8_t c)
{
    return (c >= 'A' && c <= 'Z') ? (uint8_t)(c - 'A' + 'a') : c;
}

static int host_matches(const uint8_t *name, uint32_t len, const char *host)
{
    uint32_t i;
    uint32_t hlen = (uint32_t)strlen(host);

    /* "*.example.com" matches exactly one extra label */
    if (len >= 2 && name[0] == '*' && name[1] == '.') {
        uint32_t suffix = len - 1; /* ".example.com" */
        uint32_t prefix;

        if (hlen <= suffix + 1) {
            return 0;
        }
        for (i = 0; i < suffix; i++) {
            if (ascii_lower(name[1 + i]) !=
                ascii_lower((uint8_t)host[hlen - suffix + i])) {
                return 0;
            }
        }
        prefix = hlen - suffix;
        for (i = 0; i < prefix; i++) {
            if (host[i] == '.') {
                return 0;
            }
        }
        return 1;
    }

    if (hlen != len) {
        return 0;
    }
    for (i = 0; i < len; i++) {
        if (ascii_lower(name[i]) != ascii_lower((uint8_t)host[i])) {
            return 0;
        }
    }
    return 1;
}

static int cert_dns_ok(const CertInfo *info, const char *host, uint32_t ip)
{
    Der list;
    const uint8_t *p;
    const uint8_t *end;

    if (info->san == 0) {
        return 0;
    }
    if (der_read(info->san, info->san + info->san_len, &list) != 0 ||
        list.tag != 0x30) {
        return 0;
    }

    p = list.value;
    end = list.value + list.len;
    while (p < end) {
        Der name;

        if (der_read(p, end, &name) != 0) {
            return 0;
        }
        p = name.next;
        if (name.tag == 0x82 && host_matches(name.value, name.len, host)) {
            return 1;
        }
        if (name.tag == 0x87 && name.len == 4) {
            uint32_t addr = ((uint32_t)name.value[0] << 24) |
                            ((uint32_t)name.value[1] << 16) |
                            ((uint32_t)name.value[2] << 8) | name.value[3];

            if (addr == ip) {
                return 1;
            }
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ *
 * record layer
 * ------------------------------------------------------------------ */

/* tcp_send() takes the whole buffer and returns 0 on success, -1 on error. */
static int send_all(Tls *t, const uint8_t *data, uint32_t len)
{
    if (len == 0) {
        return 0;
    }
    return tcp_send(t->tcp, data, len) == 0 ? 0 : -1;
}

static int recv_all(Tls *t, uint8_t *data, uint32_t len)
{
    while (len > 0) {
        int n = tcp_recv(t->tcp, data, len);

        if (n <= 0) {
            return -1;
        }
        data += n;
        len -= (uint32_t)n;
    }
    return 0;
}

static void write_seq(uint8_t out[8], uint64_t seq)
{
    int i;

    for (i = 0; i < 8; i++) {
        out[i] = (uint8_t)(seq >> (56 - 8 * i));
    }
}

static int record_send(Tls *t, uint8_t type, const uint8_t *data, uint32_t len)
{
    uint8_t header[5];
    uint32_t total;


    header[0] = type;
    header[1] = 0x03;
    header[2] = 0x03;

    if (!t->enc_out) {
        put16(header + 3, (uint16_t)len);
        if (send_all(t, header, 5) != 0 || send_all(t, data, len) != 0) {
            return -1;
        }
        return 0;
    }

    /* explicit nonce = sequence number */
    {
        uint8_t nonce[12];
        uint8_t aad[13];
        uint8_t *payload = t->wire + 5;
        uint32_t i;

        t->wire[0] = type;
        t->wire[1] = 0x03;
        t->wire[2] = 0x03;

        for (i = 0; i < 4; i++) {
            nonce[i] = t->client_iv[i];
        }
        write_seq(nonce + 4, t->seq_out);
        for (i = 0; i < 8; i++) {
            payload[i] = nonce[4 + i];
        }

        write_seq(aad, t->seq_out);
        aad[8] = type;
        aad[9] = 0x03;
        aad[10] = 0x03;
        put16(aad + 11, (uint16_t)len);

        aes128gcm_encrypt(t->client_key, nonce, aad, sizeof(aad), data, len,
                          payload + 8, payload + 8 + len);

        total = 8 + len + 16;
        put16(t->wire + 3, (uint16_t)total);
        t->seq_out++;
        if (send_all(t, t->wire, 5 + total) != 0) {
            return -1;
        }
    }
    return 0;
}

/* Returns record type, or -1 on error; payload in t->record. */
static int record_recv(Tls *t)
{
    uint8_t header[5];
    uint32_t len;
    uint32_t i;

    if (recv_all(t, header, 5) != 0) {
        return -1;
    }
    if (header[1] != 0x03) {
        return -1;
    }
    len = get16(header + 3);
    if (len > TLS_RECORD_MAX + 256) {
        return -1;
    }
    if (recv_all(t, t->record, len) != 0) {
        return -1;
    }

    if (!t->enc_in) {
        t->record_len = len;
        t->record_pos = 0;
        return header[0];
    }

    {
        uint8_t nonce[12];
        uint8_t aad[13];
        uint32_t body = len - 8 - 16;

        if (len < 24) {
            return -1;
        }
        for (i = 0; i < 4; i++) {
            nonce[i] = t->server_iv[i];
        }
        for (i = 0; i < 8; i++) {
            nonce[4 + i] = t->record[i];
        }

        write_seq(aad, t->seq_in);
        aad[8] = (uint8_t)header[0];
        aad[9] = 0x03;
        aad[10] = 0x03;
        put16(aad + 11, (uint16_t)body);

        if (aes128gcm_decrypt(t->server_key, nonce, aad, sizeof(aad),
                              t->record + 8, body, t->record,
                              t->record + 8 + body) != 0) {
            return -1;
        }
        t->seq_in++;
        t->record_len = body;
        t->record_pos = 0;
    }
    return header[0];
}

/* ------------------------------------------------------------------ *
 * handshake framing
 * ------------------------------------------------------------------ */

static void transcript_add(Tls *t, const uint8_t *msg, uint32_t len)
{
    sha256_update(&t->transcript, msg, len);
}

/* Snapshot of the running hash, without disturbing it. */
static void transcript_digest(Tls *t, uint8_t out[32])
{
    Sha256 copy = t->transcript;

    sha256_final(&copy, out);
}

/* Last TLS alert seen on this connection (0 = none), for diagnostics. */
static uint8_t s_alert_level;
static uint8_t s_alert_desc;

static void alert_err(char *err, uint32_t err_cap)
{
    static const char pre[] = "server alert code ";
    char num[4];
    uint32_t i = 0;
    uint32_t v = s_alert_desc;
    uint32_t n = 0;

    if (err_cap == 0) {
        return;
    }
    err[0] = '\0';
    while (pre[i] && i + 1 < err_cap) {
        err[i] = pre[i];
        i++;
    }
    if (v == 0) {
        if (i + 2 < err_cap) {
            err[i++] = '?';
        }
        err[i] = '\0';
        return;
    }
    do {
        num[n++] = (char)('0' + v % 10);
        v /= 10;
    } while (v != 0 && n < sizeof(num));
    while (n != 0 && i + 1 < err_cap) {
        err[i++] = num[--n];
    }
    err[i] = '\0';
}

static int hs_refill(Tls *t)
{
    int type;

    for (;;) {
        type = record_recv(t);
        if (type < 0) {
            return -1;
        }
        if (type == RT_ALERT) {
            if (t->record_len >= 2) {
                s_alert_level = t->record[0];
                s_alert_desc = t->record[1];
            }
            return -1;
        }
        if (type == RT_CCS) {
            return -2;
        }
        if (type != RT_HANDSHAKE) {
            continue;
        }
        if (t->hs_len + t->record_len > TLS_HS_MAX) {
            return -1;
        }
        memcpy(t->hs + t->hs_len, t->record, t->record_len);
        t->hs_len += t->record_len;
        return 0;
    }
}

static void hs_consume(Tls *t, uint32_t n)
{
    uint32_t i;

    for (i = n; i < t->hs_len; i++) {
        t->hs[i - n] = t->hs[i];
    }
    t->hs_len -= n;
}

/* Pull messages until one whole handshake message is buffered. */
static int hs_peek(Tls *t, uint8_t *type, uint8_t **body, uint32_t *len)
{
    for (;;) {
        if (t->hs_len >= 4) {
            uint32_t mlen = get24(t->hs + 1);

            if (mlen > TLS_HS_MAX - 4) {
                return -1;
            }
            if (t->hs_len >= 4 + mlen) {
                *type = t->hs[0];
                *body = t->hs + 4;
                *len = mlen;
                return 0;
            }
        }
        if (hs_refill(t) != 0) {
            return -1;
        }
    }
}

static int send_handshake(Tls *t, uint8_t type, const uint8_t *body,
                          uint32_t len)
{
    uint8_t *msg = t->out;
    uint32_t total = 4 + len;

    if (total > TLS_RECORD_MAX) {
        return -1;
    }
    msg[0] = type;
    put24(msg + 1, len);
    memcpy(msg + 4, body, len);
    transcript_add(t, msg, total);
    return record_send(t, RT_HANDSHAKE, msg, total);
}

/* ------------------------------------------------------------------ *
 * handshake
 * ------------------------------------------------------------------ */

static int fill_random(uint8_t out[32])
{
    uint8_t priv[32];
    uint8_t digest[32];
    int i;

    p256_generate_private(priv);
    sha256(priv, sizeof(priv), digest);
    for (i = 0; i < 32; i++) {
        out[i] = digest[i];
    }
    return 0;
}

static int send_client_hello(Tls *t, const char *host)
{
    uint8_t body[512];
    uint32_t n = 0;
    uint32_t host_len = (uint32_t)strlen(host);
    uint32_t i;

    body[n++] = 0x03;
    body[n++] = 0x03; /* TLS 1.2 */
    for (i = 0; i < 32; i++) {
        body[n++] = t->client_random[i];
    }
    body[n++] = 0; /* no session id */

    put16(body + n, 4);
    n += 2;
    put16(body + n, CIPHER_ECDHE_ECDSA_AES128_GCM);
    n += 2;
    put16(body + n, CIPHER_ECDHE_RSA_AES128_GCM);
    n += 2;

    body[n++] = 1;
    body[n++] = 0; /* null compression */

    put16(body + n, 0); /* extensions length patched later */
    {
        uint32_t ext_start = n;
        uint32_t ext_len_pos = n;
        n += 2;

        /* server_name */
        put16(body + n, 0x0000);
        n += 2;
        put16(body + n, (uint16_t)(host_len + 5));
        n += 2;
        put16(body + n, (uint16_t)(host_len + 3));
        n += 2;
        body[n++] = 0;
        put16(body + n, (uint16_t)host_len);
        n += 2;
        for (i = 0; i < host_len; i++) {
            body[n++] = (uint8_t)host[i];
        }

        /* supported_groups: only secp256r1 */
        put16(body + n, 0x000A);
        n += 2;
        put16(body + n, 4);
        n += 2;
        put16(body + n, 2);
        n += 2;
        put16(body + n, 0x0017);
        n += 2;

        /* ec_point_formats: uncompressed */
        put16(body + n, 0x000B);
        n += 2;
        put16(body + n, 2);
        n += 2;
        body[n++] = 1;
        body[n++] = 0;

        /* signature_algorithms: ecdsa_secp256r1_sha256 */
        put16(body + n, 0x000D);
        n += 2;
        put16(body + n, 6);
        n += 2;
        put16(body + n, 4);
        n += 2;
        put16(body + n, SIG_ECDSA_SHA256);
        n += 2;
        put16(body + n, SIG_RSA_SHA256);
        n += 2;

        /* renegotiation_info: empty */
        put16(body + n, 0xFF01);
        n += 2;
        put16(body + n, 1);
        n += 2;
        body[n++] = 0;

        /* NOTE: extended_master_secret is deliberately not offered; it would
           change the master secret derivation (RFC 7627). */

        put16(body + ext_len_pos, (uint16_t)(n - ext_start - 2));
    }

    return send_handshake(t, HS_CLIENT_HELLO, body, n);
}

static int handle_server_hello(Tls *t, const uint8_t *body, uint32_t len)
{
    uint32_t i = 0;
    uint32_t sid_len;
    uint16_t cipher;

    if (len < 38) {
        return -1;
    }
    i += 2; /* version */
    for (uint32_t k = 0; k < 32; k++) {
        t->server_random[k] = body[i + k];
    }
    i += 32;

    sid_len = body[i++];
    i += sid_len;
    if (i + 3 > len) {
        return -1;
    }
    cipher = get16(body + i);
    i += 2;
    if (cipher != CIPHER_ECDHE_ECDSA_AES128_GCM &&
        cipher != CIPHER_ECDHE_RSA_AES128_GCM) {
        return -1;
    }
    t->cipher = cipher;
    if (body[i] != 0) {
        return -1;
    }
    return 0;
}

static int parse_der_signature(const uint8_t *der, uint32_t len, uint8_t r[32],
                               uint8_t s[32])
{
    Der sig;
    Der part;
    uint32_t i;

    if (der_read(der, der + len, &sig) != 0 || sig.tag != 0x30) {
        return -1;
    }
    if (der_read(sig.value, sig.next, &part) != 0 || part.tag != 0x02) {
        return -1;
    }
    for (i = 0; i < 32; i++) {
        r[i] = 0;
    }
    {
        uint32_t start = 0;

        while (start + 1 < part.len && part.value[start] == 0) {
            start++;
        }
        if (part.len - start > 32) {
            return -1;
        }
        for (i = 0; i < part.len - start; i++) {
            r[32 - (part.len - start) + i] = part.value[start + i];
        }
    }
    if (der_read(part.next, sig.next, &part) != 0 || part.tag != 0x02) {
        return -1;
    }
    {
        uint32_t start = 0;

        while (start + 1 < part.len && part.value[start] == 0) {
            start++;
        }
        if (part.len - start > 32) {
            return -1;
        }
        for (i = 0; i < 32; i++) {
            s[i] = 0;
        }
        for (i = 0; i < part.len - start; i++) {
            s[32 - (part.len - start) + i] = part.value[start + i];
        }
    }
    return 0;
}

static int handle_certificate(Tls *t, const char *host, uint32_t ip,
                              uint8_t spki[65], int *key_type, int insecure,
                              char *err, uint32_t err_cap)
{
    const uint8_t *body = t->hs + 4;
    uint32_t len = get24(t->hs + 1);
    uint32_t list_len;
    Der cert;
    CertInfo info;

    (void)t;
    if (len < 6) {
        strncpy(err, "certificate too short", err_cap - 1);
        return -1;
    }
    list_len = get24(body);
    if (list_len + 3 > len) {
        strncpy(err, "bad certificate list", err_cap - 1);
        return -1;
    }
    /* certificate_list is a sequence of opaque ASN.1Cert, each with its
       own 3 byte length prefix. */
    {
        uint32_t cert_len = get24(body + 3);

        if (cert_len + 6 > len || cert_len == 0) {
            strncpy(err, "bad certificate length", err_cap - 1);
            return -1;
        }
        if (der_read(body + 6, body + 6 + cert_len, &cert) != 0) {
            strncpy(err, "bad certificate DER", err_cap - 1);
            return -1;
        }
    }
    if (x509_parse(cert.value, cert.len, &info) != 0) {
        strncpy(err, "unsupported certificate", err_cap - 1);
        return -1;
    }
    if (!cert_time_ok(&info)) {
        strncpy(err, "certificate expired or not yet valid", err_cap - 1);
        return -1;
    }
    if (!cert_dns_ok(&info, host, ip)) {
        if (!insecure) {
            strncpy(err, "certificate does not match host", err_cap - 1);
            return -2;
        }
    }
    if (info.key_type == 2) {
        uint32_t i;

        if (info.rsa_n_len > sizeof(t->cert_n) ||
            info.rsa_e_len > sizeof(t->cert_e)) {
            strncpy(err, "RSA key too large", err_cap - 1);
            return -1;
        }
        for (i = 0; i < info.rsa_n_len; i++) {
            t->cert_n[i] = info.rsa_n[i];
        }
        t->cert_n_len = info.rsa_n_len;
        for (i = 0; i < info.rsa_e_len; i++) {
            t->cert_e[i] = info.rsa_e[i];
        }
        t->cert_e_len = info.rsa_e_len;
        *key_type = 2;
        return 0;
    }
    memcpy(spki, info.point, 65);
    *key_type = 1;
    return 0;
}

static int handle_server_key_exchange(Tls *t, const uint8_t *spki,
                                      int key_type, uint8_t *pre_master,
                                      char *err, uint32_t err_cap)
{
    const uint8_t *body = t->hs + 4;
    uint32_t len = get24(t->hs + 1);
    uint32_t params_len;
    uint8_t priv[32];
    uint8_t our_pub[65];
    uint8_t hash[32];
    uint8_t r[32];
    uint8_t s[32];
    uint8_t sig_input[32 + 32 + 128];
    uint32_t sig_off;
    uint32_t i;

    if (len < 8 || body[0] != 3 || get16(body + 1) != 0x0017) {
        strncpy(err, "server key exchange is not P-256", err_cap - 1);
        return -1;
    }
    params_len = body[3];
    if (params_len != 65 || 4 + params_len + 4 > len) {
        strncpy(err, "bad server key exchange", err_cap - 1);
        return -1;
    }
    if (body[4] != 0x04) {
        strncpy(err, "uncompressed point expected", err_cap - 1);
        return -1;
    }

    /* signature covers client_random||server_random||params */
    for (i = 0; i < 32; i++) {
        sig_input[i] = t->client_random[i];
        sig_input[32 + i] = t->server_random[i];
    }
    memcpy(sig_input + 64, body, 4 + params_len);
    sha256(sig_input, 64 + 4 + params_len, hash);

    sig_off = 4 + params_len;
    {
        uint16_t sig_alg = get16(body + sig_off);
        uint32_t sig_len = get16(body + sig_off + 2);

        if (sig_off + 4 + sig_len > len) {
            strncpy(err, "truncated signature", err_cap - 1);
            return -1;
        }
        if (key_type == 2) {
            if (sig_alg != SIG_RSA_SHA256) {
                strncpy(err, "signature algorithm must be rsa-sha256",
                        err_cap - 1);
                return -1;
            }
            if (rsa_verify_sha256(t->cert_n, t->cert_n_len, t->cert_e,
                                  t->cert_e_len, body + sig_off + 4, sig_len,
                                  hash) != 0) {
                strncpy(err, "ServerKeyExchange RSA signature did not verify",
                        err_cap - 1);
                return -1;
            }
        } else {
            if (sig_alg != SIG_ECDSA_SHA256) {
                strncpy(err, "signature algorithm must be ecdsa-sha256",
                        err_cap - 1);
                return -1;
            }
            if (parse_der_signature(body + sig_off + 4, sig_len, r, s) != 0) {
                strncpy(err, "bad DER signature", err_cap - 1);
                return -1;
            }
            if (!p256_ecdsa_verify(spki + 1, hash, r, s)) {
                strncpy(err, "ServerKeyExchange signature did not verify",
                        err_cap - 1);
                return -1;
            }
        }
    }

    p256_generate_private(priv);
    if (p256_public_key(priv, our_pub) != 0) {
        strncpy(err, "key generation failed", err_cap - 1);
        return -1;
    }
    if (p256_ecdh(priv, body + 5, pre_master) != 0) {
        strncpy(err, "ECDH failed", err_cap - 1);
        return -1;
    }

    /* remember our public key (X||Y, no 0x04 prefix) for ClientKeyExchange */
    memcpy(t->our_pub, our_pub, 64);
    return 0;
}

static void derive_keys(Tls *t, const uint8_t *pre_master)
{
    uint8_t key_block[40];

    prf(pre_master, 32, "master secret", t->client_random, 32,
        t->server_random, 32, t->master, 48);
    prf(t->master, 48, "key expansion", t->server_random, 32,
        t->client_random, 32, key_block, 40);

    memcpy(t->client_key, key_block, 16);
    memcpy(t->server_key, key_block + 16, 16);
    memcpy(t->client_iv, key_block + 32, 4);
    memcpy(t->server_iv, key_block + 36, 4);
    t->seq_out = 0;
    t->seq_in = 0;
}

static int send_client_finished(Tls *t)
{
    uint8_t digest[32];
    uint8_t verify[12];
    uint8_t body[16];

    transcript_digest(t, digest);
    prf(t->master, 48, "client finished", digest, 32, 0, 0, verify, 12);

    if (record_send(t, RT_CCS, (const uint8_t *)"\x01", 1) != 0) {
        return -1;
    }
    t->enc_out = 1;
    memset(body, 0, sizeof(body));
    return send_handshake(t, HS_FINISHED, verify, 12);
}

static int read_server_finished(Tls *t, char *err, uint32_t err_cap)
{
    uint8_t digest[32];
    uint8_t expected[12];
    int type;

    /* ChangeCipherSpec is the last plaintext record. */
    for (;;) {
        type = record_recv(t);
        if (type < 0) {
            strncpy(err, "connection closed during handshake", err_cap - 1);
            return -1;
        }
        if (type == RT_CCS) {
            break;
        }
        if (type == RT_ALERT) {
            if (t->record_len >= 2) {
                s_alert_level = t->record[0];
                s_alert_desc = t->record[1];
            }
            if (s_alert_desc != 0) {
                alert_err(err, err_cap);
            } else {
                strncpy(err, "server sent an alert", err_cap - 1);
                err[err_cap - 1] = '\0';
            }
            return -1;
        }
    }
    t->enc_in = 1;
    if (record_recv(t) != RT_HANDSHAKE) {
        strncpy(err, "expected encrypted Finished", err_cap - 1);
        return -1;
    }
    if (t->record_len < 4 + 12 || t->record[0] != HS_FINISHED) {
        strncpy(err, "bad Finished message", err_cap - 1);
        return -1;
    }

    transcript_digest(t, digest);
    prf(t->master, 48, "server finished", digest, 32, 0, 0, expected, 12);
    if (memcmp(expected, t->record + 4, 12) != 0) {
        strncpy(err, "server Finished did not verify", err_cap - 1);
        return -1;
    }
    transcript_add(t, t->record, 4 + 12);
    /* the record buffer still holds Finished; do not hand it to the caller */
    t->record_pos = t->record_len;
    return 0;
}

int tls_connect(Tls **out, uint32_t ip, uint16_t port, const char *host,
                int insecure, char *err, uint32_t err_cap)
{
    Tls *t = &tls_instance;
    uint8_t spki[65];
    uint8_t pre_master[32];
    int key_type = 0;
    int state = 0;
    int conn;

    if (err_cap > 1) {
        err[0] = '\0';
    }
    s_alert_level = 0;
    s_alert_desc = 0;

    conn = tcp_connect(ip, port);
    if (conn < 0) {
        strncpy(err, "TCP connect failed", err_cap - 1);
        return -1;
    }

    /* A fresh state object per connection. */
    {
        uint8_t *p = (uint8_t *)t;
        uint32_t i;

        for (i = 0; i < sizeof(Tls); i++) {
            p[i] = 0;
        }
    }
    t->tcp = conn;
    t->enc_out = 0;
    t->enc_in = 0;
    t->hs_len = 0;
    t->record_len = 0;
    t->record_pos = 0;
    sha256_init(&t->transcript);
    fill_random(t->client_random);

    if (send_client_hello(t, host) != 0) {
        strncpy(err, "could not send ClientHello", err_cap - 1);
        tcp_close(conn);
        return -1;
    }

    for (;;) {
        uint8_t type;
        uint8_t *body;
        uint32_t len;

        if (hs_peek(t, &type, &body, &len) != 0) {
            if (s_alert_desc != 0) {
                alert_err(err, err_cap);
            } else {
                strncpy(err, "handshake stalled (timeout or closed)",
                        err_cap - 1);
                err[err_cap - 1] = '\0';
            }
            tcp_close(conn);
            return -1;
        }

        transcript_add(t, t->hs, 4 + len);

        if (type == HS_SERVER_HELLO) {
            if (handle_server_hello(t, body, len) != 0) {
                strncpy(err, "unsupported ServerHello", err_cap - 1);
                tcp_close(conn);
                return -1;
            }
        } else if (type == HS_CERTIFICATE) {
            int rc = handle_certificate(t, host, ip, spki, &key_type,
                                        insecure, err, err_cap);

            if (rc != 0) {
                tcp_close(conn);
                return rc; /* -2 means "host name mismatch" */
            }
            state = 1;
        } else if (type == HS_SERVER_KEY_EXCHANGE) {
            if (handle_server_key_exchange(t, spki, key_type, pre_master, err,
                                           err_cap) != 0) {
                tcp_close(conn);
                return -1;
            }
            state = 2;
        } else if (type == HS_SERVER_HELLO_DONE) {
            hs_consume(t, 4 + len);
            break;
        }
        /* anything else (CertificateStatus, HelloRequest) is ignored */

        hs_consume(t, 4 + len);
    }

    if (state != 2) {
        strncpy(err, "server skipped key exchange", err_cap - 1);
        tcp_close(conn);
        return -1;
    }

    {
        uint8_t cke[70];

        cke[0] = 65;
        cke[1] = 0x04;
        memcpy(cke + 2, t->our_pub, 64);
        if (send_handshake(t, HS_CLIENT_KEY_EXCHANGE, cke, 66) != 0) {
            strncpy(err, "could not send ClientKeyExchange", err_cap - 1);
            tcp_close(conn);
            return -1;
        }
    }

    derive_keys(t, pre_master);

    if (send_client_finished(t) != 0) {
        strncpy(err, "could not send Finished", err_cap - 1);
        tcp_close(conn);
        return -1;
    }
    if (read_server_finished(t, err, err_cap) != 0) {
        tcp_close(conn);
        return -1;
    }

    *out = t;
    return 0;
}

int tls_send(Tls *t, const void *data, uint32_t len)
{
    return record_send(t, RT_APPDATA, (const uint8_t *)data, len);
}

int tls_recv(Tls *t, void *buf, uint32_t max)
{
    if (t->record_pos < t->record_len) {
        uint32_t n = t->record_len - t->record_pos;

        if (n > max) {
            n = max;
        }
        memcpy(buf, t->record + t->record_pos, n);
        t->record_pos += n;
        return (int)n;
    }
    for (;;) {
        int type = record_recv(t);
        uint32_t n;

        if (type < 0) {
            return -1;
        }
        if (type == RT_ALERT) {
            return 0;
        }
        if (type != RT_APPDATA) {
            continue;
        }
        n = t->record_len;
        if (n > max) {
            n = max;
            t->record_pos = n;
        } else {
            t->record_pos = t->record_len;
        }
        memcpy(buf, t->record, n);
        return (int)n;
    }
}

void tls_close(Tls *t)
{
    if (t != 0) {
        record_send(t, RT_ALERT, (const uint8_t *)"\x01\x00", 2);
        tcp_close(t->tcp);
    }
}

#ifdef TLS_HOST_TEST
#include <stdio.h>
int tls_debug_parse_cert(const uint8_t *der, uint32_t len)
{
    CertInfo info;
    int rc = x509_parse(der, len, &info);

    fprintf(stderr, "[cert] rc=%d key_type=%d n=%u e=%u point=%p san=%u\n",
            rc, info.key_type, info.rsa_n_len, info.rsa_e_len,
            (const void *)info.point, info.san_len);
    return rc;
}
#endif
