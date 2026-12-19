/* sound.c -- MiniOS external app: PC speaker music player.
 *
 * Runs entirely in the application (ring 0 flat binary), so it touches the
 * PIT and the speaker gate directly.  The kernel is not involved beyond the
 * generic file + sleep syscalls.
 *
 *   app SOUND.BIN                 play the built-in demo (STAR.TON)
 *   app SOUND.BIN SONG.TONE       play a score file
 *
 * Score format (.TONE, plain text, one event per line):
 *   # comment        ( ; also starts a comment )
 *   tempo 120        beats per minute, one beat = 60000/tempo ms
 *   octave 4         default octave for following notes
 *   C 1              note, length in beats (1, 0.5, 0.25, 1.5 ...)
 *   D# 0.5           sharp;  Bb 0.5 flat is accepted too
 *   C5 1             note with an explicit octave (0..7)
 *   R 1              rest
 *   A4 250ms         length given directly in milliseconds
 */

typedef unsigned char  u8;
typedef unsigned short u16;
typedef unsigned int   u32;

/* ---------------------------------------------------------------- */
/* syscalls (see src/app.h)                                          */
/* ---------------------------------------------------------------- */
#define SYS_WRITE   0x01
#define SYS_EXIT    0x02
#define SYS_READ_AT 0x03
#define SYS_SIZE    0x04
#define SYS_SLEEP   0x0E
#define SYS_ARGC    0x0F
#define SYS_ARGV    0x10

static u32 sys3(u32 fn, u32 a, u32 b, u32 c)
{
    u32 r;
    __asm__ volatile("int $0x80" : "=a"(r) : "a"(fn), "b"(a), "c"(b), "d"(c)
                     : "memory");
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
/* port I/O                                                          */
/* ---------------------------------------------------------------- */
static void outb(u16 port, u8 val)
{
    __asm__ volatile("outb %0, %1" : : "a"(val), "Nd"(port));
}

static u8 inb(u16 port)
{
    u8 v;
    __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(port));
    return v;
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
    char tmp[12];
    int i = 0;

    if (v == 0) {
        print("0");
        return;
    }
    while (v > 0 && i < 11) {
        tmp[i++] = (char)('0' + (v % 10));
        v /= 10;
    }
    while (i > 0) {
        char c[2];
        c[0] = tmp[--i];
        c[1] = '\0';
        print(c);
    }
}

/* ---------------------------------------------------------------- */
/* speaker                                                           */
/* ---------------------------------------------------------------- */
#define PIT_HZ 1193182u

static void speaker_off(void)
{
    u8 v = inb(0x61);
    outb(0x61, (u8)(v & 0xFC));
}

static void speaker_tone(u32 hz)
{
    u32 div;

    if (hz < 20u) {
        speaker_off();
        return;
    }
    if (hz > 20000u) {
        hz = 20000u;
    }
    div = PIT_HZ / hz;
    if (div < 1u) {
        div = 1u;
    }
    if (div > 0xFFFFu) {
        div = 0xFFFFu;
    }
    /* channel 2, lobyte/hibyte, mode 3 (square wave), binary */
    outb(0x43, 0xB6);
    outb(0x42, (u8)(div & 0xFF));
    outb(0x42, (u8)(div >> 8));
    {
        u8 v = inb(0x61);
        outb(0x61, (u8)((v | 0x03) & 0xFD)); /* gate on, keep bit1 data */
    }
    outb(0x61, (u8)(inb(0x61) | 0x03));
}

/* C0 .. B7, integer Hz.  index = octave*12 + semitone */
static const u16 g_hz[96] = {
       16,    17,    18,    19,    21,    22,    23,    24,    26,    28,    29,    31,
       33,    35,    37,    39,    41,    44,    46,    49,    52,    55,    58,    62,
       65,    69,    73,    78,    82,    87,    92,    98,   104,   110,   117,   123,
      131,   139,   147,   156,   165,   175,   185,   196,   208,   220,   233,   247,
      262,   277,   294,   311,   330,   349,   370,   392,   415,   440,   466,   494,
      523,   554,   587,   622,   659,   698,   740,   784,   831,   880,   932,   988,
     1047,  1109,  1175,  1245,  1319,  1397,  1480,  1568,  1661,  1760,  1865,  1976,
     2093,  2217,  2349,  2489,  2637,  2794,  2960,  3136,  3322,  3520,  3729,  3951,
};

