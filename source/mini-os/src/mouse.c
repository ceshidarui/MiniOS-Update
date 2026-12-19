#include "mouse.h"
#include "ports.h"
#include "vga.h"

/* 8042 keyboard controller ports */
#define MOUSE_DATA_PORT   0x60
#define MOUSE_CMD_PORT    0x64

/* Status register bits */
#define STS_OBF           0x01   /* output buffer full */
#define STS_IBF           0x02   /* input buffer full */
#define STS_AUX           0x20   /* output buffer holds mouse (AUX) data */

/* 8042 commands */
#define CMD_DISABLE_AUX   0xA7
#define CMD_ENABLE_AUX    0xA8
#define CMD_READ_CONFIG   0x20
#define CMD_WRITE_CONFIG  0x60
#define CMD_WRITE_AUX     0xD4   /* next data byte goes to the mouse */

/* PS/2 mouse commands */
#define MOUSE_CMD_SET_DEFAULTS   0xF6
#define MOUSE_CMD_ENABLE_REPORT  0xF4

/* One VGA text cell is 8x16 pixels. Accumulate counts until a full cell. */
#define CELL_W            8
#define CELL_H            16

/* Text-mode software pointer: solid block (CP437 0xDB), bright white. */
#define POINTER_CHAR      0xDB
#define POINTER_COLOR     0x0F

static int ready;
static int pointer_enabled;

static int mx = 40;
static int my = 12;
static int acc_x;
static int acc_y;

/* 3-byte packet state machine */
static int state;          /* 0 = waiting byte0, 1 = byte1, 2 = byte2 */
static uint8_t byte0;
static int pending_dx;
static int overflow_x;
static int overflow_y;
static int left_prev;
static int click_pending;
static int click_row;
static int click_col;
static int right_prev;
static int right_pending;
static int right_row;
static int right_col;

/* Software pointer cell save/restore */
static int drawn;
static int drawn_row;
static int drawn_col;
static uint16_t saved_cell;

static void wait_ibf(void)
{
    for (int i = 0; i < 200000; i++) {
        if ((inb(MOUSE_CMD_PORT) & STS_IBF) == 0) {
            return;
        }
    }
}

static int wait_obf(void)
{
    for (int i = 0; i < 200000; i++) {
        if (inb(MOUSE_CMD_PORT) & STS_OBF) {
            return 0;
        }
    }
    return -1;
}

static void drain_output(void)
{
    for (int i = 0; i < 128; i++) {
        if ((inb(MOUSE_CMD_PORT) & STS_OBF) == 0) {
            break;
        }
        (void)inb(MOUSE_DATA_PORT);
    }
}

/* Send one command byte to the auxiliary (mouse) device. */
static void send_to_mouse(uint8_t byte)
{
    wait_ibf();
    outb(MOUSE_CMD_PORT, CMD_WRITE_AUX);
    wait_ibf();
    outb(MOUSE_DATA_PORT, byte);
}

static int read_ack(void)
{
    if (wait_obf() != 0) {
        return -1;
    }
    (void)inb(MOUSE_DATA_PORT);
    return 0;
}

int mouse_init(void)
{
    uint8_t cfg;

    ready = 0;
    pointer_enabled = 0;
    state = 0;
    byte0 = 0;
    pending_dx = 0;
    overflow_x = 0;
    overflow_y = 0;
    left_prev = 0;
    click_pending = 0;
    right_prev = 0;
    right_pending = 0;
    drawn = 0;
    mx = 40;
    my = 12;
    acc_x = 0;
    acc_y = 0;

    /* Disable the auxiliary device while configuring the controller. */
    wait_ibf();
    outb(MOUSE_CMD_PORT, CMD_DISABLE_AUX);
    drain_output();

    /* Read the 8042 configuration byte. */
    wait_ibf();
    outb(MOUSE_CMD_PORT, CMD_READ_CONFIG);
    if (wait_obf() != 0) {
        return -1;
    }
    cfg = inb(MOUSE_DATA_PORT);

    /*
     * Pure polling: clear IRQ1/IRQ12 enable bits (0,1) and make sure the
     * keyboard/mouse disable bits (4,5) are clear (devices enabled).
     */
    cfg &= (uint8_t)~0x33;

    wait_ibf();
    outb(MOUSE_CMD_PORT, CMD_WRITE_CONFIG);
    wait_ibf();
    outb(MOUSE_DATA_PORT, cfg);

    /* Re-enable the auxiliary device. */
    wait_ibf();
    outb(MOUSE_CMD_PORT, CMD_ENABLE_AUX);

    /* Set defaults, then start packet reporting. */
    send_to_mouse(MOUSE_CMD_SET_DEFAULTS);
    (void)read_ack();
    send_to_mouse(MOUSE_CMD_ENABLE_REPORT);
    (void)read_ack();

    /* Drop ACK / leftover bytes so the packet state machine starts clean. */
    drain_output();

    ready = 1;
    return 0;
}

void mouse_erase(void)
{
    if (!drawn) {
        return;
    }
    vga_write_cell_raw(drawn_row, drawn_col, saved_cell);
    drawn = 0;
}

