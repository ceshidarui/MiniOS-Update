/* conv.c -- MiniOS external app: file converter.
 *
 * Runs entirely in the application (flat ring-0 binary).  The kernel only
 * provides file read/write; every codec lives here, nothing is added to it.
 *
 *   app CONV.BIN IMG <in> <out.bmp>    image  -> 24-bit top-down BMP
 *   app CONV.BIN AUD <in> <out.tone>   audio  -> .TONE score for SOUND.BIN
 *   app CONV.BIN INFO <in>             identify a file
 *
 * Image input : PNG (8-bit, non-interlaced, gray/RGB/palette/alpha),
 *               BMP (24/32-bit), PPM P6/P3, PGM P5, TGA (2/3/10/11).
 * Audio input : RIFF/WAVE PCM 8 or 16 bit, mono or stereo.
 *
 * Limits that are real, not cosmetic: 16-bit and 1/2/4-bit PNG, JPEG, GIF,
 * MP3/AAC/OGG are NOT decoded -- there is no decoder for them here.
 */

typedef unsigned char  u8;
typedef unsigned short u16;
typedef unsigned int   u32;
typedef signed int     s32;

/* ---------------------------------------------------------------- */
/* syscalls (src/app.h)                                              */
/* ---------------------------------------------------------------- */
#define SYS_WRITE    0x01
#define SYS_EXIT     0x02
#define SYS_READ_AT  0x03
#define SYS_SIZE     0x04
#define SYS_WR_OPEN  0x05
#define SYS_WR_WRITE 0x06
#define SYS_WR_CLOSE 0x07
#define SYS_ARGC     0x0F
#define SYS_ARGV     0x10

static u32 sys3(u32 fn, u32 a, u32 b, u32 c)
{
    u32 r;
    __asm__ volatile("int $0x80" : "=a"(r)
                     : "a"(fn), "b"(a), "c"(b), "d"(c) : "memory");
    return r;
}

static u32 sys4(u32 fn, u32 a, u32 b, u32 c, u32 d)
{
    u32 r;
    __asm__ volatile("int $0x80" : "=a"(r)
                     : "a"(fn), "b"(a), "c"(b), "d"(c), "S"(d) : "memory");
    return r;
}

static void sys_exit(u32 code)
{
    sys3(SYS_EXIT, code, 0, 0);
    for (;;) {
    }
}

/* ---------------------------------------------------------------- */
/* tiny libc                                                         */
/* ---------------------------------------------------------------- */
void *memset(void *d, int c, u32 n)
{
    u8 *p = (u8 *)d;
    while (n--) {
        *p++ = (u8)c;
    }
    return d;
}

void *memcpy(void *d, const void *s, u32 n)
{
    u8 *a = (u8 *)d;
    const u8 *b = (const u8 *)s;
    while (n--) {
        *a++ = *b++;
    }
    return d;
}

static u32 slen(const char *s)
{
    u32 n = 0;
    while (s[n] != '\0') {
        n++;
    }
    return n;
}

static void print(const char *s)
{
    sys3(SYS_WRITE, (u32)s, slen(s), 0);
}

static void print_uint(u32 v)
{
    char t[12];
    int i = 0;

    if (v == 0) {
        print("0");
        return;
    }
    while (v > 0 && i < 11) {
        t[i++] = (char)('0' + (int)(v % 10u));
        v /= 10u;
    }
    while (i > 0) {
        char c[2];
        c[0] = t[--i];
        c[1] = '\0';
        print(c);
    }
}

static void print_hex2(u32 v)
{
    const char *h = "0123456789ABCDEF";
    char c[2];
    c[0] = h[(v >> 4) & 15];
    c[1] = '\0';
    print(c);
    c[0] = h[v & 15];
    print(c);
}

