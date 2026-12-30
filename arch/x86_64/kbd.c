#include "ncos.h"
#include "io.h"

#define KBD_DATA_PORT 0x60U
#define KBD_BUF_SIZE  128U

static volatile char   kbd_buf[KBD_BUF_SIZE];
static volatile size_t kbd_head = 0;
static volatile size_t kbd_tail = 0;
static bool            kbd_shift = false;

static const char scancode_map[128] = {
    0, 27, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', '\b',
    '\t', 'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', '\n',
    0, 'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`',
    0, '\\', 'z', 'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '/', 0,
    '*', 0, ' '
};

static const char scancode_shift[128] = {
    0, 27, '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', '\b',
    '\t', 'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', '\n',
    0, 'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~',
    0, '|', 'Z', 'X', 'C', 'V', 'B', 'N', 'M', '<', '>', '?', 0,
    '*', 0, ' '
};

void kbd_init(void) {
    kbd_head = 0;
    kbd_tail = 0;
    kbd_shift = false;
}

void kbd_on_irq(void) {
    uint8_t sc = inb(KBD_DATA_PORT);
    if (sc == 0x2AU || sc == 0x36U) {
        kbd_shift = true;
        return;
    }
    if (sc == 0xAAU || sc == 0xB6U) {
        kbd_shift = false;
        return;
    }
    if ((sc & 0x80U) != 0U) {
        return; /* Key release */
    }
    if (sc < 128U) {
        char c = kbd_shift ? scancode_shift[sc] : scancode_map[sc];
        if (c != '\0') {
            size_t next = (kbd_head + 1U) % KBD_BUF_SIZE;
            if (next != kbd_tail) {
                kbd_buf[kbd_head] = c;
                kbd_head = next;
            }
        }
    }
}

bool kbd_has_char(void) {
    return kbd_head != kbd_tail;
}

char kbd_getc_nonblock(void) {
    char c;
    if (kbd_head == kbd_tail) {
        return '\0';
    }
    c = kbd_buf[kbd_tail];
    kbd_tail = (kbd_tail + 1U) % KBD_BUF_SIZE;
    return c;
}
