#include "vga.h"
#include "ports.h"
#include "serial.h"
#include "lang.h"

static volatile uint16_t *const vga_buffer = (volatile uint16_t *)0xB8000;
static int vga_row;
static int vga_col;
static uint8_t vga_color = 0x07;

/* UTF-8 decoder state for the streaming vga_putc() path. */
static uint8_t utf8_need;
static uint32_t utf8_cp;

/*
 * In Chinese mode attribute bit 3 selects the second font map instead of
 * foreground intensity.  ASCII glyphs live in map 0, so every ASCII cell
 * must keep bit 3 clear.  The Chinese glyph path sets bit 3 explicitly per
 * page and must NOT go through this helper.
 */
static uint8_t vga_ascii_attr(uint8_t attr)
{
    if (lang_get() == LANG_ZH) {
        attr &= (uint8_t)~0x08u;
    }
    return attr;
}

static void vga_update_cursor(void)
{
    uint16_t position = (uint16_t)(vga_row * VGA_WIDTH + vga_col);
    outb(0x3D4, 0x0F);
    outb(0x3D5, (uint8_t)(position & 0xFF));
    outb(0x3D4, 0x0E);
    outb(0x3D5, (uint8_t)((position >> 8) & 0xFF));
}

static void vga_scroll(void)
{
    for (int row = 1; row < VGA_HEIGHT; row++) {
        for (int col = 0; col < VGA_WIDTH; col++) {
            vga_buffer[(row - 1) * VGA_WIDTH + col] =
                vga_buffer[row * VGA_WIDTH + col];
        }
    }

    for (int col = 0; col < VGA_WIDTH; col++) {
        vga_buffer[(VGA_HEIGHT - 1) * VGA_WIDTH + col] =
            (uint16_t)(vga_ascii_attr(vga_color) << 8) | ' ';
    }
    vga_row = VGA_HEIGHT - 1;
    vga_col = 0;
}

/*
 * Hyper-V's legacy virtual VGA does not render the 8-dot / 25 MHz text mode
 * (the screen stays black), so keep BIOS 9-dot mode there.  Real hardware
 * and QEMU keep the 8-dot fix that prevents Chinese glyphs from splitting
 * and keeps the display centred.
 */
int vga_is_hyperv(void)
{
    uint32_t eax, ebx, ecx, edx;

    eax = 1;
    __asm__ volatile("cpuid" : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx));
    if ((ecx & (1u << 31)) == 0) {
        return 0;
    }
    eax = 0x40000000u;
    __asm__ volatile("cpuid" : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx));
    return ebx == 0x7263694Du && ecx == 0x666F736Fu &&
           edx == 0x76482074u;
}

void vga_init(void)
{
    /*
     * 8 dots per character cell.  The BIOS leaves the VGA in 9-dot mode,
     * which pads every 8-pixel-wide cell with one blank column; a hanzi
     * spans two cells, so it picks up two of them and shows a thin gap
     * down its middle.
     *
     * Switching from 9-dot to 8-dot also changes the horizontal character
     * rate.  The pixel clock must go from 28.322 MHz down to 25.175 MHz
     * (Misc Output clock-select bits 3..2 = 00), otherwise real monitors
     * receive a shorter line than expected and shift the whole picture left.
     * Hyper-V's legacy VGA goes black if the Misc Output clock bits are
     * changed, so only switch the character width there.
     */
    if (!vga_is_hyperv()) {
        uint8_t misc = inb(0x3CC);
        misc &= (uint8_t)~0x0Cu;
        misc |= 0x03u;   /* colour CRT addressing (0x3D4/0x3D5) + RAM enable */
        outb(0x3C2, misc);
    }
    outb(0x3C4, 0x01);
    outb(0x3C5, 0x01);

    vga_row = 0;
    vga_col = 0;
    vga_color = 0x07;
    utf8_need = 0;
    vga_clear();
}

void vga_clear(void)
{
    for (int row = 0; row < VGA_HEIGHT; row++) {
        for (int col = 0; col < VGA_WIDTH; col++) {
            vga_buffer[row * VGA_WIDTH + col] =
                (uint16_t)(vga_ascii_attr(vga_color) << 8) | ' ';
        }
    }
    vga_row = 0;
    vga_col = 0;
    utf8_need = 0;
    vga_update_cursor();
}

void vga_set_color(uint8_t color)
{
    vga_color = color;
}

/*
 * Draw one decoded codepoint at the current cursor and advance.  Chinese
 * glyphs occupy two text cells (two 8x16 font slots).  Unknown codepoints
 * fall back to '?'.
 */