static u32 rd32(const u8 *p)
{
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

static u32 rd32be(const u8 *p)
{
    return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | (u32)p[3];
}

static int chunk_is(const u8 *p, const char *t)
{
    return p[0] == (u8)t[0] && p[1] == (u8)t[1] &&
           p[2] == (u8)t[2] && p[3] == (u8)t[3];
}

static u16 rd16(const u8 *p)
{
    return (u16)((u32)p[0] | ((u32)p[1] << 8));
}

static int str_eq_ci(const char *a, const char *b)
{
    u32 i = 0;

    for (;;) {
        int ca = a[i], cb = b[i];

        if (ca >= 'A' && ca <= 'Z') {
            ca += 32;
        }
        if (cb >= 'A' && cb <= 'Z') {
            cb += 32;
        }
        if (ca != cb) {
            return 0;
        }
        if (ca == 0) {
            return 1;
        }
        i++;
    }
}

static int has_ext(const char *name, const char *ext)
{
    u32 n = slen(name);
    u32 e = slen(ext);

    if (n < e) {
        return 0;
    }
    return str_eq_ci(name + n - e, ext);
}

/* ---------------------------------------------------------------- */
/* output file (streaming writer syscalls)                           */
/* ---------------------------------------------------------------- */
static const char *g_out_name;
static u32 g_out_bytes = 0;
static int g_out_ok = 0;

static int out_open(const char *name)
{
    g_out_name = name;
    g_out_bytes = 0;
    g_out_ok = 1;
    if (sys3(SYS_WR_OPEN, (u32)name, 0, 0) != 0) {
        g_out_ok = 0;
        return -1;
    }
    return 0;
}

static int out_write(const void *buf, u32 len)
{
    if (!g_out_ok || len == 0) {
        return g_out_ok ? 0 : -1;
    }
    if (sys3(SYS_WR_WRITE, (u32)buf, len, 0) != 0) {
        g_out_ok = 0;
        return -1;
    }
    g_out_bytes += len;
    return 0;
}

static int out_close(int commit)
{
    if (!g_out_ok) {
        return -1;
    }
    g_out_ok = 0;
    return sys3(SYS_WR_CLOSE, commit ? 1u : 0u, 0, 0) == 0 ? 0 : -1;
}

/* ---------------------------------------------------------------- */
/* input file                                                        */
/* ---------------------------------------------------------------- */
typedef struct {
    const char *name;
    u32 size;
} InFile;

static int in_stat(InFile *f, const char *name)
{
    int sz = (int)sys3(SYS_SIZE, (u32)name, 0, 0);

    if (sz < 0) {
        return -1;
    }
    f->name = name;
    f->size = (u32)sz;
    return 0;
}

static int in_read(InFile *f, u32 off, void *buf, u32 len)
{
    int got;

    if (off >= f->size) {
        return 0;
    }
    if (off + len > f->size) {
        len = f->size - off;
    }
    got = (int)sys4(SYS_READ_AT, (u32)f->name, off, (u32)buf, len);
    if (got < 0) {
        return -1;
    }
    return got;
}

/* ---------------------------------------------------------------- */
/* BMP output -- 24 bit, top-down (negative height)                  */
/* ---------------------------------------------------------------- */
static u8 *g_row;      /* caller supplied row buffer (BGR + padding) */
static int g_row_cap = 0;
static int g_bmp_w;
static u32 g_bmp_rowbytes;

static void bmp_write_header(int w, int h, int top_down)
{
    u8 hdr[54];
    u32 img;

    g_bmp_w = w;
    g_bmp_rowbytes = ((u32)w * 3u + 3u) & ~3u;
    img = g_bmp_rowbytes * (u32)h;

    memset(hdr, 0, sizeof(hdr));
    hdr[0] = 'B';
    hdr[1] = 'M';
    {
        u32 file_size = 54u + img;
        hdr[2] = (u8)(file_size);
        hdr[3] = (u8)(file_size >> 8);
        hdr[4] = (u8)(file_size >> 16);
        hdr[5] = (u8)(file_size >> 24);
    }
    hdr[10] = 54;
    hdr[14] = 40;
    hdr[18] = (u8)w;
    hdr[19] = (u8)((u32)w >> 8);
    hdr[20] = (u8)((u32)w >> 16);
    hdr[21] = (u8)((u32)w >> 24);
    {
        s32 nh = top_down ? -h : h;
        u32 uv = (u32)nh;
        hdr[22] = (u8)uv;
        hdr[23] = (u8)(uv >> 8);
        hdr[24] = (u8)(uv >> 16);
        hdr[25] = (u8)(uv >> 24);
    }
    hdr[26] = 1;       /* planes */
    hdr[28] = 24;      /* bpp */
    hdr[34] = (u8)img;
    hdr[35] = (u8)(img >> 8);
    hdr[36] = (u8)(img >> 16);
    hdr[37] = (u8)(img >> 24);
    out_write(hdr, 54);
}

/* emit one row from packed RGB triples */
static void bmp_emit_rgb(const u8 *rgb, int w)
{
    int i;

    for (i = 0; i < w; i++) {
        g_row[i * 3 + 0] = rgb[i * 3 + 2];
        g_row[i * 3 + 1] = rgb[i * 3 + 1];
        g_row[i * 3 + 2] = rgb[i * 3 + 0];
    }
    out_write(g_row, g_bmp_rowbytes);
}

/* ---------------------------------------------------------------- */
/* PPM / PGM                                                         */
/* ---------------------------------------------------------------- */
static const u8 *g_ppm_hdr_end;
static u32 g_ppm_off;

/* parse an ASCII decimal at *pp, skipping whitespace and # comments */
static int ppm_number(InFile *f, u32 *off, const u8 *buf, u32 buf_len,
                      u32 *buf_base, u32 *value)
{
    u32 v = 0;
    int digits = 0;

    for (;;) {
        if (*off >= f->size) {
            return -1;
        }
        if (*off < *buf_base || *off - *buf_base >= buf_len) {
            *buf_base = *off;
            if (in_read(f, *off, (void *)buf, buf_len) <= 0) {
                return -1;
            }
        }
        {
            u8 c = buf[*off - *buf_base];

            if (c == '#') {
                while (*off < f->size) {
                    if (*off - *buf_base >= buf_len) {
                        *buf_base = *off;
                        if (in_read(f, *off, (void *)buf, buf_len) <= 0) {
                            return -1;
                        }
                    }
                    c = buf[*off - *buf_base];
                    (*off)++;
                    if (c == '\n') {
                        break;
                    }
                }
                continue;
            }
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                if (digits) {
                    *value = v;
                    return 0;
                }
                (*off)++;
                continue;
            }
            if (c < '0' || c > '9') {
                if (digits) {
                    *value = v;
                    return 0;
                }
                return -1;
            }
            v = v * 10u + (u32)(c - '0');
            digits = 1;
            (*off)++;
        }
    }
}

static int convert_ppm(InFile *f, int ascii, int gray, int w_cap)
{
    u8 hdr[2048];
    u32 n = 0;
    u32 off = 2;
    u32 base = 0;
    u32 w, h, maxv;
    u32 bpl;
    int y;

    if (in_read(f, 0, hdr, sizeof(hdr)) <= 0) {
        return -2;
    }
    n = (f->size < sizeof(hdr)) ? f->size : (u32)sizeof(hdr);

    if (ppm_number(f, &off, hdr, n, &base, &w) != 0 ||
        ppm_number(f, &off, hdr, n, &base, &h) != 0 ||
        ppm_number(f, &off, hdr, n, &base, &maxv) != 0) {
        return -2;
    }
    if (!ascii) {
        off++;  /* single whitespace after maxval */
    }
    if (w == 0 || h == 0 || w > (u32)w_cap || h > 8192u) {
        print("conv: PPM size not supported\n");
        return -2;
    }
    if (maxv != 255u) {
        print("conv: only maxval 255 supported\n");
        return -2;
    }

    bmp_write_header((int)w, (int)h, 1);
    bpl = gray ? w : w * 3u;

    for (y = 0; y < (int)h; y++) {
        u32 i;
        u32 got;
        static u8 line[4096 * 3];

        if (bpl > sizeof(line)) {
            return -2;
        }
        if (ascii) {
            for (i = 0; i < bpl; i++) {
                u32 v;

                if (ppm_number(f, &off, hdr, n, &base, &v) != 0) {
                    return -3;
                }
                line[i] = (u8)(v > 255u ? 255u : v);
            }
        } else {
            got = (u32)in_read(f, off, line, bpl);
            if (got != bpl) {
                return -3;
            }
            off += bpl;
        }
        if (gray) {
            for (i = 0; i < w; i++) {
                g_row[i * 3 + 0] = line[i];
                g_row[i * 3 + 1] = line[i];
                g_row[i * 3 + 2] = line[i];
            }
            out_write(g_row, g_bmp_rowbytes);
        } else {
            bmp_emit_rgb(line, (int)w);
        }
    }
    return 0;
}