void mouse_render(void)
{
    uint16_t cell;
    uint8_t ch;
    uint8_t attr;
    uint8_t fg;
    uint8_t bg;
    uint8_t page;
    uint8_t inv;

    if (!ready || !pointer_enabled) {
        return;
    }
    if (drawn && drawn_row == my && drawn_col == mx) {
        return;
    }

    mouse_erase();
    cell = vga_read_cell(my, mx);
    saved_cell = cell;
    drawn_row = my;
    drawn_col = mx;
    drawn = 1;

    /* Highlight the cell by swapping foreground/background and redrawing
       the SAME glyph. A blank cell becomes a solid block; a text cell is
       shown inverted instead of being overwritten, so characters under the
       pointer (including freshly typed ones) stay visible. */
    ch = (uint8_t)(cell & 0xFF);
    attr = (uint8_t)(cell >> 8);
    fg = (uint8_t)(attr & 0x07);
    bg = (uint8_t)((attr >> 4) & 0x07);
    /* In Chinese mode attribute bit 3 selects the font page rather than
       foreground intensity.  Preserve it while swapping fg/bg, otherwise
       sweeping over a hanzi cell paints a different glyph from the other
       font map and the character looks corrupted until restored. */
    page = (uint8_t)(attr & 0x08);
    inv = (uint8_t)(page | ((fg & 0x07) << 4) | bg);
    vga_write_cell_raw(my, mx, (uint16_t)(((uint16_t)inv << 8) | ch));

    /* Live M:CC,RR readout on the editor status bar, refreshed on every
       pointer move so the numbers track the pointer in real time. */
    {
        char mb[12];
        mb[0] = 'M';
        mb[1] = ':';
        mb[2] = (char)('0' + (mx / 10));
        mb[3] = (char)('0' + (mx % 10));
        mb[4] = ',';
        mb[5] = (char)('0' + (my / 10));
        mb[6] = (char)('0' + (my % 10));
        mb[7] = '\0';
        vga_draw_string(24, 70, mb, 0x70);
    }
}

void mouse_refresh(void)
{
    mouse_erase();
    mouse_render();
}

void mouse_feed_byte(uint8_t b)
{
    int dx;
    int dy;
    int left;
    int right;

    if (!ready) {
        return;
    }

    switch (state) {
    case 0:
        /* Byte 0 must have the sync bit (bit 3) set. */
        if (b & 0x08) {
            byte0 = b;
            overflow_x = (b & 0x40) != 0;
            overflow_y = (b & 0x80) != 0;
            state = 1;
        }
        break;

    case 1:
        /* X delta: low 8 bits here, sign bit is byte0 bit 4. */
        dx = (int)b;
        if (byte0 & 0x10) {
            dx -= 256;
        }
        pending_dx = dx;
        state = 2;
        break;

    case 2: {
        /* Y delta: low 8 bits here, sign bit is byte0 bit 5. */
        dy = (int)b;
        if (byte0 & 0x20) {
            dy -= 256;
        }
        state = 0;

        if (!overflow_x) {
            acc_x += pending_dx;
            while (acc_x >= CELL_W) {
                mx++;
                acc_x -= CELL_W;
            }
            while (acc_x <= -CELL_W) {
                mx--;
                acc_x += CELL_W;
            }
        }

        if (!overflow_y) {
            /* PS/2 Y points up; screen rows point down. */
            acc_y += dy;
            while (acc_y >= CELL_H) {
                my--;
                acc_y -= CELL_H;
            }
            while (acc_y <= -CELL_H) {
                my++;
                acc_y += CELL_H;
            }
        }

        if (mx < 0) mx = 0;
        if (mx > VGA_WIDTH - 1) mx = VGA_WIDTH - 1;
        if (my < 0) my = 0;
        if (my > VGA_HEIGHT - 1) my = VGA_HEIGHT - 1;

        left = byte0 & 0x01;
        right = byte0 & 0x02;
        if (pointer_enabled) {
            if (left && !left_prev) {
                click_pending = 1;
                click_row = my;
                click_col = mx;
            }
            if (right && !right_prev) {
                right_pending = 1;
                right_row = my;
                right_col = mx;
            }
            mouse_render();
        }
        left_prev = left;
        right_prev = right;
        break;
    }
    }
}

void mouse_poll(void)
{
    int i;

    if (!ready) {
        return;
    }

    for (i = 0; i < 64; i++) {
        uint8_t st = inb(MOUSE_CMD_PORT);
        if ((st & STS_OBF) == 0) {
            break;
        }
        if ((st & STS_AUX) == 0) {
            /* Keyboard byte: leave it for keyboard_getchar(). */
            break;
        }
        mouse_feed_byte(inb(MOUSE_DATA_PORT));
    }
}

void mouse_enable_pointer(void)
{
    pointer_enabled = 1;
    click_pending = 0;
    right_pending = 0;
    mouse_render();
}

void mouse_disable_pointer(void)
{
    mouse_erase();
    pointer_enabled = 0;
    click_pending = 0;
    right_pending = 0;
    state = 0;
    left_prev = 0;
    right_prev = 0;
}

int mouse_click_pending(void)
{
    return click_pending;
}

int mouse_consume_click(int *row, int *col)
{
    if (!click_pending) {
        return 0;
    }
    click_pending = 0;
    if (row != 0) {
        *row = click_row;
    }
    if (col != 0) {
        *col = click_col;
    }
    return 1;
}

int mouse_right_click_pending(void)
{
    return right_pending;
}

int mouse_consume_right_click(int *row, int *col)
{
    if (!right_pending) {
        return 0;
    }
    right_pending = 0;
    if (row != 0) {
        *row = right_row;
    }
    if (col != 0) {
        *col = right_col;
    }
    return 1;
}

void mouse_get_pos(int *row, int *col)
{
    if (row != 0) {
        *row = my;
    }
    if (col != 0) {
        *col = mx;
    }
}

int mouse_ready(void)
{
    return ready;
}
