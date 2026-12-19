#include "keyboard.h"
#include "ports.h"
#include "vga.h"
#include "mouse.h"
#include "ime.h"

static const char normal_scancodes[128] = {
    0,    0,    '1',  '2',  '3',  '4',  '5',  '6',
    '7',  '8',  '9',  '0',  '-',  '=',  '\b', '\t',
    'q',  'w',  'e',  'r',  't',  'y',  'u',  'i',
    'o',  'p',  '[',  ']',  '\n', 0,    'a',  's',
    'd',  'f',  'g',  'h',  'j',  'k',  'l',  ';',
    '\'', '`',  0,    '\\', 'z',  'x',  'c',  'v',
    'b',  'n',  'm',  ',',  '.',  '/',  0,    0,
    0,    ' ',  0,    0,    0,    0,    0,    0,
    0,    0,    0,    0,    0,    0,    0,    0,
    0,    0,    0,    0,    0,    0,    0,    0,
    0,    0,    0,    0,    0,    0,    0,    0,
    0,    0,    0,    0,    0,    0,    0,    0
};

static const char shifted_scancodes[128] = {
    0,    0,    '!',  '@',  '#',  '$',  '%',  '^',
    '&',  '*',  '(',  ')',  '_',  '+',  '\b', '\t',
    'Q',  'W',  'E',  'R',  'T',  'Y',  'U',  'I',
    'O',  'P',  '{',  '}',  '\n', 0,    'A',  'S',
    'D',  'F',  'G',  'H',  'J',  'K',  'L',  ':',
    '"',  '~',  0,    '|',  'Z',  'X',  'C',  'V',
    'B',  'N',  'M',  '<',  '>',  '?',  0,    0,
    0,    ' ',  0,    0,    0,    0,    0,    0,
    0,    0,    0,    0,    0,    0,    0,    0,
    0,    0,    0,    0,    0,    0,    0,    0,
    0,    0,    0,    0,    0,    0,    0,    0,
    0,    0,    0,    0,    0,    0,    0,    0
};

static int shift_pressed;
static int ctrl_pressed;
static int caps_lock;
static int extended_scancode;

static int keyboard_wait_data(void)
{
    for (int i = 0; i < 100000; i++) {
        if (inb(0x64) & 0x01) {
            return 0;
        }
    }
    return -1;
}

int keyboard_getchar(void)
{
    for (;;) {
        /* Drain any pending mouse packets and move the software pointer. */
        mouse_poll();

        /* Mouse buttons wake the UI even without a keyboard event. */
        if (mouse_click_pending()) {
            return KEY_MOUSE_CLICK;
        }
        if (mouse_right_click_pending()) {
            return KEY_MOUSE_RCLICK;
        }

        if (keyboard_wait_data() != 0) {
            continue;
        }

        uint8_t status = inb(0x64);
        if (status & 0x20) {
            /* AUX bit set: this byte belongs to the PS/2 mouse. */
            mouse_feed_byte(inb(0x60));
            continue;
        }

        uint8_t scancode = inb(0x60);

        if (scancode == 0xE0) {
            extended_scancode = 1;
            continue;
        }

        if (scancode & 0x80) {
            if (scancode == 0xAA || scancode == 0xB6) {
                shift_pressed = 0;
            }
            if (scancode == 0x9D) {
                ctrl_pressed = 0;
            }
            extended_scancode = 0;
            continue;
        }

        if (scancode == 0x2A || scancode == 0x36) {
            shift_pressed = 1;
            continue;
        }
        if (scancode == 0x1D) {
            ctrl_pressed = 1;
            continue;
        }
        if (scancode == 0x3A) {
            caps_lock = !caps_lock;
            continue;
        }
        if (scancode == 0x01) {
            return KEY_ESC;
        }

        if (extended_scancode) {
            extended_scancode = 0;
            switch (scancode) {
            case 0x48: return KEY_UP;
            case 0x50: return KEY_DOWN;
            case 0x4B: return KEY_LEFT;
            case 0x4D: return KEY_RIGHT;
            case 0x47: return KEY_HOME;
            case 0x4F: return KEY_END;
            case 0x53: return KEY_DELETE;
            case 0x49: return KEY_PAGE_UP;
            case 0x51: return KEY_PAGE_DOWN;
            default:   continue;
            }
        }

        if (ctrl_pressed) {
            switch (scancode) {
            case 0x2C: return KEY_CTRL_Z;
            case 0x1F: return KEY_CTRL_S;
            case 0x10: return KEY_CTRL_Q;
            case 0x39: return KEY_CTRL_SPACE;
            default:   continue;
            }
        }

        char c;
        if (shift_pressed) {
            c = shifted_scancodes[scancode];
        } else {
            c = normal_scancodes[scancode];
        }

        if (c >= 'a' && c <= 'z' && (caps_lock ^ shift_pressed)) {
            c = (char)(c - 'a' + 'A');
        }

        if (c != 0) {
            return (int)c;
        }
    }
}

/*
 * Throw away bytes already sitting in the 8042 output buffer.  Coming back
 * from a graphics mode a key press can leave a stale byte behind, and it
 * would otherwise be read as the first letter of the next command.
 */