/* ---------------------------------------------------------------- */
/* BMP input                                                         */
/* ---------------------------------------------------------------- */
static int convert_bmp(InFile *f, int w_cap)
{
    u8 hdr[54];
    u32 off, w, h_raw;
    int h, top_down;
    u16 bpp;
    u32 comp;
    u32 stride;
    u32 y;
    static u8 line[16384];

    if (in_read(f, 0, hdr, 54) != 54) {
        return -2;
    }
    off = rd32(hdr + 10);
    w = rd32(hdr + 18);
    h_raw = rd32(hdr + 22);
    bpp = rd16(hdr + 28);
    comp = rd32(hdr + 30);
    if (comp != 0 || (bpp != 24 && bpp != 32) || w == 0 || w > (u32)w_cap) {
        print("conv: BMP must be uncompressed 24 or 32 bpp\n");
        return -2;
    }
    top_down = (h_raw & 0x80000000u) != 0;
    h = (int)(top_down ? (0u - h_raw) : h_raw);
    if (h <= 0 || h > 8192) {
        return -2;
    }
    stride = (w * (u32)(bpp / 8u) + 3u) & ~3u;
    if (stride > sizeof(line)) {
        return -2;
    }

    /* keep the source row order, so rows stream straight through */
    bmp_write_header((int)w, h, top_down);
    for (y = 0; y < (u32)h; y++) {
        u32 i;

        if (in_read(f, off + y * stride, line, stride) != (int)stride) {
            return -3;
        }
        if (bpp == 24) {
            memcpy(g_row, line, w * 3u);
        } else {
            for (i = 0; i < w; i++) {
                g_row[i * 3 + 0] = line[i * 4 + 0];
                g_row[i * 3 + 1] = line[i * 4 + 1];
                g_row[i * 3 + 2] = line[i * 4 + 2];
            }
        }
        out_write(g_row, g_bmp_rowbytes);
    }
    return 0;
}

/* ---------------------------------------------------------------- */
/* TGA input                                                         */
/* ---------------------------------------------------------------- */
static void tga_emit_line(const u8 *line, u32 w, u32 npx)
{
    u32 i;

    for (i = 0; i < w; i++) {
        if (npx == 1) {
            g_row[i * 3 + 0] = line[i];
            g_row[i * 3 + 1] = line[i];
            g_row[i * 3 + 2] = line[i];
        } else {
            g_row[i * 3 + 0] = line[i * npx + 0];
            g_row[i * 3 + 1] = line[i * npx + 1];
            g_row[i * 3 + 2] = line[i * npx + 2];
        }
    }
    out_write(g_row, g_bmp_rowbytes);
}

static int convert_tga(InFile *f, const u8 *hdr, int w_cap)
{
    u32 idlen = hdr[0];
    u32 cmap = hdr[1];
    u32 type = hdr[2];
    u32 w = rd16(hdr + 12);
    u32 h = rd16(hdr + 14);
    u32 bpp = hdr[16];
    u32 desc = hdr[17];
    int top_down = (desc & 0x20u) != 0;
    int rle = (type == 10 || type == 11);
    u32 off = 18u + idlen;
    u32 npx;
    u32 x = 0, y = 0;
    static u8 line[16384];

    if (cmap != 0) {
        print("conv: TGA colour-mapped images are not supported\n");
        return -2;
    }
    if (!(type == 2 || type == 3 || type == 10 || type == 11)) {
        print("conv: TGA must be type 2/3/10/11\n");
        return -2;
    }
    if (w == 0 || h == 0 || w > (u32)w_cap) {
        return -2;
    }
    if (!(bpp == 8 || bpp == 24 || bpp == 32)) {
        print("conv: TGA must be 8, 24 or 32 bpp\n");
        return -2;
    }
    npx = bpp / 8u;
    if (w * npx > sizeof(line)) {
        return -2;
    }

    /* output keeps the source row order, so a stream decode is enough */
    bmp_write_header((int)w, (int)h, top_down);

    if (!rle) {
        u32 row_bytes = w * npx;

        for (y = 0; y < h; y++) {
            if (in_read(f, off + y * row_bytes, line, row_bytes) !=
                (int)row_bytes) {
                return -3;
            }
            tga_emit_line(line, w, npx);
        }
        return 0;
    }

    while (y < h) {
        u8 pk;
        u32 count;

        if (in_read(f, off, &pk, 1) != 1) {
            return -3;
        }
        off++;
        count = (u32)(pk & 0x7Fu) + 1u;
        if (pk & 0x80u) {
            u8 px[4];
            u32 i;

            if (in_read(f, off, px, npx) != (int)npx) {
                return -3;
            }
            off += npx;
            for (i = 0; i < count && y < h; i++) {
                memcpy(line + x * npx, px, npx);
                x++;
                if (x == w) {
                    tga_emit_line(line, w, npx);
                    x = 0;
                    y++;
                }
            }
        } else {
            u8 raw[4 * 128];
            u32 total = count * npx;
            u32 i;

            if (total > sizeof(raw)) {
                return -2;
            }
            if (in_read(f, off, raw, total) != (int)total) {
                return -3;
            }
            off += total;
            for (i = 0; i < count && y < h; i++) {
                memcpy(line + x * npx, raw + i * npx, npx);
                x++;
                if (x == w) {
                    tga_emit_line(line, w, npx);
                    x = 0;
                    y++;
                }
            }
        }
    }
    return 0;
}

/* ---------------------------------------------------------------- */
/* PNG: zlib/deflate inflate (puff-style) + unfiltering               */
/* ---------------------------------------------------------------- */
#define WIN_SIZE 32768u

typedef struct {
    const u8 *fname;
    InFile file;
    u32 read_off;      /* file offset of the next unread byte of IDAT data */
    u32 chunk_left;    /* bytes left in the current IDAT chunk */
    int started;
    u8 ib[4096];
    u32 ib_len;
    u32 ib_pos;
    int in_eof;
    int err;

    u32 bitbuf;
    int bitcnt;

    u8 *win;
    u32 win_pos;

    int w, h, ch;
    int pal;           /* palette present */
    int y;
    u8 *cur;
    u32 cur_fill;
    u32 row_len;       /* 1 + w*ch */
    u8 *prev;
} Png;

/* ---- byte input: walks IDAT chunks across the file ---- */
static int png_fill(Png *p)
{
    for (;;) {
        u32 n;

        if (p->chunk_left > 0) {
            n = p->chunk_left;
            if (n > sizeof(p->ib)) {
                n = sizeof(p->ib);
            }
            if (in_read(&p->file, p->read_off, p->ib, n) != (int)n) {
                p->err = 1;
                return 0;
            }
            p->read_off += n;
            p->chunk_left -= n;
            p->ib_len = n;
            p->ib_pos = 0;
            return 1;
        }
        /* next chunk header */
        {
            u8 ch[8];
            u32 len;
            u32 type;

            if (in_read(&p->file, p->read_off, ch, 8) != 8) {
                p->err = 1;
                return 0;
            }
            len = rd32be(ch);
            p->read_off += 8;
            if (chunk_is(ch + 4, "IDAT")) {
                p->chunk_left = len;
                p->started = 1;
                continue;
            }
            if (chunk_is(ch + 4, "IEND")) {
                p->in_eof = 1;
                p->err = 1;
                return 0;
            }
            p->read_off += len + 4u;
            (void)type;
        }
    }
}

