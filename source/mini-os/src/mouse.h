#ifndef MINIOS_MOUSE_H
#define MINIOS_MOUSE_H

#include <stdint.h>

/*
 * Polled PS/2 mouse driver (no IRQ, no PIC changes).
 *
 * The mouse shares the 8042 output buffer with the keyboard. The keyboard
 * layer inspects status bit 5 (AUX) and routes mouse bytes here.
 *
 * Coordinates are VGA text-cell coordinates (80x25). The software pointer
 * is only drawn while the editor has enabled it, so the shell output is
 * never disturbed.
 */

int  mouse_init(void);                  /* 0 on success, -1 if no mouse */
void mouse_poll(void);                  /* drain all pending mouse bytes */
void mouse_feed_byte(uint8_t b);        /* feed one AUX byte (from keyboard) */

void mouse_enable_pointer(void);        /* editor enters: show pointer */
void mouse_disable_pointer(void);       /* editor exits: erase + clear */
void mouse_render(void);                /* draw pointer at current cell */
void mouse_erase(void);                 /* restore the cell under pointer */
void mouse_refresh(void);               /* erase + render after a redraw */

int  mouse_click_pending(void);         /* 1 if a left click is waiting */
int  mouse_consume_click(int *row, int *col); /* take one click event */
int  mouse_right_click_pending(void);   /* 1 if a right click is waiting */
int  mouse_consume_right_click(int *row, int *col); /* take right click */
void mouse_get_pos(int *row, int *col);
int  mouse_ready(void);

#endif
