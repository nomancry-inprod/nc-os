#ifndef NCOS_FB_H
#define NCOS_FB_H

#include <stdbool.h>
#include <stdint.h>

#define FB_FONT_WIDTH  8U
#define FB_FONT_HEIGHT 8U

/*
 * Initialize the 32-bit RGB linear framebuffer driver.
 * Returns true if the framebuffer parameters are valid and active,
 * false otherwise (leaving the driver safely disabled).
 */
bool fb_init(uint64_t addr, uint32_t w, uint32_t h, uint32_t pitch, uint32_t bpp);

/* Return true when a valid 32bpp linear framebuffer is configured. */
bool fb_ready(void);
void fb_console(char c);

/* Plot a single 0x00RRGGBB pixel; no-op if uninitialized or out of bounds. */
void fb_putpixel(uint32_t x, uint32_t y, uint32_t rgb);

/* Fill an axis-aligned rectangle clipped to the framebuffer bounds. */
void fb_fill_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb);

/* Clear the entire framebuffer to the given 0x00RRGGBB color. */
void fb_clear(uint32_t rgb);

/* Draw a single 8x8 ASCII glyph (printable 32..126) with fg/bg colors. */
void fb_draw_char(uint32_t x, uint32_t y, char c, uint32_t fg, uint32_t bg);

#endif /* NCOS_FB_H */