static int png_byte(Png *p)
{
    if (p->ib_pos >= p->ib_len) {
        if (!png_fill(p)) {
            return -1;
        }
    }
    return p->ib[p->ib_pos++];
}

static u32 png_bits(Png *p, int need)
{
    u32 val = p->bitbuf;

    while (p->bitcnt < need) {
        int b = png_byte(p);

        if (b < 0) {
            p->err = 1;
            return 0;
        }
        val |= (u32)b << p->bitcnt;
        p->bitcnt += 8;
    }
    p->bitbuf = (need >= 32) ? 0u : (val >> need);
    p->bitcnt -= need;
    return val & ((need >= 32) ? 0xFFFFFFFFu : ((1u << need) - 1u));
}

/* ---- huffman ---- */
typedef struct {
    short count[16];
    short symbol[288];
} Huff;

static void huff_build(Huff *h, const u8 *lengths, int n)
{
    short offs[16];
    int i;

    for (i = 0; i < 16; i++) {
        h->count[i] = 0;
    }
    for (i = 0; i < n; i++) {
        h->count[lengths[i]]++;
    }
    offs[1] = 0;
    for (i = 1; i < 15; i++) {
        offs[i + 1] = (short)(offs[i] + h->count[i]);
    }
    for (i = 0; i < n; i++) {
        if (lengths[i] != 0) {
            h->symbol[offs[lengths[i]]++] = (short)i;
        }
    }
}

static int huff_decode(Png *p, const Huff *h)
{
    int len = 1, code = 0, first = 0, index = 0;

    for (;;) {
        int count;

        code |= (int)png_bits(p, 1);
        count = h->count[len];
        if (code - first < count) {
            return h->symbol[index + (code - first)];
        }
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
        len++;
        if (len > 15) {
            p->err = 1;
            return -1;
        }
    }
}

static void png_emit(Png *p, u8 b);

static int inflate_stream(Png *p)
{
    static const u16 len_base[29] = {
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
        35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
    };
    static const u8 len_extra[29] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
        3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
    };
    static const u16 dist_base[30] = {
        1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129,
        193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097,
        6145, 8193, 12289, 16385, 24577
    };
    static const u8 dist_extra[30] = {
        0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6,
        6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
    };
    Huff lit, dist;
    int last;

    /* zlib header */
    (void)png_byte(p);
    (void)png_byte(p);

    do {
        int type;

        last = (int)png_bits(p, 1);
        type = (int)png_bits(p, 2);
        if (type == 0) {
            u32 n, i;
            int a, b, c, d;

            /* stored block: drop to a byte boundary, then LEN/NLEN */
            p->bitbuf = 0;
            p->bitcnt = 0;
            a = png_byte(p);
            b = png_byte(p);
            c = png_byte(p);
            d = png_byte(p);
            if (a < 0 || b < 0 || c < 0 || d < 0) {
                return -1;
            }
            n = (u32)(a | (b << 8));
            (void)c;
            (void)d;
            for (i = 0; i < n; i++) {
                int b = png_byte(p);

                if (b < 0) {
                    return -1;
                }
                png_emit(p, (u8)b);
                if (p->err) {
                    return -1;
                }
            }
            continue;
        }
        if (type == 1) {
            u8 lengths[288];
            int i;

            for (i = 0; i < 144; i++) {
                lengths[i] = 8;
            }
            for (; i < 256; i++) {
                lengths[i] = 9;
            }
            for (; i < 280; i++) {
                lengths[i] = 7;
            }
            for (; i < 288; i++) {
                lengths[i] = 8;
            }
            huff_build(&lit, lengths, 288);
            for (i = 0; i < 30; i++) {
                lengths[i] = 5;
            }
            huff_build(&dist, lengths, 30);
        } else if (type == 2) {
            static const u8 order[19] = {
                16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
            };
            u8 lengths[320];
            int nlen = (int)png_bits(p, 5) + 257;
            int ndist = (int)png_bits(p, 5) + 1;
            int ncode = (int)png_bits(p, 4) + 4;
            int i;

            for (i = 0; i < 19; i++) {
                lengths[i] = 0;
            }
            for (i = 0; i < ncode; i++) {
                lengths[order[i]] = (u8)png_bits(p, 3);
            }
            huff_build(&lit, lengths, 19);
            {
                int idx = 0;

                while (idx < nlen + ndist) {
                    int sym = huff_decode(p, &lit);

                    if (sym < 0) {
                        return -1;
                    }
                    if (sym < 16) {
                        lengths[idx++] = (u8)sym;
                    } else {
                        int rep;
                        u8 val = 0;

                        if (sym == 16) {
                            if (idx == 0) {
                                return -1;
                            }
                            val = lengths[idx - 1];
                            rep = 3 + (int)png_bits(p, 2);
                        } else if (sym == 17) {
                            rep = 3 + (int)png_bits(p, 3);
                        } else {
                            rep = 11 + (int)png_bits(p, 7);
                        }
                        if (idx + rep > nlen + ndist) {
                            return -1;
                        }
                        while (rep--) {
                            lengths[idx++] = val;
                        }
                    }
                }
            }
            huff_build(&lit, lengths, nlen);
            huff_build(&dist, lengths + nlen, ndist);
        } else {
            return -1;
        }

        for (;;) {
            int sym = huff_decode(p, &lit);

            if (sym < 0) {
                return -1;
            }
            if (sym < 256) {
                png_emit(p, (u8)sym);
                if (p->err) {
                    return -1;
                }
            } else if (sym == 256) {
                break;
            } else {
                int li = sym - 257;
                u32 len, dcode, d;
                int dsym;

                if (li >= 29) {
                    return -1;
                }
                len = len_base[li] + png_bits(p, len_extra[li]);
                dsym = huff_decode(p, &dist);
                if (dsym < 0 || dsym >= 30) {
                    return -1;
                }
                dcode = dist_base[dsym] + png_bits(p, dist_extra[dsym]);
                while (len--) {
                    u8 v = p->win[(p->win_pos - dcode) & (WIN_SIZE - 1u)];

                    png_emit(p, v);
                    if (p->err) {
                        return -1;
                    }
                }
            }
        }
    } while (!last);

    return 0;
}

