#ifndef MINIOS_VGA_H
#define MINIOS_VGA_H

#include <stdint.h>

#define VGA_WIDTH 80
#define VGA_HEIGHT 25

void vga_init(void);
int vga_is_hyperv(void);
void vga_clear(void);
void vga_set_color(uint8_t color);
void vga_putc(char c);
void vga_write(const char *s);
void vga_writeln(const char *s);

void vga_set_cursor(int row, int col);
void vga_get_cursor(int *row, int *col);
void vga_ime_prepare_bar(void);
void vga_put_char_at(int row, int col, char c, uint8_t color);
void vga_write_cell_raw(int row, int col, uint16_t cell);
void vga_draw_string(int row, int col, const char *s, uint8_t color);
void vga_fill_rect(int row, int col, int height, int width,
                   char c, uint8_t color);
uint16_t vga_read_cell(int row, int col);

/* Redirect shell output into a RAM buffer (pipes, for /f). */
void vga_capture_begin(char *buffer, uint32_t capacity);
uint32_t vga_capture_end(void);
int vga_capturing(void);

#endif
