#include "ime.h"
#include "fat12.h"
#include "vga.h"
#include "keyboard.h"
#include "string.h"
#include "serial.h"
#include "lang.h"

/*
 * Data files live in extended memory (A20 on, flat segments) because the
 * kernel's .bss ends just under the VGA hole:
 *
 *   0x900000  PINYIN.DAT  ~83 KiB: syllable table + hanzi + word list
 *   0x980000  HZK16       300 KiB of 16x16 glyphs
 *   0x9D0000  U2G.BIN     sorted (codepoint, glyph index) pairs
 *
 * The area is kept above 0x900000 because UEFI firmware places ACPI NVS
 * tables around 0x800000; with the 32-bit kernel owning all of low memory
 * after ExitBootServices, 0x900000 is safe on both BIOS and UEFI boots.
 *
 * PINYIN.DAT layout (tools/gen_pinyin_data.py):
 *   "PYN2" | u16 nsyll, nchar, nword
 *   syllable[nsyll]: char py[8] NUL padded, u16 start, u16 count   (12 B)
 *   char[nchar]:     3-byte UTF-8, grouped by syllable
 *   word[nword]:     char py[14] NUL padded, 6-byte UTF-8           (20 B)
 *
 * Everything printed here goes through the UTF-8 path in vga.c, so the
 * dictionary stores UTF-8 and not GB2312.
 */
#define IME_PINYIN_ADDR 0x900000u
#define IME_HZK_ADDR    0x980000u
#define IME_U2G_ADDR    0x9D0000u

#define PY_READ_CAP     (160u * 1024u)
#define SYLL_REC        12
#define WORD_REC        20
#define PY_MAXCODE      16
#define CAND_MAX        8
#define POOL_MAX        120
#define CAND_BYTES      10     /* up to three hanzi (9 bytes) + NUL */

static int active;
static int ready;              /* glyph tables usable: Chinese can render */
static int py_ok;              /* pinyin dictionary loaded */
static uint32_t u2g_count;
static uint32_t hzk_size;

static char code[PY_MAXCODE + 1];
static int code_len;
static char pool[POOL_MAX][CAND_BYTES];
static int pool_count;
static int page;
static int passthrough = -1;

static const uint8_t *py_syll;
static const uint8_t *py_chars;
static const uint8_t *py_words;
static uint16_t py_nsyll;
static uint16_t py_nchar;
static uint16_t py_nword;

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static void code_clear(void)
{
    code_len = 0;
    code[0] = '\0';
    pool_count = 0;
    page = 0;
}

static void dbg_num(const char *tag, uint32_t v)
{
    char buf[16];
    int i = 0;

    serial_write(tag);
    serial_write("=");
    if (v == 0) {
        serial_putc('0');
    } else {
        while (v > 0 && i < 15) {
            buf[i++] = (char)('0' + (v % 10));
            v /= 10;
        }
        while (i > 0) {
            serial_putc(buf[--i]);
        }
    }
    serial_putc('\n');
}

void ime_init(void)
{
    uint32_t n = 0;
    int saved_drive;

    ready = 0;
    py_ok = 0;
    active = 0;
    code_clear();
    passthrough = -1;

    saved_drive = fat_current_drive();
    if (saved_drive != 0) {
        fat_select(0);
    }

    { int rc = fat_read_file(0, "U2G.BIN", (char *)IME_U2G_ADDR, 65536, &n);
      dbg_num("u2g rc", (uint32_t)(rc < 0 ? -rc : rc));
      dbg_num("u2g n", n); }
    if (n < 8) {
        goto done;
    }
    u2g_count = n / 4;

    { int rc = fat_read_file(0, "HZK16", (char *)IME_HZK_ADDR, 300000, &n);
      dbg_num("hzk rc", (uint32_t)(rc < 0 ? -rc : rc));
      dbg_num("hzk n", n); }
    if (n < 32) {
        goto done;
    }
    hzk_size = n;
    ready = 1;

    { int rc = fat_read_file(0, "PINYIN.DAT", (char *)IME_PINYIN_ADDR,
                             PY_READ_CAP, &n);
      dbg_num("py rc", (uint32_t)(rc < 0 ? -rc : rc));
      dbg_num("py n", n); }
    if (n < 10 || memcmp((const void *)IME_PINYIN_ADDR, "PYN2", 4) != 0) {
        goto done;
    }
    {
        const uint8_t *base = (const uint8_t *)IME_PINYIN_ADDR;

        py_nsyll = rd16(base + 4);
        py_nchar = rd16(base + 6);
        py_nword = rd16(base + 8);
        if (py_nsyll == 0 || py_nchar == 0) {
            goto done;
        }
        py_syll = base + 10;
        py_chars = py_syll + (uint32_t)py_nsyll * SYLL_REC;
        py_words = py_chars + (uint32_t)py_nchar * 3u;
        if ((uint32_t)(py_words - base) + (uint32_t)py_nword * WORD_REC > n) {
            goto done;
        }
        py_ok = 1;
    }

done:
    if (py_ok) {
        dbg_num("py syll", py_nsyll);
        dbg_num("py char", py_nchar);
        dbg_num("py word", py_nword);
    }
    if (!ready) {
        serial_write("ime: glyphs MISSING\n");
    } else if (!py_ok) {
        serial_write("ime: PINYIN.DAT missing, display only\n");
    } else {
        serial_write("ime: READY (pinyin)\n");
    }
    if (saved_drive != 0) {
        fat_select(saved_drive);
    }
}