/* ---- row assembly + unfilter + BMP emit ---- */
static u8 g_palette[256 * 3];
static int g_pal_count = 0;
static int g_png_colortype = 0;

static int paeth(int a, int b, int c)
{
    int p = a + b - c;
    int pa = p > a ? p - a : a - p;
    int pb = p > b ? p - b : b - p;
    int pc = p > c ? p - c : c - p;

    if (pa <= pb && pa <= pc) {
        return a;
    }
    return (pb <= pc) ? b : c;
}

static void png_emit(Png *p, u8 b)
{
    if (p->cur_fill >= p->row_len) {
        p->err = 1;
        return;
    }
    p->cur[p->cur_fill++] = b;
    if (p->cur_fill < p->row_len) {
        return;
    }

    /* full raw row: [filter][data...] */
    {
        int filter = p->cur[0];
        u8 *src = p->cur + 1;
        u32 n = (u32)p->w * (u32)p->ch;
        u32 i;
        int bppx = p->ch;

        for (i = 0; i < n; i++) {
            int a = (i >= (u32)bppx) ? src[i - (u32)bppx] : 0;
            int b = p->prev ? p->prev[i] : 0;
            int c = (p->prev && i >= (u32)bppx) ? p->prev[i - (u32)bppx] : 0;
            int x = src[i];

            switch (filter) {
            case 0:
                break;
            case 1:
                x += a;
                break;
            case 2:
                x += b;
                break;
            case 3:
                x += (a + b) >> 1;
                break;
            case 4:
                x += paeth(a, b, c);
                break;
            default:
                p->err = 1;
                return;
            }
            src[i] = (u8)x;
        }

        /* to BGR row */
        for (i = 0; i < (u32)p->w; i++) {
            u8 r, g, bb;

            switch (g_png_colortype) {
            case 0: /* gray */
                r = g = bb = src[i];
                break;
            case 2: /* rgb */
                r = src[i * 3 + 0];
                g = src[i * 3 + 1];
                bb = src[i * 3 + 2];
                break;
            case 6: /* rgba */
                r = src[i * 4 + 0];
                g = src[i * 4 + 1];
                bb = src[i * 4 + 2];
                break;
            default: { /* palette */
                u32 idx = src[i];

                if ((int)idx < g_pal_count) {
                    r = g_palette[idx * 3 + 0];
                    g = g_palette[idx * 3 + 1];
                    bb = g_palette[idx * 3 + 2];
                } else {
                    r = g = bb = 0;
                }
                break;
            }
            }
            g_row[i * 3 + 0] = bb;
            g_row[i * 3 + 1] = g;
            g_row[i * 3 + 2] = r;
        }
        out_write(g_row, g_bmp_rowbytes);

        memcpy(p->prev, src, n);
        p->cur_fill = 0;
        p->y++;
        if (p->y > p->h) {
            p->err = 1;
        }
    }
}

static int convert_png(InFile *f, int w_cap, u8 *win, u8 *prev, u8 *cur)
{
    u8 sig[8];
    Png p;
    int rc;

    if (in_read(f, 0, sig, 8) != 8) {
        return -2;
    }
    if (!(sig[0] == 0x89 && sig[1] == 'P' && sig[2] == 'N' && sig[3] == 'G')) {
        return -2;
    }

    memset(&p, 0, sizeof(p));
    p.file = *f;
    p.read_off = 8;
    p.win = win;
    g_pal_count = 0;

    /* walk chunks until IEND, handling IHDR/PLTE/IDAT */
    for (;;) {
        u8 ch[8];
        u32 len;

        if (in_read(f, p.read_off, ch, 8) != 8) {
            print("conv: PNG chunk header truncated\n");
            return -2;
        }
        len = rd32be(ch);

        if (chunk_is(ch + 4, "IHDR")) {
            u8 ih[13];

            if (len != 13 || in_read(f, p.read_off + 8, ih, 13) != 13) {
                print("conv: truncated IHDR\n");
                return -2;
            }
            p.w = (int)rd32be(ih);
            p.h = (int)rd32be(ih + 4);
            {
                int depth = ih[8];
                int ctype = ih[9];
                int interlace = ih[12];

                if (depth != 8) {
                    print("conv: only 8-bit PNG is supported (this one is ");
                    print_uint((u32)depth);
                    print("-bit)\n");
                    return -2;
                }
                if (interlace != 0) {
                    print("conv: interlaced PNG is not supported\n");
                    return -2;
                }
                if (p.w <= 0 || p.h <= 0 || p.w > w_cap || p.h > 8192) {
                    print("conv: PNG size not supported\n");
                    return -2;
                }
                switch (ctype) {
                case 0:
                    p.ch = 1;
                    break;
                case 2:
                    p.ch = 3;
                    break;
                case 3:
                    p.ch = 1;
                    break;
                case 6:
                    p.ch = 4;
                    break;
                default:
                    print("conv: PNG colour type not supported\n");
                    return -2;
                }
                g_png_colortype = ctype;
            }
            p.read_off += 12u + len;
            continue;
        }
        if (chunk_is(ch + 4, "PLTE")) {
            if (len > sizeof(g_palette)) {
                len = sizeof(g_palette);
            }
            if (in_read(f, p.read_off + 8, g_palette, len) != (int)len) {
                return -2;
            }
            g_pal_count = (int)(len / 3u);
            p.read_off += 12u + len;
            continue;
        }
        if (chunk_is(ch + 4, "IDAT")) {
            break;
        }
        if (chunk_is(ch + 4, "IEND")) {
            print("conv: PNG has no IDAT\n");
            return -2;
        }
        p.read_off += 12u + len;
    }

    if (p.w == 0 || p.h == 0) {
        print("dbg: no IHDR\n");
        return -2;
    }
    p.row_len = 1u + (u32)p.w * (u32)p.ch;
    p.cur = cur;
    p.cur_fill = 0;
    p.prev = prev;
    memset(prev, 0, (u32)p.w * (u32)p.ch);

    bmp_write_header(p.w, p.h, 1);
    p.chunk_left = 0;
    rc = inflate_stream(&p);

    if (rc != 0 || p.err || p.y != p.h) {
        print("dbg: inflate rc=");
        print_uint((u32)(-rc));
        print(" err=");
        print_uint((u32)p.err);
        print(" y=");
        print_uint((u32)p.y);
        print(" h=");
        print_uint((u32)p.h);
        print("\n");
        if (!p.err && p.y != p.h) {
            /* short data */
        }
        return -3;
    }
    return 0;
}

