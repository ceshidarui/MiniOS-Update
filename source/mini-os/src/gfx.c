#include "gfx.h"
#include "lang.h"
#include "fat12.h"
#include "string.h"
#include "vga.h"
#include "ports.h"
#include "pci.h"

/*
 * Linear-framebuffer graphics through the Bochs/QEMU VBE extensions
 * (I/O ports 0x1CE/0x1CF).  No BIOS call is involved, so the mode switch is
 * a handful of port writes and drawing is a plain memory write afterwards.
 */

#define DISPI_ID        0x00
#define DISPI_XRES      0x01
#define DISPI_YRES      0x02
#define DISPI_BPP       0x03
#define DISPI_ENABLE    0x04
#define DISPI_VWIDTH    0x06

#define TEXT_BUFFER     0xB8000u
#define TEXT_COLS       80
#define TEXT_ROWS       25

static uint32_t fb_base;
static uint32_t fb_pitch;
static int scr_w;
static int scr_h;
static int scr_bpp;
static int in_gfx;

static uint8_t text_backup[4000];
static uint16_t saved_cursor;

static void dispi_write(uint16_t index, uint16_t value)
{
    outw(0x1CE, index);
    outw(0x1CF, value);
}

static uint16_t dispi_read(uint16_t index)
{
    outw(0x1CE, index);
    return inw(0x1CF);
}

/* First VGA-class device on bus 0. */
static int find_vga(uint8_t *out_bus, uint8_t *out_dev, uint8_t *out_func)
{
    int dev;

    for (dev = 0; dev < 32; dev++) {
        uint32_t id = pci_read32(0, (uint8_t)dev, 0, 0x00);

        if (id == 0xFFFFFFFFu) {
            continue;
        }
        if (((id >> 16) & 0xFFFFu) == PCI_VENDOR_INVALID) {
            continue;
        }
        if ((pci_read32(0, (uint8_t)dev, 0, 0x08) >> 24) == 0x03u) {
            *out_bus = 0;
            *out_dev = (uint8_t)dev;
            *out_func = 0;
            return 0;
        }
    }
    return -1;
}

static uint16_t dispi_id(void)
{
    return dispi_read(DISPI_ID);
}

int gfx_available(void)
{
    uint8_t bus;
    uint8_t dev;
    uint8_t func;
    uint16_t id;

    if (find_vga(&bus, &dev, &func) != 0) {
        return 0;
    }
    id = dispi_id();
    if (id < 0xB0C0u || id > 0xB0C5u) {
        return 0;
    }
    return 1;
}

int gfx_set_mode(int max_width, int max_height)
{
    uint8_t bus;
    uint8_t dev;
    uint8_t func;
    uint16_t vwidth;

    if (max_width <= 0 || max_height <= 0) {
        return -1;
    }
    if (find_vga(&bus, &dev, &func) != 0) {
        return -1;
    }
    if (dispi_id() < 0xB0C0u || dispi_id() > 0xB0C5u) {
        return -1;
    }

    memcpy(text_backup, (const void *)TEXT_BUFFER, sizeof(text_backup));
    outb(0x3D4, 0x0E);
    saved_cursor = (uint16_t)((uint16_t)inb(0x3D5) << 8);
    outb(0x3D4, 0x0F);
    saved_cursor |= inb(0x3D5);

    dispi_write(DISPI_ENABLE, 0x0000u);
    dispi_write(DISPI_XRES, (uint16_t)max_width);
    dispi_write(DISPI_YRES, (uint16_t)max_height);
    dispi_write(DISPI_BPP, 32);
    dispi_write(DISPI_ENABLE, 0x0041u);   /* enabled + linear framebuffer */

    vwidth = dispi_read(DISPI_VWIDTH);
    if (vwidth == 0) {
        vwidth = (uint16_t)max_width;
    }

    pci_enable_device(bus, dev, func);
    fb_base = pci_read_bar(bus, dev, func, 0);
    if (fb_base == 0) {
        dispi_write(DISPI_ENABLE, 0x0000u);
        return -1;
    }

    fb_pitch = (uint32_t)vwidth * 4u;
    scr_w = max_width;
    scr_h = max_height;
    scr_bpp = 32;
    in_gfx = 1;
    return 0;
}

/* Standard 80x25 text mode register set: the VBE mode has to be left by
   reprogramming the VGA itself, not just by clearing the DISPI enable bit. */
