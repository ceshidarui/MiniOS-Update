#include "lang.h"
#include "vga.h"
#include "fat12.h"
#include "ports.h"
#include "string.h"
#include "lang_glyphs.h"
#include "ime.h"

/*
 * VGA text-mode Chinese support.
 *
 * The VGA character generator has two active font maps (A and B), each
 * with 256 8x16 slots.  When the two maps differ, attribute bit 3 selects
 * between them instead of acting as foreground intensity.
 *
 * VGA font maps live in plane 2 with a non-sequential physical layout:
 *   map 0 @ 0x0000, map 4 @ 0x2000, map 1 @ 0x4000, ...
 * We use the natural adjacent pair map 0 + map 4:
 *   page 0 (attribute bit 3 == 0) -> map 0 @ 0x0000: BIOS ASCII in slots
 *                                    32..126 (untouched), free pairs in
 *                                    slots 0..31 and 128..255
 *   page 1 (attribute bit 3 == 1) -> map 4 @ 0x2000: free pairs 0..255
 * SR03 = 0x20 selects A=map0 (bit3 clear) and B=map4 (bit3 set).
 *
 * Each 16x16 Chinese glyph occupies two adjacent 8x16 slots (left/right
 * half).  There are 208 free pairs in total; glyphs are loaded on demand
 * into a cache.  When the cache is full, a pair whose slots are not used by
 * any cell currently on screen is evicted (the VGA buffer is scanned).
 *
 * On real VGA hardware bit 3 overrides the color bit; on many emulators
 * (including Hyper-V's VGA) it still affects the palette, so when Chinese is
 * active we mirror DAC entries 8..15 onto 0..7.
 */

#define PAIR_COUNT 208
#define CP_FREE    0xFFFFu

static Lang g_lang = LANG_EN;

static uint16_t pair_cp[PAIR_COUNT];
static uint8_t pair_page[PAIR_COUNT];
static uint8_t pair_slot[PAIR_COUNT];
static int cache_ready = 0;

static void build_pair_list(void)
{
    int n = 0;
    int s;

    /* page 0: slots 0..31 (control glyphs, never displayed) */
    for (s = 0; s <= 30; s += 2) {
        pair_page[n] = 0;
        pair_slot[n] = (uint8_t)s;
        pair_cp[n] = CP_FREE;
        n++;
    }
    /* page 0: slots 128..255 (high BIOS glyphs, unused by ASCII UI) */
    for (s = 128; s <= 254; s += 2) {
        pair_page[n] = 0;
        pair_slot[n] = (uint8_t)s;
        pair_cp[n] = CP_FREE;
        n++;
    }
    /* page 1: all 256 slots */
    for (s = 0; s <= 254; s += 2) {
        pair_page[n] = 1;
        pair_slot[n] = (uint8_t)s;
        pair_cp[n] = CP_FREE;
        n++;
    }
    cache_ready = 1;
}

const char *tr(const char *en, const char *zh)
{
    return g_lang == LANG_ZH ? zh : en;
}

Lang lang_get(void)
{
    return g_lang;
}

/* ------------------------------------------------------------------ *
 * VGA font plane programming
 * ------------------------------------------------------------------ */

static void font_plane_begin(void)
{
    /*
     * Proven VGA font-plane access sequence (OSDev "Get from VGA RAM
     * directly").  The Graphics Misc register GC06 MUST be reprogrammed:
     * in text mode it defaults to 0x0E (CPU window mapped to the B8000
     * text buffer with odd/even addressing), which makes linear writes to
     * 0xA0000 miss the font plane.  GC06=0x04 maps the window to A0000 and
     * switches odd/even and chain-4 off; SR04=0x06 does the same on the
     * sequencer side.
     */
    outb(0x3CE, 0x05);
    outb(0x3CF, 0x00); /* graphics mode 0, odd/even off */
    outb(0x3CE, 0x06);
    outb(0x3CF, 0x04); /* misc: map A0000-BFFFF, odd/even off, chain-4 off */
    outb(0x3C4, 0x02);
    outb(0x3C5, 0x04); /* sequencer map mask: write plane 2 (font plane) */
    outb(0x3C4, 0x04);
    outb(0x3C5, 0x06); /* memory mode: extended, odd/even off, chain-4 off */
    outb(0x3CE, 0x04);
    outb(0x3CF, 0x02); /* graphics read map select: plane 2 (for readback) */
}