/* ---------------------------------------------------------------- */
/* score parsing                                                     */
/* ---------------------------------------------------------------- */
static int is_space(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == ',' || c == '|';
}

static int lower(char c)
{
    return (c >= 'A' && c <= 'Z') ? (c + 32) : c;
}

static int token_eq(const char *a, u32 n, const char *b)
{
    u32 i;

    for (i = 0; i < n; i++) {
        if (b[i] == '\0' || lower(a[i]) != lower(b[i])) {
            return 0;
        }
    }
    return b[n] == '\0';
}

static u32 parse_int(const char *s, u32 *used)
{
    u32 v = 0;
    u32 i = 0;

    while (s[i] >= '0' && s[i] <= '9') {
        v = v * 10u + (u32)(s[i] - '0');
        i++;
    }
    *used = i;
    return v;
}

/* length in milliseconds */
static u32 parse_len(const char *s, u32 beat_ms)
{
    u32 whole = 0, frac = 0, fdiv = 1, i = 0;
    int has_frac = 0;

    while (s[i] >= '0' && s[i] <= '9') {
        whole = whole * 10u + (u32)(s[i] - '0');
        i++;
    }
    if (s[i] == '.') {
        i++;
        has_frac = 1;
        while (s[i] >= '0' && s[i] <= '9' && fdiv < 1000u) {
            frac = frac * 10u + (u32)(s[i] - '0');
            fdiv *= 10u;
            i++;
        }
    }
    if (s[i] == 'm' || s[i] == 'M') {
        return whole; /* explicit milliseconds */
    }
    {
        u32 milli = whole * 1000u + (has_frac ? (frac * 1000u) / fdiv : 0u);
        return (milli * beat_ms) / 1000u;
    }
}

/* note letter -> semitone; returns -1 for rest, -2 for garbage */
static int parse_note(const char *s, int *octave_out, int *used_out)
{
    static const signed char base[7] = { 0, 2, 4, 5, 7, 9, 11 };
    int i = 0;
    int semitone;
    int oct;
    int cur;

    if (s[0] == 'R' || s[0] == 'r') {
        *used_out = 1;
        return -1;
    }
    cur = lower(s[0]);
    if (cur < 'a' || cur > 'g') {
        *used_out = 0;
        return -2;
    }
    semitone = base[cur - 'a'];
    i = 1;
    if (s[i] == '#') {
        semitone++;
        i++;
    } else if (s[i] == 'b' || s[i] == 'B') {
        semitone--;
        i++;
    }
    oct = *octave_out;
    if (s[i] >= '0' && s[i] <= '9') {
        oct = s[i] - '0';
        i++;
    }
    if (semitone < 0) {
        semitone += 12;
        oct--;
    }
    if (semitone > 11) {
        semitone -= 12;
        oct++;
    }
    if (oct < 0) {
        oct = 0;
    }
    if (oct > 7) {
        oct = 7;
    }
    *octave_out = oct;
    *used_out = i;
    return semitone;
}

static u32 note_hz(int semitone, int octave)
{
    int idx = octave * 12 + semitone;

    if (idx < 0) {
        idx = 0;
    }
    if (idx > 95) {
        idx = 95;
    }
    return (u32)g_hz[idx];
}

