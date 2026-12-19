/*
 * Protocol self-test for chat_proto.h.
 *
 * Verifies the frame encoder/decoder used by the Windows client against the
 * rules MiniOS src/chat.c applies when it receives a datagram, and checks the
 * UTF-8 clipping and duplicate-window helpers.
 *
 * Build & run:  cc -O2 -Wall -Wextra -o /tmp/test_proto test_proto.c && /tmp/test_proto
 */
#include <stdio.h>
#include <string.h>
#include "chat_proto.h"

static int fails = 0;

static void check(int cond, const char *what)
{
    if (!cond) {
        printf("FAIL: %s\n", what);
        fails++;
    } else {
        printf("ok  : %s\n", what);
    }
}

/* Independent re-implementation of chat.c's receive validation. */
static int chatec_accepts(const unsigned char *d, int len)
{
    uint16_t plen;
    if (len < 12 || len > 132) return 0;
    if (memcmp(d, "MCHT", 4) != 0) return 0;
    plen = (uint16_t)(((uint16_t)d[8] << 8) | d[9]);
    if (plen > 120) return 0;
    if ((int)plen > len - 12) return 0;
    return 1;
}

static void dump(const char *tag, const unsigned char *p, int n)
{
    int i;
    printf("      %-6s len=%3d  ", tag, n);
    for (i = 0; i < n && i < 40; i++) printf("%02X", p[i]);
    if (n > 40) printf("...");
    printf("\n");
}

int main(void)
{
    unsigned char pkt[MC_PKT_MAX];
    int n, type, plen;
    uint16_t seq;
    mc_seen seen;
    const char *cn;
    int i;

    printf("== 1. HELLO frame ==\n");
    n = mc_build(pkt, MC_T_HELLO, 0, NULL, 0);
    dump("HELLO", pkt, n);
    check(n == 12, "HELLO frame is exactly 12 bytes");
    check(memcmp(pkt, "MCHT", 4) == 0, "HELLO magic");
    check(pkt[4] == 1, "HELLO type == 1");
    check(pkt[5] == 0 && pkt[10] == 0 && pkt[11] == 0, "padding bytes are zero");
    check(chatec_accepts(pkt, n), "chat.c accepts HELLO");

    printf("== 2. MSG frame with Chinese text ==\n");
    cn = "\xE4\xBD\xA0\xE5\xA5\xBD";          /* 你好 = 6 bytes */
    n = mc_build(pkt, MC_T_MSG, 0x1234, (const unsigned char *)cn, 6);
    dump("MSG", pkt, n);
    check(n == 18, "MSG frame is 12 + 6 bytes");
    check(pkt[6] == 0x12 && pkt[7] == 0x34, "seq is big-endian");
    check(pkt[8] == 0x00 && pkt[9] == 0x06, "len is big-endian");
    check(memcmp(pkt + 12, cn, 6) == 0, "payload copied verbatim");
    check(chatec_accepts(pkt, n), "chat.c accepts MSG");
    check(mc_parse(pkt, n, &type, &seq, &plen) == 0, "mc_parse accepts own frame");
    check(type == MC_T_MSG && seq == 0x1234 && plen == 6, "mc_parse fields");

    printf("== 3. oversized payload is clamped ==\n");
    {
        char big[200];
        memset(big, 'A', sizeof(big));
        n = mc_build(pkt, MC_T_MSG, 7, (const unsigned char *)big, 200);
        check(n == MC_PKT_MAX, "clamped frame is 132 bytes");
        check(mc_parse(pkt, n, &type, &seq, &plen) == 0 && plen == 120,
              "clamped payload is 120 bytes");
        check(chatec_accepts(pkt, n), "chat.c accepts clamped frame");
    }

    printf("== 4. malformed frames are rejected ==\n");
    n = mc_build(pkt, MC_T_MSG, 1, (const unsigned char *)cn, 6);
    check(mc_parse(pkt, 11, &type, &seq, &plen) != 0, "reject shorter than header");
    {
        unsigned char bad[20];
        memcpy(bad, pkt, (size_t)n);
        bad[0] = 'X';
        check(mc_parse(bad, n, &type, &seq, &plen) != 0, "reject bad magic");
        memcpy(bad, pkt, (size_t)n);
        bad[9] = 121;                     /* len = 121 > 120 */
        check(mc_parse(bad, n, &type, &seq, &plen) != 0, "reject len > 120");
        memcpy(bad, pkt, (size_t)n);
        bad[9] = 20;                      /* claims 20 bytes, only 6 present */
        check(mc_parse(bad, n, &type, &seq, &plen) != 0, "reject len past end");
        check(!chatec_accepts(bad, n), "chat.c rejects the same frame");
    }

    printf("== 5. UTF-8 clipping never splits a character ==\n");
    check(mc_utf8_clip("abc", 120) == 3, "short ASCII untouched");
    /* 40 Chinese chars = 120 bytes, exactly the limit */
    {
        char s[121];
        for (i = 0; i < 40; i++) memcpy(s + i * 3, "\xE4\xBD\xA0", 3);
        s[120] = '\0';
        check(mc_utf8_clip(s, 120) == 120, "40 Chinese chars fit exactly");
    }
    /* 41 Chinese chars -> clipped to 40 chars / 120 bytes */
    {
        char s[124];
        for (i = 0; i < 41; i++) memcpy(s + i * 3, "\xE4\xBD\xA0", 3);
        s[123] = '\0';
        check(mc_utf8_clip(s, 120) == 120, "41 Chinese chars clip to 120 bytes");
        check(mc_utf8_clip(s, 121) == 120, "clip at 121 bytes still stops on boundary");
    }
    /* ASCII + Chinese mix: "abc" + 你 + "de" clipped to 5 -> "abc" */
    check(mc_utf8_clip("abc\xE4\xBD\xA0" "de", 5) == 3,
          "mixed clip drops the whole character, not half of it");

    printf("== 6. duplicate window (8 entries) ==\n");
    mc_seen_clear(&seen);
    check(mc_seen_put(&seen, 1) == 0, "first seq is new");
    check(mc_seen_put(&seen, 1) == 1, "same seq is duplicate");
    for (i = 2; i <= 8; i++) mc_seen_put(&seen, (uint16_t)i);
    check(mc_seen_put(&seen, 3) == 1, "seq still inside window is duplicate");
    mc_seen_put(&seen, 9);                 /* evicts the oldest entry */
    check(mc_seen_put(&seen, 9) == 1, "newest seq is remembered");
    check(mc_seen_put(&seen, 1) == 0, "evicted seq is accepted again (window limit)");

    printf("\n%s (%d failure%s)\n", fails ? "FAILED" : "ALL PASSED",
           fails, fails == 1 ? "" : "s");
    return fails ? 1 : 0;
}