static void font_plane_end(void)
{
    outb(0x3C4, 0x02);
    outb(0x3C5, 0x03); /* sequencer map mask: write planes 0 and 1 */
    outb(0x3C4, 0x04);
    outb(0x3C5, 0x02); /* normal text memory mode */
    outb(0x3CE, 0x04);
    outb(0x3CF, 0x00); /* read map select: plane 0 */
    outb(0x3CE, 0x05);
    outb(0x3CF, 0x10); /* graphics mode: odd/even on */
    outb(0x3CE, 0x06);
    outb(0x3CF, 0x0E); /* misc: restore B8000 text window + odd/even */
}

/* Bochs VBE graphics modes share VRAM with the legacy VGA text-mode font
   plane, so a graphics app wipes the BIOS ASCII font and every cached
   Chinese glyph.  Keep the 96 ASCII cells (slots 32..127, 3 KB) in RAM;
   Chinese glyphs are rebuilt from HZK16 / the embedded table using the
   existing cache's slot assignments. */
#define ASCII_FONT_FIRST   32u
#define ASCII_FONT_COUNT   96u
#define ASCII_FONT_OFFSET  (ASCII_FONT_FIRST * 32u)
#define ASCII_FONT_SIZE    (ASCII_FONT_COUNT * 32u)
static uint8_t ascii_font_shadow[ASCII_FONT_SIZE];
static int ascii_font_ready = 0;

static int glyph_data_index(uint32_t codepoint);

static void font_shadow_capture(void)
{
    font_plane_begin();
    memcpy(ascii_font_shadow,
           (const void *)(0xA0000u + ASCII_FONT_OFFSET),
           sizeof(ascii_font_shadow));
    font_plane_end();
    ascii_font_ready = 1;
}

static int fetch_glyph_bytes(uint32_t codepoint, uint8_t left[16],
                             uint8_t right[16])
{
    int gi;

    if (ime_hzk_glyph(codepoint, left, right) == 0) {
        return 1;
    }
    gi = glyph_data_index(codepoint);
    if (gi >= 0) {
        memcpy(left, lang_glyphs[gi].left, 16);
        memcpy(right, lang_glyphs[gi].right, 16);
        return 1;
    }
    return 0;
}

static void write_font_slot(int page, int slot, const uint8_t rows[16])
{
    uint8_t record[32];
    int i;

    memset(record, 0, sizeof(record));
    for (i = 0; i < 16; i++) {
        record[i] = rows[i];
    }
    /* page 0 -> map 0 at 0x0000, page 1 -> map 4 at 0x2000. */
    memcpy((void *)(0xA0000u + (uint32_t)page * 0x2000u +
                    (uint32_t)slot * 32u),
           record, sizeof(record));
}

static void dac_write_entry(int index, const uint8_t rgb[3])
{
    outb(0x3C8, (uint8_t)index);
    outb(0x3C9, rgb[0]);
    outb(0x3C9, rgb[1]);
    outb(0x3C9, rgb[2]);
}

/* Read one Attribute Controller palette register (0..15).  The AC index
 * and data ports share 0x3C0; the address/data flip-flop is reset by
 * reading Input Status #1 (0x3DA).  The returned byte is the DAC index
 * that the 4-bit attribute value maps to. */
static uint8_t ac_read(uint8_t reg)
{
    inb(0x3DA);              /* reset the AC flip-flop to address state */
    outb(0x3C0, reg);        /* select AC register (bit 5 = 0) */
    return inb(0x3C1);       /* read its DAC index */
}

/* Selecting an AC register clears bit 5, which switches the palette
 * address source off and blanks the video output.  Always re-enable it
 * (0x20 = bit 5 set) before returning to normal output. */
static void ac_video_on(void)
{
    (void)inb(0x3DA);
    outb(0x3C0, 0x20);
}

static void dac_read_entry(int index, uint8_t rgb[3])
{
    outb(0x3C7, (uint8_t)index);
    rgb[0] = inb(0x3C9);
    rgb[1] = inb(0x3C9);
    rgb[2] = inb(0x3C9);
}