/* ---------------------------------------------------------------- */
/* playback                                                          */
/* ---------------------------------------------------------------- */
static void play_score(const char *name, const char *text, u32 size)
{
    u32 pos = 0;
    u32 beat_ms = 500;      /* tempo 120 */
    int octave = 4;
    int notes = 0;
    u32 elapsed = 0;

    print("Playing ");
    print(name);
    print("  (PC speaker, Ctrl+C not available -- let it finish)\n\n");

    while (pos < size) {
        const char *line = text + pos;
        u32 len = 0;
        u32 i = 0;
        u32 used = 0;

        while (pos + len < size && text[pos + len] != '\n') {
            len++;
        }
        pos += len + 1;

        /* strip leading blanks and comments */
        while (i < len && is_space(line[i])) {
            i++;
        }
        if (i >= len || line[i] == '#' || line[i] == ';') {
            continue;
        }

        if (token_eq(line + i, 5, "tempo")) {
            u32 v;
            i += 5;
            while (i < len && is_space(line[i])) {
                i++;
            }
            v = parse_int(line + i, &used);
            if (v >= 20u && v <= 400u) {
                beat_ms = 60000u / v;
            }
            continue;
        }
        if (token_eq(line + i, 6, "octave")) {
            u32 v;
            i += 6;
            while (i < len && is_space(line[i])) {
                i++;
            }
            v = parse_int(line + i, &used);
            octave = (v <= 7u) ? (int)v : 7;
            continue;
        }
        {
            int sem = parse_note(line + i, &octave, (int *)&used);
            u32 dur;

            if (sem == -2 || used == 0) {
                continue;
            }
            i += used;
            while (i < len && is_space(line[i])) {
                i++;
            }
            dur = (i < len) ? parse_len(line + i, beat_ms) : beat_ms;
            if (dur == 0) {
                continue;
            }
            if (dur > 8000u) {
                dur = 8000u;
            }

            if (sem >= 0) {
                u32 hz = note_hz(sem, octave);
                speaker_tone(hz);
                if ((notes & 7) == 0) {
                    print(".");
                }
                sys3(SYS_SLEEP, dur > 30u ? dur - 25u : dur, 0, 0);
                speaker_off();
                if (dur > 30u) {
                    sys3(SYS_SLEEP, 25, 0, 0);
                }
            } else {
                speaker_off();
                sys3(SYS_SLEEP, dur, 0, 0);
            }
            notes++;
            elapsed += dur;
        }
    }

    speaker_off();
    print("\n\nDone: ");
    print_uint((u32)notes);
    print(" events, ");
    print_uint(elapsed / 1000u);
    print(" s\n");
}

/* A short built-in score so "app SOUND.BIN" alone plays something. */
static const char g_demo[] =
    "tempo 132\n"
    "octave 4\n"
    "C 1\nC 1\nG 1\nG 1\nA 1\nA 1\nG 2\n"
    "F 1\nF 1\nE 1\nE 1\nD 1\nD 1\nC 2\n"
    "G 1\nG 1\nF 1\nF 1\nE 1\nE 1\nD 2\n"
    "G 1\nG 1\nF 1\nF 1\nE 1\nE 1\nD 2\n"
    "C 1\nC 1\nG 1\nG 1\nA 1\nA 1\nG 2\n"
    "F 1\nF 1\nE 1\nE 1\nD 1\nD 1\nC 2\n";

void _start(void)
{
    u32 argc = sys3(SYS_ARGC, 0, 0, 0);
    const char *file = 0;
    static char buf[24576];

    if (argc >= 1) {
        file = (const char *)sys3(SYS_ARGV, 0, 0, 0);
    }

    if (file != 0 && file[0] != '\0') {
        int size = (int)sys3(SYS_SIZE, (u32)file, 0, 0);

        if (size < 0) {
            print("sound: cannot open ");
            print(file);
            print("\n");
            sys_exit(1);
        }
        if ((u32)size > sizeof(buf)) {
            print("sound: score too large (limit ");
            print_uint((u32)sizeof(buf));
            print(" bytes)\n");
            sys_exit(2);
        }
        if (sys4(SYS_READ_AT, (u32)file, 0, (u32)buf, (u32)size) < 0) {
            print("sound: read error\n");
            sys_exit(3);
        }
        buf[size < (int)sizeof(buf) ? size : (int)sizeof(buf) - 1] = '\0';
        play_score(file, buf, (u32)size);
    } else {
        print("sound: no score given, playing the built-in demo\n"
              "       (usage: app SOUND.BIN FILE.TON)\n\n");
        play_score("built-in demo", g_demo, sizeof(g_demo) - 1);
    }

    sys_exit(0);
}