static void vga_render_codepoint(uint32_t cp)
{
    int page;
    int slot;

    if (lang_hanzi_slot(cp, &page, &slot) == 0) {
        uint8_t attr = vga_color;

        if (vga_col + 2 > VGA_WIDTH) {
            vga_row++;
            vga_col = 0;
            if (vga_row >= VGA_HEIGHT) {
                vga_scroll();
            }
        }

        /* Attribute bit 3 selects font page 1; clear it for page 0. */
        if (page == 1) {
            attr |= 0x08;
        } else {
            attr &= (uint8_t)~0x08;
        }

        vga_buffer[vga_row * VGA_WIDTH + vga_col] =
            (uint16_t)(attr << 8) | (uint16_t)slot;
        vga_buffer[vga_row * VGA_WIDTH + vga_col + 1] =
            (uint16_t)(attr << 8) | (uint16_t)(slot + 1);
        vga_col += 2;
        if (vga_col >= VGA_WIDTH) {
            vga_col = 0;
            vga_row++;
        }
    } else {
        vga_buffer[vga_row * VGA_WIDTH + vga_col] =
            (uint16_t)(vga_ascii_attr(vga_color) << 8) | '?';
        vga_col++;
        if (vga_col >= VGA_WIDTH) {
            vga_col = 0;
            vga_row++;
        }
    }
}

/*
 * Output capture.
 *
 * Pipes and "for /f ('command')" need to read what a command printed instead of
 * seeing it on screen.  While capture is on, every write is appended to a RAM
 * buffer and the screen/serial mirror is skipped; turning it off returns the
 * number of bytes captured.  One capture at a time is enough because the shell
 * is single threaded.
 */
static char *cap_buf;
static uint32_t cap_cap;
static uint32_t cap_len;
static int cap_on;

void vga_capture_begin(char *buffer, uint32_t capacity)
{
    cap_buf = buffer;
    cap_cap = capacity > 0 ? capacity - 1 : 0;
    cap_len = 0;
    cap_on = 1;
    if (cap_buf != 0 && cap_cap > 0) {
        cap_buf[0] = '\0';
    }
}

uint32_t vga_capture_end(void)
{
    cap_on = 0;
    if (cap_buf != 0 && cap_cap > 0) {
        cap_buf[cap_len] = '\0';
    }
    return cap_len;
}

static void cap_append(const char *s)
{
    while (*s != '\0' && cap_len < cap_cap) {
        cap_buf[cap_len++] = *s++;
    }
    if (cap_buf != 0 && cap_cap > 0) {
        cap_buf[cap_len] = '\0';
    }
}

int vga_capturing(void)
{
    return cap_on;
}

void vga_putc(char c)
{
    uint8_t b = (uint8_t)c;

    if (cap_on) {
        char one[2];
        one[0] = c;
        one[1] = '\0';
        cap_append(one);
        return;
    }

    /*
     * Mirror the screen to COM1 so the shell can be driven and checked
     * headlessly (QEMU -serial file:log).  Every raw byte is mirrored,
     * including the UTF-8 continuation bytes.
     */
    if (c == '\n') {
        serial_putc('\r');
    }
    serial_putc(c);

    if (utf8_need != 0) {
        if ((b & 0xC0) == 0x80) {
            utf8_cp = (utf8_cp << 6) | (b & 0x3F);
            utf8_need--;
            if (utf8_need == 0) {
                vga_render_codepoint(utf8_cp);
            }
            if (vga_row >= VGA_HEIGHT) {
                vga_scroll();
            }
            vga_update_cursor();
            return;
        }
        /* Malformed sequence: drop it and reprocess this byte. */
        utf8_need = 0;
    }

    if (b < 0x80) {
        if (c == '\n') {
            vga_row++;
            vga_col = 0;
        } else if (c == '\r') {
            vga_col = 0;
        } else if (c == '\b') {
            if (vga_col > 0) {
                vga_col--;
                vga_buffer[vga_row * VGA_WIDTH + vga_col] =
                    (uint16_t)(vga_ascii_attr(vga_color) << 8) | ' ';
            }
        } else {
            vga_buffer[vga_row * VGA_WIDTH + vga_col] =
                (uint16_t)(vga_ascii_attr(vga_color) << 8) | (uint8_t)c;
            vga_col++;
            if (vga_col >= VGA_WIDTH) {
                vga_col = 0;
                vga_row++;
            }
        }
    } else if ((b & 0xE0) == 0xC0) {
        utf8_cp = b & 0x1F;
        utf8_need = 1;
    } else if ((b & 0xF0) == 0xE0) {
        utf8_cp = b & 0x0F;
        utf8_need = 2;
    } else if ((b & 0xF8) == 0xF0) {
        utf8_cp = b & 0x07;
        utf8_need = 3;
    } else {
        vga_render_codepoint(0xFFFD);
    }

    if (vga_row >= VGA_HEIGHT) {
        vga_scroll();
    }
    vga_update_cursor();
}

void vga_write(const char *s)
{
    if (cap_on) {
        cap_append(s);
        return;
    }
    while (*s != '\0') {
        vga_putc(*s++);
    }
}

void vga_writeln(const char *s)
{
    vga_write(s);
    vga_putc('\n');
}

void vga_set_cursor(int row, int col)
{
    if (row < 0) {
        row = 0;
    }
    if (row >= VGA_HEIGHT) {
        row = VGA_HEIGHT - 1;
    }
    if (col < 0) {
        col = 0;
    }
    if (col >= VGA_WIDTH) {
        col = VGA_WIDTH - 1;
    }

    vga_row = row;
    vga_col = col;
    vga_update_cursor();
}