/* The BIOS maps attribute values 8..15 through AC[8..15] to the bright
 * DAC entries (typically 56..63), not to DAC 8..15.  When bit 3 is stolen
 * for font-map selection, a page-1 glyph with attribute 0x0F would
 * otherwise come out bright white while page 0 (0x07) is grey.  We save
 * the eight bright DAC targets and copy the colour of AC[a] onto AC[a+8]
 * so both font pages render identically. */
static uint8_t bright_target[8];
static uint8_t bright_saved[8][3];
static int bright_saved_valid = 0;

void lang_font_apply(void)
{
    uint8_t ac_map[16];
    int a;

    if (!cache_ready) {
        build_pair_list();
    }

    for (a = 0; a < 16; a++) {
        ac_map[a] = ac_read((uint8_t)a);
    }
    ac_video_on();
    for (a = 0; a < 8; a++) {
        uint8_t rgb[3];
        bright_target[a] = ac_map[a + 8];
        dac_read_entry(ac_map[a + 8], bright_saved[a]);
        dac_read_entry(ac_map[a], rgb);
        dac_write_entry(ac_map[a + 8], rgb);
    }
    bright_saved_valid = 1;
    lang_font_mode_apply();
}

/* Only the text-cell / font-page mode registers, without touching the DAC
   palette.  A graphics app that restored plain VGA text registers resets
   SR03 to 0; calling this after it returns puts the Chinese font pages back
   in place without disturbing the saved palette. */
void lang_font_mode_apply(void)
{
    /* Character Map Select (SR03):
     *   A field (bits 0,1,4) = 000 -> map 0 when attr bit 3 is clear
     *   B field (bits 2,3,5) = 100 -> map 4 when attr bit 3 is set
     * 0x20 sets only B's high bit (bit 5). */
    outb(0x3C4, 0x03);
    outb(0x3C5, 0x20);

    /* 8-dot mode (SR01 bit0=1): each text cell is 8 px wide with no 9th
     * spacing column, so a 16x16 Hanzi written into two adjacent slots is
     * rendered as one continuous glyph instead of being split at the seam.
     * Match it with the 25.175 MHz pixel clock so real monitors stay centered.
     * Hyper-V's legacy VGA goes black if the Misc Output clock bits change,
     * so keep its pixel clock as-is there. */
    outb(0x3C4, 0x01);
    outb(0x3C5, inb(0x3C5) | 0x01);
    if (!vga_is_hyperv()) {
        outb(0x3C2, (uint8_t)((inb(0x3CC) & ~0x0Cu) | 0x03u));
    }
}

/* Called after a VBE graphics mode has restored text registers: the
   graphics framebuffer aliased the legacy VRAM window and destroyed the
   font bitmaps.  Copy the BIOS ASCII cells back and rebuild every cached
   Chinese glyph in its original slot pair. */
void lang_restore_after_gfx(void)
{
    int i;

    font_plane_begin();
    if (ascii_font_ready) {
        memcpy((void *)(0xA0000u + ASCII_FONT_OFFSET),
               ascii_font_shadow, sizeof(ascii_font_shadow));
    }
    if (cache_ready) {
        for (i = 0; i < PAIR_COUNT; i++) {
            uint8_t left[16];
            uint8_t right[16];

            if (pair_cp[i] == CP_FREE) {
                continue;
            }
            if (fetch_glyph_bytes(pair_cp[i], left, right)) {
                write_font_slot(pair_page[i], pair_slot[i], left);
                write_font_slot(pair_page[i], pair_slot[i] + 1, right);
            }
        }
    }
    font_plane_end();
    if (g_lang == LANG_ZH) {
        lang_font_mode_apply();
    }
}

void lang_font_restore(void)
{
    int a;

    /* A = B = map 0: attribute bit 3 is foreground intensity again. */
    outb(0x3C4, 0x03);
    outb(0x3C5, 0x00);

    /* Keep the 8-dot / 25.175 MHz text mode selected by vga_init().  Going
       back to 9-dot cells here made the screen jump from 640 to 720 pixels
       and reintroduced the horizontal shift on real monitors after an
       EN -> ZH -> EN switch. */

    if (bright_saved_valid) {
        for (a = 0; a < 8; a++) {
            dac_write_entry(bright_target[a], bright_saved[a]);
        }
        bright_saved_valid = 0;
    }
}

