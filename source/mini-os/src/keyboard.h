#ifndef MINIOS_KEYBOARD_H
#define MINIOS_KEYBOARD_H

#include <stdint.h>

/* Special keys are returned as values outside the ASCII range. */
#define KEY_UP        0x100
#define KEY_DOWN      0x101
#define KEY_LEFT      0x102
#define KEY_RIGHT     0x103
#define KEY_HOME      0x104
#define KEY_END       0x105
#define KEY_DELETE    0x106
#define KEY_PAGE_UP   0x107
#define KEY_PAGE_DOWN 0x108
#define KEY_MOUSE_CLICK 0x109
#define KEY_MOUSE_RCLICK 0x10A

#define KEY_CTRL_Z    0x1A
#define KEY_CTRL_S    0x13
#define KEY_CTRL_Q    0x11
#define KEY_CTRL_SPACE 0x1C
#define KEY_ESC       0x1B

#define KEY_LINE_ENTER 0
#define KEY_LINE_CTRL_Z 1

int keyboard_getchar(void);
/* Drop anything already queued in the 8042, e.g. after a graphics mode switch. */
void keyboard_flush(void);
/* Non-blocking: one decoded char, or -1 when nothing is pending. */
int keyboard_poll_char(void);
void keyboard_read_line(char *buffer, int max_length);
int keyboard_read_line_ex(char *buffer, int max_length);

#endif
