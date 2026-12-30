#include "ncos.h"
#include "io.h"

#define VGA_WIDTH  80U
#define VGA_HEIGHT 25U
#define VGA_MEMORY ((volatile uint16_t *)0xB8000UL)

static size_t  vga_row = 0;
static size_t  vga_col = 0;
static uint8_t vga_attr = 0x0FU; /* White on black */

static uint16_t vga_entry(char c, uint8_t attr) {
    return (uint16_t)(unsigned char)c | ((uint16_t)attr << 8);
}

static void vga_update_cursor(void) {
    uint16_t pos = (uint16_t)(vga_row * VGA_WIDTH + vga_col);
    outb(0x3D4U, 0x0FU);
    outb(0x3D5U, (uint8_t)(pos & 0xFFU));
    outb(0x3D4U, 0x0EU);
    outb(0x3D5U, (uint8_t)((pos >> 8) & 0xFFU));
}

static void vga_scroll(void) {
    size_t y;
    size_t x;
    for (y = 1; y < VGA_HEIGHT; y++) {
        for (x = 0; x < VGA_WIDTH; x++) {
            VGA_MEMORY[(y - 1U) * VGA_WIDTH + x] = VGA_MEMORY[y * VGA_WIDTH + x];
        }
    }
    for (x = 0; x < VGA_WIDTH; x++) {
        VGA_MEMORY[(VGA_HEIGHT - 1U) * VGA_WIDTH + x] = vga_entry(' ', vga_attr);
    }
    vga_row = VGA_HEIGHT - 1U;
}

void vga_set_color(uint8_t fg, uint8_t bg) {
    vga_attr = (uint8_t)((bg << 4) | (fg & 0x0FU));
}

void vga_clear(void) {
    size_t i;
    for (i = 0; i < VGA_WIDTH * VGA_HEIGHT; i++) {
        VGA_MEMORY[i] = vga_entry(' ', vga_attr);
    }
    vga_row = 0;
    vga_col = 0;
    vga_update_cursor();
}

void vga_init(void) {
    vga_set_color(15U, 0U);
    vga_clear();
}

void vga_putc(char c) {
    if (c == '\r') {
        vga_col = 0;
    } else if (c == '\n') {
        vga_col = 0;
        vga_row++;
    } else if (c == '\b') {
        if (vga_col > 0) {
            vga_col--;
            VGA_MEMORY[vga_row * VGA_WIDTH + vga_col] = vga_entry(' ', vga_attr);
        }
    } else {
        VGA_MEMORY[vga_row * VGA_WIDTH + vga_col] = vga_entry(c, vga_attr);
        vga_col++;
        if (vga_col >= VGA_WIDTH) {
            vga_col = 0;
            vga_row++;
        }
    }
    if (vga_row >= VGA_HEIGHT) {
        vga_scroll();
    }
    vga_update_cursor();
}

void vga_puts(const char *s) {
    if (!s) {
        return;
    }
    while (*s != '\0') {
        vga_putc(*s++);
    }
}
