#include "ncos.h"
#include "io.h"

#define COM1_PORT 0x3F8U

void serial_init(void) {
    outb(COM1_PORT + 1U, 0x00U); /* Disable interrupts */
    outb(COM1_PORT + 3U, 0x80U); /* Enable DLAB (set baud rate divisor) */
    outb(COM1_PORT + 0U, 0x01U); /* 115200 baud (divisor = 1) low byte */
    outb(COM1_PORT + 1U, 0x00U); /* high byte */
    outb(COM1_PORT + 3U, 0x03U); /* 8 bits, no parity, one stop bit */
    outb(COM1_PORT + 2U, 0xC7U); /* Enable FIFO, clear, 14-byte threshold */
    outb(COM1_PORT + 4U, 0x0BU); /* IRQs enabled, RTS/DSR set */
}

static bool serial_tx_empty(void) {
    return (inb(COM1_PORT + 5U) & 0x20U) != 0U;
}

void serial_putc(char c) {
    if (inb(COM1_PORT + 5U) == 0xffU) return;
    if (c == '\n') {
        while (!serial_tx_empty()) {
        }
        outb(COM1_PORT, '\r');
    }
    while (!serial_tx_empty()) {
    }
    outb(COM1_PORT, (uint8_t)c);
}

void serial_puts(const char *s) {
    if (!s) {
        return;
    }
    while (*s != '\0') {
        serial_putc(*s++);
    }
}

bool serial_has_char(void) {
    uint8_t status = inb(COM1_PORT + 5U);
    return status != 0xffU && (status & 1U);
}

char serial_getc_nonblock(void) {
    if (!serial_has_char()) {
        return '\0';
    }
    return (char)inb(COM1_PORT);
}