int ime_ready(void)
{
    return ready && py_ok;
}

int ime_active(void)
{
    return active;
}

int ime_toggle(void)
{
    if (!ready || !py_ok) {
        ime_init();
    }
    if (!ready || !py_ok) {
        return 0;
    }
    active = !active;
    code_clear();
    passthrough = -1;
    return active;
}

int ime_composing(void)
{
    return code_len > 0;
}

int ime_take_passthrough(void)
{
    int c = passthrough;

    passthrough = -1;
    return c;
}

int ime_hzk_glyph(uint32_t codepoint, uint8_t left[16], uint8_t right[16])
{
    int lo;
    int hi;

    if (!ready) {
        return -1;
    }

    lo = 0;
    hi = (int)u2g_count - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        const uint8_t *r = (const uint8_t *)(IME_U2G_ADDR +
                                             (uint32_t)mid * 4u);
        uint32_t cp = (uint32_t)r[0] | ((uint32_t)r[1] << 8);

        if (cp == codepoint) {
            uint32_t idx = (uint32_t)r[2] | ((uint32_t)r[3] << 8);
            const uint8_t *g = (const uint8_t *)(IME_HZK_ADDR + idx * 32u);

            if (idx * 32u + 32u > hzk_size) {
                return -1;
            }
            memcpy(left, g, 16);
            memcpy(right, g + 16, 16);
            return 0;
        }
        if (cp < codepoint) {
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }
    return -1;
}

/* Add one dictionary entry (3 bytes for a hanzi, 6 for a word). */
static void pool_add(const uint8_t *src, int bytes)
{
    int i;

    if (pool_count >= POOL_MAX || bytes + 1 > CAND_BYTES) {
        return;
    }
    for (i = 0; i < bytes; i++) {
        pool[pool_count][i] = (char)src[i];
    }
    pool[pool_count][bytes] = '\0';
    pool_count++;
}

/*
 * Rebuild the candidate list for the current prefix.
 *
 * Words come first and only on an exact pinyin match ("nihao" -> 你好);
 * a partial prefix would drag in hundreds of unrelated words.  Then every
 * syllable that starts with the typed letters contributes its characters,
 * already frequency ordered by the generator, so "ni" leads with 你.
 */
/* "nihao" is two syllables, not one, and no word entry covers every pair
   people type.  Split the buffer into two syllables and combine the leading
   characters of each, so any two-syllable input yields candidates. */
static int py_split_two(void)
{
    uint32_t s, t;
    const uint8_t *arec = 0;
    const uint8_t *brec = 0;

    if (!py_ok || code_len < 2) {
        return 0;
    }

    for (s = 0; s < py_nsyll && arec == 0; s++) {
        const uint8_t *a = py_syll + (uint32_t)s * SYLL_REC;
        int alen = (int)strlen((const char *)a);

        if (alen < 1 || alen >= code_len) {
            continue;
        }
        if (strncmp((const char *)a, code, (size_t)alen) != 0) {
            continue;
        }
        for (t = 0; t < py_nsyll; t++) {
            const uint8_t *b = py_syll + (uint32_t)t * SYLL_REC;

            if (strcmp((const char *)b, code + alen) == 0) {
                arec = a;
                brec = b;
                break;
            }
        }
    }
    if (arec == 0) {
        return 0;
    }

    {
        uint16_t sa = rd16(arec + 8);
        uint16_t na = rd16(arec + 10);
        uint16_t sb = rd16(brec + 8);
        uint16_t nb = rd16(brec + 10);
        uint16_t i, j;
        uint8_t buf[7];

        if (na > 3) {
            na = 3;
        }
        if (nb > 3) {
            nb = 3;
        }
        for (i = 0; i < na; i++) {
            for (j = 0; j < nb && pool_count < POOL_MAX; j++) {
                const uint8_t *ca = py_chars + (uint32_t)(sa + i) * 3u;
                const uint8_t *cb = py_chars + (uint32_t)(sb + j) * 3u;

                buf[0] = ca[0];
                buf[1] = ca[1];
                buf[2] = ca[2];
                buf[3] = cb[0];
                buf[4] = cb[1];
                buf[5] = cb[2];
                buf[6] = 0;
                pool_add(buf, 6);
            }
        }
    }
    return 1;
}


