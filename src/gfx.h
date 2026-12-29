#ifndef YIADOM_GFX_H
#define YIADOM_GFX_H

#include <stdint.h>

/* A 32-bit linear framebuffer on the Bochs/QEMU graphics adapter (BGA).
   gfx_init first copies the 8 x 16 font out of the VGA card (the one the
   BIOS loaded for text mode), so the kernel carries no font of its own.
   Returns 0 when there is no such adapter: then the OS stays in text mode. */
int gfx_init(uint32_t width, uint32_t height);
uint32_t gfx_width(void);
uint32_t gfx_height(void);

void gfx_fill(int32_t x, int32_t y, int32_t width, int32_t height, uint32_t color);
void gfx_frame(int32_t x, int32_t y, int32_t width, int32_t height, int32_t thickness, uint32_t color);
void gfx_glyph(int32_t x, int32_t y, uint8_t character, uint32_t foreground, uint32_t background);
void gfx_text(int32_t x, int32_t y, const char *text, uint32_t foreground, uint32_t background);
/* Moves a rectangle's pixels up by `dy`, as text scrolls. */
void gfx_scroll_up(int32_t x, int32_t y, int32_t width, int32_t height, int32_t dy);
uint32_t gfx_get(int32_t x, int32_t y);
void gfx_put(int32_t x, int32_t y, uint32_t color);

#endif
