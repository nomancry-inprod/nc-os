#include "ncos.h"
#include "io.h"

static char   *g_cap_buf = NULL;
static size_t  g_cap_cap = 0U;
static size_t *g_cap_len = NULL;

void console_capture_begin(char *buf, size_t cap, size_t *len_out) {
    g_cap_buf = buf;
    g_cap_cap = cap;
    g_cap_len = len_out;
    if (g_cap_len) {
        *g_cap_len = 0U;
    }
    if (g_cap_buf && g_cap_cap > 0U) {
        g_cap_buf[0] = '\0';
    }
}

void console_capture_end(void) {
    g_cap_buf = NULL;
    g_cap_cap = 0U;
    g_cap_len = NULL;
}

void kputc(char c) {
    if (g_cap_buf && g_cap_cap > 1U && g_cap_len) {
        if (*g_cap_len + 1U < g_cap_cap) {
            g_cap_buf[*g_cap_len] = c;
            (*g_cap_len)++;
            g_cap_buf[*g_cap_len] = '\0';
        }
        return;
    }
    serial_putc(c);
    vga_putc(c);
}

void kputs(const char *s) {
    if (!s) {
        return;
    }
    while (*s != '\0') {
        kputc(*s++);
    }
}

void kansi(const char *seq) {
    if (!seq || g_cap_buf != NULL) {
        return;
    }
    while (*seq != '\0') {
        serial_putc(*seq++);
    }
}

void kprint_u64(uint64_t val) {
    char buf[24];
    ku64_to_str(val, buf, sizeof(buf));
    kputs(buf);
}

void kprint_i64(int64_t val) {
    char buf[24];
    ki64_to_str(val, buf, sizeof(buf));
    kputs(buf);
}

void kprint_hex(uint64_t val) {
    char buf[24];
    khex_to_str(val, buf, sizeof(buf));
    kputs(buf);
}

void kprint_q16(int32_t qval) {
    int32_t whole;
    uint32_t frac;
    uint32_t mag;
    if (qval < 0) {
        kputc('-');
        mag = (uint32_t)(-(int64_t)qval);
    } else {
        mag = (uint32_t)qval;
    }
    whole = (int32_t)(mag >> 16);
    frac = ((mag & 0xFFFFU) * 1000U) >> 16;
    kprint_u64((uint64_t)whole);
    kputc('.');
    if (frac < 100U) {
        kputc('0');
    }
    if (frac < 10U) {
        kputc('0');
    }
    kprint_u64((uint64_t)frac);
}

char kgetc_blocking(void) {
    for (;;) {
        if (serial_has_char()) {
            return serial_getc_nonblock();
        }
        if (kbd_has_char()) {
            return kbd_getc_nonblock();
        }
        sched_yield();
        cpu_hlt();
    }
}

void arch_shutdown_qemu(uint32_t exit_code) {
    kputs("[nc-os] halting system cleanly...\n");
    outl(0xF4U, exit_code);
    /* ACPI shutdown fallback for QEMU */
    __asm__ __volatile__("outw %0, %1" : : "a"((uint16_t)0x2000U), "Nd"((uint16_t)0x604U));
    for (;;) {
        cpu_cli();
        cpu_hlt();
    }
}

void arch_reboot(void) {
    kputs("[nc-os] rebooting via 8042 keyboard controller...\n");
    outb(0x64U, 0xFEU);
    for (;;) {
        cpu_cli();
        cpu_hlt();
    }
}