static void vga_text_registers(void)
{
    /* seq[1] = 0x01 keeps 8 dots per cell, same reason as vga_init(). */
    static const uint8_t seq[5] = {0x03, 0x01, 0x03, 0x00, 0x02};
    static const uint8_t crtc[25] = {
        0x5F, 0x4F, 0x50, 0x82, 0x55, 0x81, 0xBF, 0x1F,
        0x00, 0x4F, 0x0D, 0x0E, 0x00, 0x00, 0x00, 0x00,
        0x9C, 0x8E, 0x8F, 0x28, 0x1F, 0x96, 0xB9, 0xA3,
        0xFF
    };
    static const uint8_t gdc[9] = {0x00, 0x00, 0x00, 0x00, 0x00,
                                   0x10, 0x0E, 0x00, 0xFF};
    static const uint8_t atc[21] = {
        0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x14, 0x07,
        0x38, 0x39, 0x3A, 0x3B, 0x3C, 0x3D, 0x3E, 0x3F,
        0x0C, 0x00, 0x0F, 0x08, 0x00
    };
    int i;

    if (!vga_is_hyperv()) {
        /* 8-dot cells need the 25.175 MHz pixel clock (misc clock bits 00),
           matching vga_init(); 28.322 MHz would shift the picture left. */
        outb(0x3C2, 0x63);
    }
    for (i = 0; i < 5; i++) {
        outb(0x3C4, (uint8_t)i);
        outb(0x3C5, seq[i]);
    }
    outb(0x3D4, 0x11);
    outb(0x3D5, 0x0E);
    for (i = 0; i < 25; i++) {
        outb(0x3D4, (uint8_t)i);
        outb(0x3D5, crtc[i]);
    }
    for (i = 0; i < 9; i++) {
        outb(0x3CE, (uint8_t)i);
        outb(0x3CF, gdc[i]);
    }
    (void)inb(0x3DA);
    for (i = 0; i < 21; i++) {
        outb(0x3C0, (uint8_t)i);
        outb(0x3C0, atc[i]);
    }
    outb(0x3C0, 0x20);
}

void gfx_restore_text(void)
{
    if (!in_gfx) {
        return;
    }
    dispi_write(DISPI_ENABLE, 0x0000u);
    vga_text_registers();
    in_gfx = 0;

    memcpy((void *)TEXT_BUFFER, text_backup, sizeof(text_backup));
    outb(0x3D4, 0x0E);
    outb(0x3D5, (uint8_t)(saved_cursor >> 8));
    outb(0x3D4, 0x0F);
    outb(0x3D5, (uint8_t)(saved_cursor & 0xFF));
    lang_restore_after_gfx();
}

int gfx_width(void)
{
    return scr_w;
}

int gfx_height(void)
{
    return scr_h;
}

int gfx_bpp(void)
{
    return scr_bpp;
}

void gfx_pixel(int x, int y, uint32_t colour)
{
    uint8_t *row;

    if (!in_gfx || x < 0 || y < 0 || x >= scr_w || y >= scr_h) {
        return;
    }
    row = (uint8_t *)(fb_base + (uint32_t)y * fb_pitch);
    if (scr_bpp == 32) {
        ((volatile uint32_t *)row)[x] = colour;
    } else if (scr_bpp == 24) {
        uint8_t *p = row + x * 3u;

        p[0] = (uint8_t)(colour & 0xFF);
        p[1] = (uint8_t)((colour >> 8) & 0xFF);
        p[2] = (uint8_t)((colour >> 16) & 0xFF);
    }
}

/* Fill the visible area with one colour (BMP viewer background). */
void gfx_clear(uint32_t colour)
{
    int y;
    int x;

    if (!in_gfx) {
        return;
    }
    for (y = 0; y < scr_h; y++) {
        uint8_t *row = (uint8_t *)(fb_base + (uint32_t)y * fb_pitch);

        if (scr_bpp == 32) {
            volatile uint32_t *p = (volatile uint32_t *)row;

            for (x = 0; x < scr_w; x++) {
                p[x] = colour;
            }
        } else if (scr_bpp == 24) {
            for (x = 0; x < scr_w; x++) {
                uint8_t *q = row + x * 3u;

                q[0] = (uint8_t)(colour & 0xFF);
                q[1] = (uint8_t)((colour >> 8) & 0xFF);
                q[2] = (uint8_t)((colour >> 16) & 0xFF);
            }
        }
    }
}