void vga_get_cursor(int *row, int *col)
{
    if (row != 0) {
        *row = vga_row;
    }
    if (col != 0) {
        *col = vga_col;
    }
}

/*
 * Reserve the last text row (24) for the IME candidate bar.  When the shell
 * prompt is sitting on row 24, scroll rows 0..23 up by one and move the
 * cursor to row 23; row 24 itself is left untouched for the bar.
 */
void vga_ime_prepare_bar(void)
{
    int row;
    int col;

    if (vga_row < VGA_HEIGHT - 1) {
        return;
    }

    for (row = 1; row < VGA_HEIGHT - 1; row++) {
        for (col = 0; col < VGA_WIDTH; col++) {
            vga_buffer[(row - 1) * VGA_WIDTH + col] =
                vga_buffer[row * VGA_WIDTH + col];
        }
    }
    for (col = 0; col < VGA_WIDTH; col++) {
        vga_buffer[(VGA_HEIGHT - 2) * VGA_WIDTH + col] =
            (uint16_t)(vga_ascii_attr(vga_color) << 8) | ' ';
    }
    vga_row = VGA_HEIGHT - 2;
    vga_col = 0;
    vga_update_cursor();
}

/* Write a complete VGA text cell without touching its attribute.  Needed
   when saving/restoring a cell under the software mouse pointer: Chinese
   glyph cells encode the font page in attribute bit 3, and normal
   vga_put_char_at() intentionally clears that bit for ASCII-only callers. */
void vga_write_cell_raw(int row, int col, uint16_t cell)
{
    if (row < 0 || row >= VGA_HEIGHT || col < 0 || col >= VGA_WIDTH) {
        return;
    }
    vga_buffer[row * VGA_WIDTH + col] = cell;
}

void vga_put_char_at(int row, int col, char c, uint8_t color)
{
    if (row < 0 || row >= VGA_HEIGHT || col < 0 || col >= VGA_WIDTH) {
        return;
    }
    /* Raw cell writes only carry ASCII / blank cells here, so make sure
     * attribute bit 3 does not silently select the Chinese font map
     * (that would paint random half-glyphs over spaces and borders). */
    vga_buffer[row * VGA_WIDTH + col] =
        (uint16_t)(vga_ascii_attr(color) << 8) | (uint8_t)c;
}

void vga_draw_string(int row, int col, const char *s, uint8_t color)
{
    uint8_t need = 0;
    uint32_t cp = 0;

    if (row < 0 || row >= VGA_HEIGHT) {
        return;
    }

    while (*s != '\0') {
        uint8_t b = (uint8_t)*s++;

        if (need != 0) {
            if ((b & 0xC0) == 0x80) {
                cp = (cp << 6) | (b & 0x3F);
                need--;
                if (need == 0) {
                    int page;
                    int slot;

                    if (lang_hanzi_slot(cp, &page, &slot) == 0) {
                        uint8_t attr = color;

                        if (page == 1) {
                            attr |= 0x08;
                        } else {
                            attr &= (uint8_t)~0x08;
                        }
                        if (col >= 0 && col < VGA_WIDTH) {
                            vga_buffer[row * VGA_WIDTH + col] =
                                (uint16_t)(attr << 8) | (uint16_t)slot;
                        }
                        if (col + 1 >= 0 && col + 1 < VGA_WIDTH) {
                            vga_buffer[row * VGA_WIDTH + col + 1] =
                                (uint16_t)(attr << 8) | (uint16_t)(slot + 1);
                        }
                        col += 2;
                    } else {
                        if (col >= 0 && col < VGA_WIDTH) {
                            vga_buffer[row * VGA_WIDTH + col] =
                                (uint16_t)(vga_ascii_attr(color) << 8) | '?';
                        }
                        col++;
                    }
                }
            } else {
                need = 0;
            }
            continue;
        }

        if (b < 0x80) {
            if (col >= 0 && col < VGA_WIDTH) {
                vga_buffer[row * VGA_WIDTH + col] =
                    (uint16_t)(vga_ascii_attr(color) << 8) | b;
            }
            col++;
        } else if ((b & 0xE0) == 0xC0) {
            cp = b & 0x1F;
            need = 1;
        } else if ((b & 0xF0) == 0xE0) {
            cp = b & 0x0F;
            need = 2;
        } else if ((b & 0xF8) == 0xF0) {
            cp = b & 0x07;
            need = 3;
        } else {
            if (col >= 0 && col < VGA_WIDTH) {
                vga_buffer[row * VGA_WIDTH + col] =
                    (uint16_t)(vga_ascii_attr(color) << 8) | '?';
            }
            col++;
        }
    }
}

void vga_fill_rect(int row, int col, int height, int width,
                   char c, uint8_t color)
{
    for (int r = 0; r < height; r++) {
        for (int c_index = 0; c_index < width; c_index++) {
            vga_put_char_at(row + r, col + c_index, c, color);
        }
    }
}

uint16_t vga_read_cell(int row, int col)
{
    if (row < 0 || row >= VGA_HEIGHT || col < 0 || col >= VGA_WIDTH) {
        return 0;
    }
    return vga_buffer[row * VGA_WIDTH + col];
}
