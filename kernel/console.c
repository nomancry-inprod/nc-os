#include "ncos.h"
#include "io.h"
#include "fb.h"
#include "platform.h"

#define CONSOLE_CAP_STACK_MAX 4U

typedef struct {
    char   *buf;
    size_t  cap;
    size_t *len;
} console_cap_t;

static console_cap_t g_cap_stack[CONSOLE_CAP_STACK_MAX];
static size_t        g_cap_depth = 0U;

static char   *g_cap_buf = NULL;
static size_t  g_cap_cap = 0U;
static size_t *g_cap_len = NULL;

void console_capture_begin(char *buf, size_t cap, size_t *len_out) {
    if (g_cap_depth < CONSOLE_CAP_STACK_MAX) {
        g_cap_stack[g_cap_depth].buf = g_cap_buf;
        g_cap_stack[g_cap_depth].cap = g_cap_cap;
        g_cap_stack[g_cap_depth].len = g_cap_len;
        g_cap_depth++;
    }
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
    if (g_cap_depth > 0U) {
        g_cap_depth--;
        g_cap_buf = g_cap_stack[g_cap_depth].buf;
        g_cap_cap = g_cap_stack[g_cap_depth].cap;
        g_cap_len = g_cap_stack[g_cap_depth].len;
    } else {
        g_cap_buf = NULL;
        g_cap_cap = 0U;
        g_cap_len = NULL;
    }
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
    if (fb_ready()) fb_console(c);
    else vga_putc(c);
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
        char key = usb_key();
        if (key) return key;
        if (kbd_has_char()) {
            return kbd_getc_nonblock();
        }
        sched_yield();
        cpu_hlt();
    }
}

void arch_shutdown_qemu(uint32_t exit_code) {
    kputs("[nc-os] halting system cleanly...\n");
    if (!nvme_flush()) kputs("[nvme] flush error\n");
    outl(0xf4U, exit_code);
    platform_shutdown();
    kputs("[power] safe to switch off manually\n");
    for (;;) {
        cpu_cli();
        cpu_hlt();
    }
}

void arch_reboot(void) {
    kputs("[nc-os] rebooting...\n");
    (void)nvme_flush();
    platform_reset();
    outb(0x64U, 0xFEU);
    for (;;) {
        cpu_cli();
        cpu_hlt();
    }
}
