/*
 * MiniOS Chat wire protocol (shared by the Windows, Android and any future
 * client).  Byte-for-byte identical to MiniOS src/chat.c:
 *
 *   UDP 51515
 *   [0..3] "MCHT"  [4] type  [5] pad  [6..7] seq(BE16)
 *   [8..9] len(BE16) [10..11] pad  [12..] data (UTF-8, <=120 bytes)
 *   type: 1 HELLO, 2 MSG, 3 ACK
 *
 * Header-only, C99, no OS dependencies: the same code is compiled into the
 * Windows client and into the Linux protocol self-test.
 */
#ifndef MINIOS_CHAT_PROTO_H
#define MINIOS_CHAT_PROTO_H

#include <stdint.h>
#include <string.h>

#define MC_PORT      51515
#define MC_HDR       12
#define MC_MAX_DATA  120
#define MC_PKT_MAX   (MC_HDR + MC_MAX_DATA)

#define MC_T_HELLO   1
#define MC_T_MSG     2
#define MC_T_ACK     3

static uint16_t mc_be16(const unsigned char *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static void mc_put16(unsigned char *p, uint16_t v)
{
    p[0] = (unsigned char)(v >> 8);
    p[1] = (unsigned char)(v & 0xff);
}

/* Build one frame into out[>=MC_PKT_MAX]; returns the total frame length. */
static int mc_build(unsigned char *out, int type, uint16_t seq,
                    const unsigned char *data, int len)
{
    if (len < 0) len = 0;
    if (len > MC_MAX_DATA) len = MC_MAX_DATA;
    memset(out, 0, (size_t)MC_PKT_MAX);
    memcpy(out, "MCHT", 4);
    out[4] = (unsigned char)type;
    out[5] = 0;
    mc_put16(out + 6, seq);
    mc_put16(out + 8, (uint16_t)len);
    mc_put16(out + 10, 0);
    if (len > 0 && data) memcpy(out + MC_HDR, data, (size_t)len);
    return MC_HDR + len;
}

/*
 * Validate a received frame exactly the way MiniOS chat.c does:
 *   len >= CHAT_HDR, len <= CHAT_PKT_MAX (checked by the caller against the
 *   datagram size), magic matches, plen <= CHAT_MAX_DATA and plen <= len-HDR.
 * Returns 0 on success and fills type / seq / plen.
 */
static int mc_parse(const unsigned char *buf, int n,
                    int *type, uint16_t *seq, int *plen)
{
    int p;
    if (n < MC_HDR) return -1;
    if (memcmp(buf, "MCHT", 4) != 0) return -1;
    p = (int)mc_be16(buf + 8);
    if (p > MC_MAX_DATA) return -1;
    if (p > n - MC_HDR) return -1;
    if (type) *type = buf[4];
    if (seq) *seq = mc_be16(buf + 6);
    if (plen) *plen = p;
    return 0;
}

/*
 * Longest prefix of s that is at most maxbytes and does not split a UTF-8
 * character.  A trailing incomplete sequence is dropped.
 */
static int mc_utf8_clip(const char *s, int maxbytes)
{
    int n = (int)strlen(s);
    int i = 0;
    if (n <= maxbytes) return n;
    while (i < n) {
        unsigned char c = (unsigned char)s[i];
        int need;
        if ((c & 0x80) == 0)            need = 1;
        else if ((c & 0xE0) == 0xC0)    need = 2;
        else if ((c & 0xF0) == 0xE0)    need = 3;
        else if ((c & 0xF8) == 0xF0)    need = 4;
        else                            need = 1; /* invalid lead byte */
        if (i + need > maxbytes) break;
        i += need;
    }
    return i;
}

/* Duplicate filter, same 8-entry window as chat.c. */
typedef struct {
    uint16_t v[8];
    int n;
} mc_seen;

static void mc_seen_clear(mc_seen *s) { s->n = 0; }

/* Returns 1 if seq was already seen (duplicate), 0 otherwise (and records it). */
static int mc_seen_put(mc_seen *s, uint16_t seq)
{
    int i;
    for (i = 0; i < s->n; i++) {
        if (s->v[i] == seq) return 1;
    }
    if (s->n < 8) {
        s->v[s->n++] = seq;
    } else {
        for (i = 1; i < 8; i++) s->v[i - 1] = s->v[i];
        s->v[7] = seq;
    }
    return 0;
}

#endif /* MINIOS_CHAT_PROTO_H */