/* Three syllables: "woaini" -> 我 爱 你.  Only the first character of each
   syllable is combined, so at most 27 candidates appear and the common word
   almost always lands on slot 1. */
static int py_split_three(void)
{
    uint32_t s, t, u;
    const uint8_t *recs[3];
    int nparts = 0;
    int off = 0;
    uint32_t *unused = 0;

    (void)unused;
    if (!py_ok || code_len < 3) {
        return 0;
    }

    memset(recs, 0, sizeof(recs));
    while (nparts < 3 && off < code_len) {
        const uint8_t *hit = 0;
        uint32_t i;

        for (i = 0; i < py_nsyll; i++) {
            const uint8_t *cand = py_syll + i * SYLL_REC;
            int len = (int)strlen((const char *)cand);

            if (len < 1 || off + len > code_len) {
                continue;
            }
            if (strncmp((const char *)cand, code + off, (size_t)len) != 0) {
                continue;
            }
            /* prefer the longest syllable so "xian" is not read as "xi"+"an" */
            if (hit != 0 && (int)strlen((const char *)hit) >= len) {
                continue;
            }
            hit = cand;
        }
        if (hit == 0) {
            return 0;
        }
        recs[nparts] = hit;
        off += (int)strlen((const char *)hit);
        nparts++;
    }
    if (nparts != 3 || off != code_len) {
        return 0;
    }

    (void)s; (void)t; (void)u;
    {
        uint16_t idx0 = rd16(recs[0] + 8), n0 = rd16(recs[0] + 10);
        uint16_t idx1 = rd16(recs[1] + 8), n1 = rd16(recs[1] + 10);
        uint16_t idx2 = rd16(recs[2] + 8), n2 = rd16(recs[2] + 10);
        uint16_t i, j, k;
        uint8_t buf[CAND_BYTES];

        if (n0 > 2) n0 = 2;
        if (n1 > 2) n1 = 2;
        if (n2 > 2) n2 = 2;
        for (i = 0; i < n0; i++) {
            for (j = 0; j < n1; j++) {
                for (k = 0; k < n2 && pool_count < POOL_MAX; k++) {
                    const uint8_t *a = py_chars + (uint32_t)(idx0 + i) * 3u;
                    const uint8_t *b = py_chars + (uint32_t)(idx1 + j) * 3u;
                    const uint8_t *c = py_chars + (uint32_t)(idx2 + k) * 3u;

                    buf[0] = a[0]; buf[1] = a[1]; buf[2] = a[2];
                    buf[3] = b[0]; buf[4] = b[1]; buf[5] = b[2];
                    buf[6] = c[0]; buf[7] = c[1]; buf[8] = c[2];
                    buf[9] = 0;
                    pool_add(buf, 9);
                }
            }
        }
    }
    return 1;
}

static void py_collect(void)
{
    pool_count = 0;
    page = 0;
    if (!py_ok || code_len == 0) {
        return;
    }

    if (py_nword > 0) {
        int lo = 0;
        int hi = (int)py_nword - 1;

        while (lo <= hi) {
            int mid = (lo + hi) / 2;
            const uint8_t *rec = py_words + (uint32_t)mid * WORD_REC;
            int cmp = strcmp((const char *)rec, code);

            if (cmp == 0) {
                pool_add(rec + 14, 6);
                break;
            }
            if (cmp < 0) {
                lo = mid + 1;
            } else {
                hi = mid - 1;
            }
        }
    }

    {
        uint32_t s;

        for (s = 0; s < py_nsyll && pool_count < POOL_MAX; s++) {
            const uint8_t *rec = py_syll + s * SYLL_REC;

            if (strncmp((const char *)rec, code, (size_t)code_len) != 0) {
                continue;
            }
            {
                uint16_t start = rd16(rec + 8);
                uint16_t n = rd16(rec + 10);
                uint16_t i;

                for (i = 0; i < n && pool_count < POOL_MAX; i++) {
                    pool_add(py_chars + (uint32_t)(start + i) * 3u, 3);
                }
            }
        }
    }

    if (pool_count == 0) {
        py_split_two();
    }
    if (pool_count == 0) {
        py_split_three();
    }
}

