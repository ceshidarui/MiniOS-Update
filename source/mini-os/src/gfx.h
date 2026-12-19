#ifndef MINIOS_GFX_H
#define MINIOS_GFX_H

#include <stdint.h>

/*
 * Linear-framebuffer graphics through the Bochs/QEMU VBE extensions
 * (see rmode.asm).  Only linear-framebuffer modes are used, so drawing is a
 * plain memory write once the mode is up.
 */
int  gfx_available(void);
int  gfx_set_mode(int max_width, int max_height);   /* 0 on success */
void gfx_restore_text(void);

int  gfx_width(void);
int  gfx_height(void);
int  gfx_bpp(void);

void gfx_clear(uint32_t colour);
void gfx_pixel(int x, int y, uint32_t colour);

/* Object text on C: in 24/32 bpp BMP form.  Returns 0 on success, 1 when the
   file is not a supported BMP, -1 when it cannot be read. */
int  gfx_show_bmp(const char *filename);

#endif