/* ---------------------------------------------------------------- */
/* WAV -> .TONE                                                      */
/* ---------------------------------------------------------------- */
typedef struct {
    InFile file;
    int channels;
    int bits;
    u32 rate;
    u32 data_off;
    u32 data_len;
    u32 pos;
    u8 buf[8192];
    u32 blen;
    u32 bpos;
} Wav;

static int wav_open(Wav *w, InFile *f)
{
    u8 hdr[12];
    u32 off;

    w->file = *f;
    if (in_read(f, 0, hdr, 12) != 12) {
        return -1;
    }
    if (!(hdr[0] == 'R' && hdr[1] == 'I' && hdr[2] == 'F' && hdr[3] == 'F') ||
        !(hdr[8] == 'W' && hdr[9] == 'A' && hdr[10] == 'V' && hdr[11] == 'E')) {
        return -1;
    }
    w->channels = 0;
    off = 12;
    while (off + 8 <= f->size) {
        u8 ch[8];
        u32 len, type;

        if (in_read(f, off, ch, 8) != 8) {
            return -1;
        }
        type = rd32(ch);        /* WAV: chunk id first ... */
        len = rd32(ch + 4);     /* ... then the little-endian size */
        if (type == 0x20746D66u /* "fmt " */) {
            u8 fm[16];

            if (len < 16 || in_read(f, off + 8, fm, 16) != 16) {
                return -1;
            }
            if (rd16(fm) != 1) {
                print("conv: WAV must be uncompressed PCM\n");
                return -1;
            }
            w->channels = (int)rd16(fm + 2);
            w->rate = rd32(fm + 4);
            w->bits = (int)rd16(fm + 14);
        } else if (type == 0x61746164u /* "data" */) {
            w->data_off = off + 8u;
            w->data_len = len;
            if (w->data_off + w->data_len > f->size) {
                w->data_len = f->size - w->data_off;
            }
            if (w->channels != 0 && w->channels <= 2 &&
                (w->bits == 8 || w->bits == 16) && w->rate >= 8000u) {
                w->pos = 0;
                w->blen = 0;
                w->bpos = 0;
                return 0;
            }
            return -1;
        }
        off += 8u + len + (len & 1u);
    }
    return -1;
}

static int wav_raw(Wav *w, u8 *dst, u32 n)
{
    if (w->bpos >= w->blen) {
        u32 want = n;

        if (want > sizeof(w->buf)) {
            want = sizeof(w->buf);
        }
        if (w->pos + want > w->data_len) {
            want = w->data_len - w->pos;
        }
        if (want == 0) {
            return 0;
        }
        if (in_read(&w->file, w->data_off + w->pos, w->buf, want) != (int)want) {
            return -1;
        }
        w->pos += want;
        w->blen = want;
        w->bpos = 0;
    }
    {
        u32 avail = w->blen - w->bpos;
        u32 take = (n < avail) ? n : avail;

        memcpy(dst, w->buf + w->bpos, take);
        w->bpos += take;
        return (int)take;
    }
}

static int wav_mono(Wav *w, int *out)
{
    u8 raw[4];
    u32 need = (u32)(w->channels * (w->bits / 8));
    int got = wav_raw(w, raw, need);
    int l, r, v;

    if (got < (int)need) {
        return 0;
    }
    if (w->bits == 8) {
        l = ((int)raw[0] - 128) * 256;
        r = (w->channels == 2) ? ((int)raw[1] - 128) * 256 : l;
    } else {
        l = (int)(short)((u32)raw[0] | ((u32)raw[1] << 8));
        r = (w->channels == 2)
                ? (int)(short)((u32)raw[2] | ((u32)raw[3] << 8))
                : l;
    }
    v = (l + r) / 2;
    *out = v;
    return 1;
}

static u32 isqrt32(u32 v)
{
    u32 x = v, y;

    if (v == 0) {
        return 0;
    }
    y = (x + 1u) / 2u;
    while (y < x) {
        x = y;
        y = (x + v / x) / 2u;
    }
    return x;
}

/* C0..B7 integer Hz, same table as sound.c */
static const u16 g_hz[96] = {
    16, 17, 18, 19, 21, 22, 23, 24, 26, 28, 29, 31,
    33, 35, 37, 39, 41, 44, 46, 49, 52, 55, 58, 62,
    65, 69, 73, 78, 82, 87, 92, 98, 104, 110, 117, 123,
    131, 139, 147, 156, 165, 175, 185, 196, 208, 220, 233, 247,
    262, 277, 294, 311, 330, 349, 370, 392, 415, 440, 466, 494,
    523, 554, 587, 622, 659, 698, 740, 784, 831, 880, 932, 988,
    1047, 1109, 1175, 1245, 1319, 1397, 1480, 1568, 1661, 1760, 1865, 1976,
    2093, 2217, 2349, 2489, 2637, 2794, 2960, 3136, 3322, 3520, 3729, 3951
};

static void note_name(int idx, char *out)
{
    static const char *nm[12] = {
        "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"
    };
    int oct = idx / 12;
    const char *s = nm[idx % 12];
    int i = 0;

    while (s[i] != '\0') {
        out[i] = s[i];
        i++;
    }
    out[i++] = (char)('0' + oct);
    out[i] = '\0';
}

#define FRAME 320      /* samples per analysis frame at 8 kHz = 40 ms */