static int ime_commit_index(int idx, char *out, int outmax)
{
    int slot = page * CAND_MAX + idx;
    int len = 0;

    if (idx < 0 || slot < 0 || slot >= pool_count) {
        return 0;
    }
    if (out == 0 || outmax < 2) {
        code_clear();
        return 0;
    }
    while (len < CAND_BYTES - 1 && pool[slot][len] != '\0' &&
           len < outmax - 1) {
        out[len] = pool[slot][len];
        len++;
    }
    out[len] = '\0';

    code_clear();
    return len;
}

static int page_count(void)
{
    if (pool_count <= 0) {
        return 0;
    }
    return (pool_count + CAND_MAX - 1) / CAND_MAX;
}

int ime_feed(int c, char *out, int outmax)
{
    passthrough = -1;

    if (out != 0 && outmax > 0) {
        out[0] = '\0';
    }
    if (!active) {
        return 0;
    }

    if (c >= 'a' && c <= 'z') {
        if (code_len < PY_MAXCODE) {
            code[code_len++] = (char)c;
            code[code_len] = '\0';
            py_collect();
        }
        return 1;
    }

    if (c == '\b') {
        if (code_len > 0) {
            code_len--;
            code[code_len] = '\0';
            py_collect();
            return 1;
        }
        return 0;
    }

    if (c == ' ' || c == '\n') {
        if (code_len > 0 && pool_count > 0) {
            return ime_commit_index(0, out, outmax);
        }
        return 0;
    }

    if (c >= '1' && c <= '9') {
        int idx = c - '1';

        if (code_len > 0 && idx < CAND_MAX && page * CAND_MAX + idx < pool_count) {
            return ime_commit_index(idx, out, outmax);
        }
        if (code_len == 0) {
            return 0;
        }
        return 1;
    }

    if (c == '=' || c == ']') {
        if (code_len > 0 && page + 1 < page_count()) {
            page++;
            return 1;
        }
        return code_len > 0 ? 1 : 0;
    }
    if (c == '-' || c == '[') {
        if (code_len > 0 && page > 0) {
            page--;
            return 1;
        }
        return code_len > 0 ? 1 : 0;
    }

    if (c == KEY_ESC) {
        if (code_len > 0) {
            code_clear();
            return 1;
        }
        return 0;
    }

    /* Any other key while composing: commit the top candidate, then let the
     * caller handle the key itself (punctuation, arrows, ...). */
    if (code_len > 0 && pool_count > 0) {
        ime_commit_index(0, out, outmax);

        if (c >= 32 && c < 127) {
            passthrough = c;
        }
        return 1;
    }

    return 0;
}

void ime_clear_bar(int row)
{
    vga_fill_rect(row, 0, 1, VGA_WIDTH, ' ', 0x07);
}

void ime_render_bar(int row)
{
    char buf[160];
    int p = 0;
    int i;
    int shown;

    if (!active) {
        ime_clear_bar(row);
        return;
    }

    vga_fill_rect(row, 0, 1, VGA_WIDTH, ' ', 0x07);

    if (code_len == 0) {
        vga_draw_string(row, 0, tr("Pinyin: on, Ctrl+Space to turn off",
                                   "拼音: 开  Ctrl+Space 关闭"), 0x0E);
        return;
    }

    {
        const char *prefix = tr("Pinyin: ", "拼音: ");

        while (*prefix != '\0' && p < (int)sizeof(buf) - 1) {
            buf[p++] = *prefix++;
        }
    }
    for (i = 0; i < code_len && p < (int)sizeof(buf) - 1; i++) {
        buf[p++] = code[i];
    }
    if (p < (int)sizeof(buf) - 1) {
        buf[p++] = ' ';
    }

    shown = 0;
    for (i = 0; i < CAND_MAX; i++) {
        int slot = page * CAND_MAX + i;
        int k = 0;

        if (slot >= pool_count) {
            break;
        }
        if (p + 10 > (int)sizeof(buf) - 1) {
            break;
        }
        buf[p++] = (char)('1' + i);
        buf[p++] = '.';
        while (k < CAND_BYTES - 1 && pool[slot][k] != '\0' &&
               p < (int)sizeof(buf) - 2) {
            buf[p++] = pool[slot][k];
            k++;
        }
        buf[p++] = ' ';
        shown++;
    }

    if (shown == 0) {
        const char *none = tr("no match", "无候选");

        while (*none != '\0' && p < (int)sizeof(buf) - 1) {
            buf[p++] = *none++;
        }
    } else if (p + 8 < (int)sizeof(buf) - 1) {
        int pages = page_count();

        if (pages > 1) {
            buf[p++] = ' ';
            buf[p++] = '[';
            buf[p++] = (char)('1' + page);
            buf[p++] = '/';
            buf[p++] = (char)('0' + (pages > 9 ? 9 : pages));
            buf[p++] = ']';
        }
    }
    buf[p] = '\0';

    vga_draw_string(row, 0, buf, 0x0E);
}