/* ------------------------------------------------------------------ *
 * BMP (uncompressed, 24 or 32 bpp)
 * ------------------------------------------------------------------ */

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

typedef struct {
    uint32_t dir;
    const char *name;
    uint32_t size;
} BmpFile;

static uint8_t row_a[4096];

/* Forward-only reader: the viewer walks source pixels left to right, so a
   small sliding window keeps ATA traffic down. */
typedef struct {
    BmpFile *file;
    uint32_t window_base;
    uint32_t window_len;
    uint8_t *window;
} RowStream;

static uint8_t *stream_at(RowStream *s, uint32_t offset, uint32_t need)
{
    if (offset < s->window_base || offset + need > s->window_base + s->window_len) {
        uint32_t len = 4096u;

        if (offset + len > s->file->size) {
            len = s->file->size - offset;
        }

        if (fat_read_file_at(s->file->dir, s->file->name, offset,
                             s->window, len) != 0) {
            return 0;
        }
        s->window_base = offset;
        s->window_len = len;
    }
    return s->window + (offset - s->window_base);
}

int gfx_show_bmp(const char *filename)
{
    uint8_t header[54];
    uint32_t pixel_offset;
    uint32_t width;
    uint32_t height;
    uint16_t bpp;
    uint32_t compression;
    uint32_t row_bytes;
    int top_down;
    int dst_w;
    int dst_h;
    int off_x;
    int off_y;
    RowStream stream;
    BmpFile file;

    file.dir = fat_current()->current_directory;
    file.name = filename;

    if (fat_read_file_at(file.dir, filename, 0, header, sizeof(header)) != 0) {
        return -1;
    }
    if (header[0] != 'B' || header[1] != 'M') {
        return 1;
    }
    pixel_offset = le32(header + 10);
    width = le32(header + 18);
    height = le32(header + 22);
    bpp = le16(header + 28);
    compression = le32(header + 30);

    if (compression != 0 || (bpp != 24 && bpp != 32) ||
        width == 0 || height == 0 || width > 12000u) {
        return 1;
    }
    top_down = (height & 0x80000000u) != 0;
    if (top_down) {
        height = (uint32_t)(-(int32_t)height);
    }
    file.size = pixel_offset + width * height * (bpp / 8u);
    row_bytes = (width * (bpp / 8u) + 3u) & ~3u;

    /* Fit inside the screen, keeping the aspect ratio. */
    dst_w = scr_w;
    dst_h = (int)((uint32_t)height * (uint32_t)scr_w / width);
    if (dst_h > scr_h) {
        dst_h = scr_h;
        dst_w = (int)((uint32_t)width * (uint32_t)scr_h / height);
    }
    if (dst_w < 1) {
        dst_w = 1;
    }
    if (dst_h < 1) {
        dst_h = 1;
    }
    off_x = (scr_w - dst_w) / 2;
    off_y = (scr_h - dst_h) / 2;

    gfx_clear(0x00000000);

    stream.file = &file;
    stream.window_base = 0;
    stream.window_len = 0;
    stream.window = row_a;

    for (int y = 0; y < dst_h; y++) {
        uint32_t src_y = (uint32_t)y * height / (uint32_t)dst_h;
        uint32_t file_y = top_down ? src_y : (height - 1u - src_y);
        uint32_t base = pixel_offset + file_y * row_bytes;
        uint32_t last_src_x = 0xFFFFFFFFu;

        for (int x = 0; x < dst_w; x++) {
            uint32_t src_x = (uint32_t)x * width / (uint32_t)dst_w;
            uint32_t at;
            uint8_t *px;
            uint32_t colour;

            if (src_x != last_src_x) {
                last_src_x = src_x;
            } else {
                /* Same source pixel as the previous one: reuse the colour. */
            }
            at = base + src_x * (bpp / 8u);
            px = stream_at(&stream, at, bpp / 8u);
            if (px == 0) {
                continue;
            }
            if (bpp == 32) {
                colour = (uint32_t)px[0] | ((uint32_t)px[1] << 8) |
                         ((uint32_t)px[2] << 16);
            } else {
                colour = (uint32_t)px[0] | ((uint32_t)px[1] << 8) |
                         ((uint32_t)px[2] << 16);
            }
            gfx_pixel(off_x + x, off_y + y, colour);
        }
    }
    return 0;
}