void keyboard_flush(void)
{
    int guard = 64;

    while (guard-- > 0 && (inb(0x64) & 0x01u) != 0) {
        (void)inb(0x60);
    }
    extended_scancode = 0;
}

/*
 * Non-blocking read: returns one decoded character, or -1 when no key is
 * pending.  Modifier presses/releases and mouse bytes are consumed and
 * reported as -1 so callers never block on a stray shift.
 */
int keyboard_poll_char(void)
{
    uint8_t scancode;
    char c;

    mouse_poll();

    if ((inb(0x64) & 0x01u) == 0) {
        return -1;
    }

    if (inb(0x64) & 0x20u) {
        mouse_feed_byte(inb(0x60));
        return -1;
    }

    scancode = inb(0x60);

    if (scancode == 0xE0) {
        extended_scancode = 1;
        return -1;
    }
    if (scancode & 0x80) {
        if (scancode == 0xAA || scancode == 0xB6) {
            shift_pressed = 0;
        }
        if (scancode == 0x9D) {
            ctrl_pressed = 0;
        }
        if (scancode == 0x9D || scancode == 0x1Du) {
            extended_scancode = 0;
        }
        extended_scancode = 0;
        return -1;
    }
    if (scancode == 0x2A || scancode == 0x36) {
        shift_pressed = 1;
        return -1;
    }
    if (scancode == 0x1D) {
        ctrl_pressed = 1;
        return -1;
    }
    if (scancode == 0x3A) {
        caps_lock = !caps_lock;
        return -1;
    }
    if (extended_scancode) {
        extended_scancode = 0;
        switch (scancode) {
        case 0x48: return KEY_UP;
        case 0x50: return KEY_DOWN;
        case 0x4B: return KEY_LEFT;
        case 0x4D: return KEY_RIGHT;
        case 0x47: return KEY_HOME;
        case 0x4F: return KEY_END;
        case 0x53: return KEY_DELETE;
        case 0x49: return KEY_PAGE_UP;
        case 0x51: return KEY_PAGE_DOWN;
        default:   return -1;
        }
    }
    if (scancode == 0x01) {
        return KEY_ESC;
    }
    if (ctrl_pressed) {
        switch (scancode) {
        case 0x2C: return KEY_CTRL_Z;
        case 0x1F: return KEY_CTRL_S;
        case 0x10: return KEY_CTRL_Q;
        case 0x39: return KEY_CTRL_SPACE;
        default:   return -1;
        }
    }

    c = shift_pressed ? shifted_scancodes[scancode]
                      : normal_scancodes[scancode];
    if (c >= 'a' && c <= 'z' && (caps_lock ^ shift_pressed)) {
        c = (char)(c - 'a' + 'A');
    }
    return (c != 0) ? (int)(unsigned char)c : -1;
}

int keyboard_read_line_ex(char *buffer, int max_length)
{
    int length = 0;

    for (;;) {
        int c = keyboard_getchar();

        if (c == KEY_MOUSE_CLICK) {
            /* Line input does not use the mouse; drop the click. */
            int click_row;
            int click_col;
            mouse_consume_click(&click_row, &click_col);
            continue;
        }
        if (c == KEY_MOUSE_RCLICK) {
            int click_row;
            int click_col;
            mouse_consume_right_click(&click_row, &click_col);
            continue;
        }

        if (c == KEY_CTRL_Z) {
            ime_clear_bar(24);
            buffer[length] = '\0';
            return KEY_LINE_CTRL_Z;
        }

        if (c == KEY_CTRL_SPACE) {
            ime_toggle();
            ime_render_bar(24);
            continue;
        }

        if (ime_active()) {
            char commit[24];
            int consumed = ime_feed(c, commit, sizeof(commit));

            if (consumed) {
                int commit_len = 0;
                int passthrough;

                while (commit[commit_len] != '\0') {
                    commit_len++;
                }
                if (commit_len > 0 && length + commit_len < max_length - 1) {
                    int i;

                    for (i = 0; i < commit_len; i++) {
                        buffer[length++] = commit[i];
                    }
                    vga_write(commit);
                }

                passthrough = ime_take_passthrough();
                if (passthrough >= 0 && length < max_length - 1) {
                    buffer[length++] = (char)passthrough;
                    vga_putc((char)passthrough);
                }

                if (ime_composing()) {
                    vga_ime_prepare_bar();
                }
                ime_render_bar(24);
                continue;
            }
            /* Not consumed by the IME: fall through to normal editing. */
        }

        if (c == '\n') {
            ime_clear_bar(24);
            vga_putc('\n');
            buffer[length] = '\0';
            return KEY_LINE_ENTER;
        }

        if (c == '\b') {
            if (length > 0) {
                length--;
                vga_putc('\b');
            }
            continue;
        }

        if (c >= 32 && c < 127 && length < max_length - 1) {
            buffer[length++] = (char)c;
            vga_putc((char)c);
        }
    }
}

void keyboard_read_line(char *buffer, int max_length)
{
    (void)keyboard_read_line_ex(buffer, max_length);
}