static int convert_wav(InFile *f, int max_seconds)
{
    Wav w;
    static signed short frame[FRAME];
    u32 step;
    u32 total_ms = 0;
    int cur_note = -99;
    u32 cur_ms = 0;
    int quiet_frames = 0;
    u32 frames = 0;
    u32 frame_limit;
    char line[32];
    u8 obuf[256];
    u32 olen = 0;
    char hdrtext[96];
    u32 hlen = 0;

    if (wav_open(&w, f) != 0) {
        print("conv: not a PCM WAV file\n");
        return -2;
    }
    print("conv: WAV ");
    print_uint(w.rate);
    print(" Hz, ");
    print_uint((u32)w.channels);
    print(" ch, ");
    print_uint((u32)w.bits);
    print(" bit\n");

    step = w.rate / 8000u;
    if (step < 1u) {
        step = 1u;
    }
    frame_limit = (u32)max_seconds * 25u;   /* 40 ms frames */

    /* header of the score */
    {
        const char *h = "# Generated by CONV.BIN from a WAV file\n"
                        "tempo 120\n"
                        "octave 4\n";
        u32 i;

        for (i = 0; h[i] != '\0'; i++) {
            hdrtext[hlen++] = h[i];
        }
    }
    if (out_open(g_out_name) != 0) {
        return -4;
    }
    out_write(hdrtext, hlen);

    for (;;) {
        u32 n = 0;
        u32 energy = 0;
        u32 best_lag = 0;
        u32 best_score = 0;
        u32 skip = 0;
        int note;
        char nm[8];
        u32 i;

        if (frames >= frame_limit) {
            break;
        }

        /* fill one frame at 8 kHz */
        for (n = 0; n < FRAME;) {
            int v;

            if (!wav_mono(&w, &v)) {
                break;
            }
            if (skip > 0) {
                skip--;
                continue;
            }
            skip = step - 1u;
            frame[n++] = (signed short)(v >> 8);   /* keep 8 bits of range */
        }
        if (n < FRAME) {
            if (n > 0) {
                while (n < FRAME) {
                    frame[n++] = 0;
                }
            } else {
                break;
            }
        }
        frames++;

        for (i = 0; i < FRAME; i++) {
            int s = frame[i];
            energy += (u32)(s * s);
        }
        if (energy < 4000u) {
            /* silence */
            quiet_frames++;
            if (cur_note != -1) {
                if (cur_ms > 0 && cur_note >= 0) {
                    note_name(cur_note, nm);
                    {
                        u32 k = 0, j;
                        for (j = 0; nm[j] != '\0'; j++) {
                            line[k++] = nm[j];
                        }
                        line[k++] = ' ';
                        {
                            char num[12];
                            int nn = 0;
                            u32 v = cur_ms;
                            if (v == 0) {
                                num[nn++] = '0';
                            }
                            while (v > 0) {
                                num[nn++] = (char)('0' + (int)(v % 10u));
                                v /= 10u;
                            }
                            while (nn > 0) {
                                line[k++] = num[--nn];
                            }
                        }
                        line[k++] = 'm';
                        line[k++] = 's';
                        line[k++] = '\n';
                        memcpy(obuf, line, k);
                        olen = k;
                        out_write(obuf, olen);
                    }
                }
                cur_note = -1;
                cur_ms = 0;
            }
            cur_ms += 40;
            total_ms += 40;
            if (cur_ms >= 2000u) {
                /* emit a long rest */
                const char *r = "R 2000ms\n";
                out_write(r, 9);
                cur_ms = 0;
            }
            continue;
        }
        quiet_frames = 0;

        /* pitch by normalised autocorrelation over lags 8..114 (70..1000 Hz) */
        {
            u32 lag;
            u32 e1 = isqrt32(energy) + 1u;

            for (lag = 8; lag <= 114; lag++) {
                s32 sum = 0;
                u32 k;

                for (k = 0; k + lag < FRAME; k++) {
                    sum += (s32)frame[k] * (s32)frame[k + lag];
                }
                {
                    u32 score = (u32)(sum > 0 ? sum : 0) / e1;

                    if (score > best_score) {
                        best_score = score;
                        best_lag = lag;
                    }
                }
            }
        }

        if (best_lag == 0 || best_score < 4u) {
            note = -1;
        } else {
            u32 freq = 8000u / best_lag;
            u32 k;
            u32 bestd = 0xFFFFFFFFu;
            int bestk = 24;

            for (k = 24; k < 96; k++) {
                u32 hz = g_hz[k];
                u32 d;

                if (hz == 0) {
                    continue;
                }
                d = (freq > hz) ? (freq * 1000u / hz - 1000u)
                                : (hz * 1000u / freq - 1000u);
                if (d < bestd) {
                    bestd = d;
                    bestk = (int)k;
                }
            }
            note = (bestd < 60u) ? bestk : -1;
        }

        if (note != cur_note) {
            if (cur_note >= 0 && cur_ms > 0) {
                char nm2[8];
                u32 k = 0, j;

                note_name(cur_note, nm2);
                for (j = 0; nm2[j] != '\0'; j++) {
                    line[k++] = nm2[j];
                }
                line[k++] = ' ';
                {
                    char num[12];
                    int nn = 0;
                    u32 v = cur_ms;

                    if (v == 0) {
                        num[nn++] = '0';
                    }
                    while (v > 0) {
                        num[nn++] = (char)('0' + (int)(v % 10u));
                        v /= 10u;
                    }
                    while (nn > 0) {
                        line[k++] = num[--nn];
                    }
                }
                line[k++] = 'm';
                line[k++] = 's';
                line[k++] = '\n';
                out_write(line, k);
            } else if (cur_note == -1 && cur_ms >= 80u) {
                char num[12];
                u32 k = 0, j, v = cur_ms;
                int nn = 0;

                line[k++] = 'R';
                line[k++] = ' ';
                if (v == 0) {
                    num[nn++] = '0';
                }
                while (v > 0) {
                    num[nn++] = (char)('0' + (int)(v % 10u));
                    v /= 10u;
                }
                for (j = (u32)nn; j > 0; j--) {
                    line[k++] = num[j - 1];
                }
                line[k++] = 'm';
                line[k++] = 's';
                line[k++] = '\n';
                out_write(line, k);
            }
            cur_note = note;
            cur_ms = 0;
        }
        cur_ms += 40;
        total_ms += 40;
    }

    /* flush */
    if (cur_note >= 0 && cur_ms > 0) {
        char nm2[8];
        u32 k = 0, j;

        note_name(cur_note, nm2);
        for (j = 0; nm2[j] != '\0'; j++) {
            line[k++] = nm2[j];
        }
        line[k++] = ' ';
        {
            char num[12];
            int nn = 0;
            u32 v = cur_ms;

            if (v == 0) {
                num[nn++] = '0';
            }
            while (v > 0) {
                num[nn++] = (char)('0' + (int)(v % 10u));
                v /= 10u;
            }
            while (nn > 0) {
                line[k++] = num[--nn];
            }
        }
        line[k++] = 'm';
        line[k++] = 's';
        line[k++] = '\n';
        out_write(line, k);
    }

    if (out_close(1) != 0) {
        return -4;
    }
    print("conv: wrote ");
    print_uint(g_out_bytes);
    print(" bytes, ");
    print_uint(total_ms / 1000u);
    print(" s of audio\n");
    return 0;
}

/* ---------------------------------------------------------------- */
/* format sniffing + main                                            */
/* ---------------------------------------------------------------- */
static int is_png(const u8 *h)
{
    return h[0] == 0x89 && h[1] == 'P' && h[2] == 'N' && h[3] == 'G';
}