/* ------------------------------------------------------------------ *
 * glyph cache
 * ------------------------------------------------------------------ */

static int find_loaded(uint32_t codepoint)
{
    int i;

    for (i = 0; i < PAIR_COUNT; i++) {
        if (pair_cp[i] == (uint16_t)codepoint) {
            return i;
        }
    }
    return -1;
}

static int glyph_data_index(uint32_t codepoint)
{
    int i;

    for (i = 0; i < lang_glyph_count; i++) {
        if ((uint32_t)lang_glyphs[i].cp == codepoint) {
            return i;
        }
    }
    return -1;
}

/* True when either slot of this pair is still referenced by a cell. */
static int pair_used_on_screen(int page, int slot)
{
    volatile uint16_t *screen = (volatile uint16_t *)0xB8000;
    int i;

    for (i = 0; i < 80 * 25; i++) {
        uint16_t cell = screen[i];
        int attr = cell >> 8;
        int code = cell & 0xFF;
        int cell_page = (attr & 0x08) ? 1 : 0;

        if (cell_page == page && (code == slot || code == slot + 1)) {
            return 1;
        }
    }
    return 0;
}

int lang_hanzi_slot(uint32_t codepoint, int *page, int *slot)
{
    int idx;
    uint8_t left[16];
    uint8_t right[16];
    int have_glyph = 0;

    if (!cache_ready) {
        build_pair_list();
    }

    idx = find_loaded(codepoint);
    if (idx >= 0) {
        *page = pair_page[idx];
        *slot = pair_slot[idx];
        return 0;
    }

    /* Prefer the standard HZK16 dot matrix (correct 16x16 cell metrics);
     * fall back to the embedded UI glyph table when the data files are
     * absent (e.g. an older disk image). */
    if (ime_hzk_glyph(codepoint, left, right) == 0) {
        have_glyph = 1;
    } else {
        int gi = glyph_data_index(codepoint);

        if (gi >= 0) {
            memcpy(left, lang_glyphs[gi].left, sizeof(left));
            memcpy(right, lang_glyphs[gi].right, sizeof(right));
            have_glyph = 1;
        }
    }
    if (!have_glyph) {
        return -1;
    }

    {
        int pair = -1;
        int i;

        for (i = 0; i < PAIR_COUNT; i++) {
            if (pair_cp[i] == CP_FREE) {
                pair = i;
                break;
            }
        }
        if (pair < 0) {
            /* Cache full: evict a pair that is not on screen. */
            for (i = 0; i < PAIR_COUNT; i++) {
                if (pair_cp[i] != CP_FREE &&
                    !pair_used_on_screen(pair_page[i], pair_slot[i])) {
                    pair = i;
                    break;
                }
            }
        }
        if (pair < 0) {
            return -1;
        }

        font_plane_begin();
        write_font_slot(pair_page[pair], pair_slot[pair], left);
        write_font_slot(pair_page[pair], pair_slot[pair] + 1, right);
        font_plane_end();

        pair_cp[pair] = (uint16_t)codepoint;
        *page = pair_page[pair];
        *slot = pair_slot[pair];
        return 0;
    }
}

/* ------------------------------------------------------------------ *
 * persistence: C:\LANG.CFG contains "zh\n" or "en\n"
 * ------------------------------------------------------------------ */

void lang_init(void)
{
    char buffer[16];
    uint32_t bytes_read = 0;

    g_lang = LANG_EN;
    /* Capture the BIOS 8x16 font before any graphics mode can clobber the
       shared VGA VRAM. */
    font_shadow_capture();
    if (fat_current() != 0 &&
        fat_read_file(fat_current()->current_directory, "LANG.CFG",
                     buffer, sizeof(buffer) - 1, &bytes_read) == 0 &&
        bytes_read > 0) {
        if (buffer[0] == 'z' || buffer[0] == 'Z') {
            g_lang = LANG_ZH;
        }
    }

    if (g_lang == LANG_ZH) {
        lang_font_apply();
    }
}

void lang_set(Lang lang)
{
    g_lang = lang;

    if (lang == LANG_ZH) {
        lang_font_apply();
    } else {
        lang_font_restore();
    }

    fat_write_file(fat_current()->current_directory, "LANG.CFG",
                    lang == LANG_ZH ? "zh\n" : "en\n", 3);
}