static int is_ppm(const u8 *h)
{
    return h[0] == 'P' && (h[1] == '6' || h[1] == '5' || h[1] == '3' || h[1] == '2');
}

static int is_wav(InFile *f)
{
    u8 h[12];

    if (in_read(f, 0, h, 12) != 12) {
        return 0;
    }
    return h[0] == 'R' && h[1] == 'I' && h[2] == 'F' && h[3] == 'F' &&
           h[8] == 'W' && h[9] == 'A' && h[10] == 'V' && h[11] == 'E';
}

static const char *g_in_name;

static int convert_image(const char *in, const char *out)
{
    InFile f;
    u8 hdr[64];
    int rc;
    int w_cap = 4096;

    if (in_stat(&f, in) != 0) {
        print("conv: cannot open ");
        print(in);
        print("\n");
        return -1;
    }
    if (in_read(&f, 0, hdr, sizeof(hdr)) <= 0) {
        return -2;
    }
    g_out_name = out;
    if (out_open(out) != 0) {
        print("conv: cannot create ");
        print(out);
        print("\n");
        return -4;
    }

    if (is_png(hdr)) {
        /* buffers live here so the binary stays small */
        static u8 win[WIN_SIZE];
        static u8 prev[16384];
        static u8 cur[16384];
        static u8 row[16384];

        g_row = row;
        g_row_cap = sizeof(row);
        print("conv: PNG -> BMP\n");
        rc = convert_png(&f, w_cap, win, prev, cur);
    } else if (hdr[0] == 'B' && hdr[1] == 'M') {
        static u8 row[16384];

        g_row = row;
        g_row_cap = sizeof(row);
        print("conv: BMP -> BMP (24-bit, top-down)\n");
        rc = convert_bmp(&f, w_cap);
    } else if (is_ppm(hdr)) {
        static u8 row[16384];

        g_row = row;
        g_row_cap = sizeof(row);
        print("conv: PNM -> BMP\n");
        rc = convert_ppm(&f, hdr[1] == '3' || hdr[1] == '2',
                         hdr[1] == '5' || hdr[1] == '2', w_cap);
    } else if (hdr[2] == 2 || hdr[2] == 3 || hdr[2] == 10 || hdr[2] == 11) {
        static u8 row[16384];

        g_row = row;
        g_row_cap = sizeof(row);
        print("conv: TGA -> BMP\n");
        rc = convert_tga(&f, hdr, w_cap);
    } else {
        print("conv: unknown image format (supported: PNG 8-bit, BMP, "
              "PPM/PGM, TGA)\n");
        rc = -2;
    }

    if (rc == 0) {
        if (out_close(1) != 0) {
            rc = -4;
        } else {
            print("conv: OK -> ");
            print(out);
            print(" (");
            print_uint(g_out_bytes);
            print(" bytes)\n");
        }
    } else {
        out_close(0);
        print("conv: failed (code ");
        print_uint((u32)(-rc));
        print(")\n");
    }
    return rc;
}

static int convert_audio(const char *in, const char *out)
{
    InFile f;
    int rc;

    if (in_stat(&f, in) != 0) {
        print("conv: cannot open ");
        print(in);
        print("\n");
        return -1;
    }
    if (!is_wav(&f)) {
        print("conv: only PCM WAV is supported (no MP3/AAC/OGG decoder)\n");
        return -2;
    }
    g_out_name = out;
    rc = convert_wav(&f, 600);   /* at most 10 minutes of source */
    if (rc != 0) {
        out_close(0);
        print("conv: audio conversion failed\n");
    }
    return rc;
}

static void show_info(const char *in)
{
    InFile f;
    u8 h[64];

    if (in_stat(&f, in) != 0) {
        print("conv: cannot open ");
        print(in);
        print("\n");
        return;
    }
    print(in);
    print(": ");
    print_uint(f.size);
    print(" bytes\n  signature ");
    {
        u32 i;
        u32 n = (f.size < 16u) ? f.size : 16u;

        if (in_read(&f, 0, h, n) <= 0) {
            return;
        }
        for (i = 0; i < n; i++) {
            print_hex2(h[i]);
            print(" ");
        }
    }
    print("\n  type: ");
    if (is_png(h)) {
        print("PNG image");
    } else if (h[0] == 'B' && h[1] == 'M') {
        print("BMP image");
    } else if (is_ppm(h)) {
        print("PNM image (PPM/PGM)");
    } else if (is_wav(&f)) {
        print("RIFF WAVE audio");
    } else if (h[0] == 0xFF && (h[1] & 0xE0u) == 0xE0u) {
        print("JPEG (decoder not included)");
    } else if (h[0] == 'I' && h[1] == 'D' && h[2] == '3') {
        print("MP3 (decoder not included)");
    } else if (h[0] == 'G' && h[1] == 'I' && h[2] == 'F') {
        print("GIF (decoder not included)");
    } else {
        print("unknown");
    }
    print("\n");
}

void _start(void)
{
    u32 argc = sys3(SYS_ARGC, 0, 0, 0);
    const char *mode = 0;
    const char *in = 0;
    const char *out = 0;

    if (argc >= 1) {
        mode = (const char *)sys3(SYS_ARGV, 0, 0, 0);
    }
    if (argc >= 2) {
        in = (const char *)sys3(SYS_ARGV, 1, 0, 0);
    }
    if (argc >= 3) {
        out = (const char *)sys3(SYS_ARGV, 2, 0, 0);
    }

    if (mode == 0 || in == 0) {
        print("MiniOS file converter\n"
              "  app CONV.BIN IMG  IN.PNG  OUT.BMP    image -> BMP\n"
              "  app CONV.BIN AUD  IN.WAV  OUT.TON   audio -> tone score\n"
              "  app CONV.BIN INFO FILE               identify a file\n"
              "Images: PNG 8-bit, BMP, PPM/PGM, TGA   Audio: PCM WAV\n");
        sys_exit(0);
    }

    if (str_eq_ci(mode, "INFO")) {
        show_info(in);
        sys_exit(0);
    }
    if (out == 0) {
        print("conv: missing output file name\n");
        sys_exit(1);
    }
    if (str_eq_ci(mode, "IMG")) {
        sys_exit((u32)(convert_image(in, out) == 0 ? 0 : 1));
    }
    if (str_eq_ci(mode, "AUD")) {
        sys_exit((u32)(convert_audio(in, out) == 0 ? 0 : 1));
    }

    print("conv: unknown mode ");
    print(mode);
    print(" (use IMG, AUD or INFO)\n");
    sys_exit(1);
}