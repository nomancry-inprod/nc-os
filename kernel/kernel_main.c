#include "platform.h"
#include "system_disk.h"
#include "ncos.h"
#include "io.h"
#include "watchdog_heal.h"
#include "multiboot2.h"

void kernel_main(uint32_t mb_magic, uint64_t mb_info_addr);

static ai_agent_stats_t g_watchdog_stats;

void ai_watchdog_get_stats(ai_agent_stats_t *out) {
    if (out) {
        *out = g_watchdog_stats;
    }
}

static void ai_watchdog_task(void *arg) {
    (void)arg;
    for (;;) {
        kheap_stats_t hs;
        pmm_stats_t ps;
        ai_reflex_state_t rs;
        static watchdog_heal_report_t hr;
        bool canary_ok;
        kheap_get_stats(&hs);
        pmm_get_stats(&ps);
        canary_ok = kheap_verify();
        ai_reflex_update(hs.used_bytes, hs.total_bytes, sched_active_count(), SCHED_MAX_TASKS, &rs);
        g_watchdog_stats.cycles++;
        g_watchdog_stats.canary_checks++;
        if (!canary_ok) {
            g_watchdog_stats.canary_failures++;
        }
        watchdog_heal_step(pit_ticks(), (uint32_t)hs.used_bytes, (uint32_t)hs.total_bytes,
                           (uint32_t)ps.free_pages, (uint32_t)ps.total_pages, canary_ok, &hr);
        if ((hr.actions & HEAL_ACT_LOG_RAG) != 0U && hr.summary[0] != '\0') {
            (void)ai_mem_remember(hr.summary);
        }
        if (rs.pressure_q16 > g_watchdog_stats.peak_pressure_q16) {
            g_watchdog_stats.peak_pressure_q16 = rs.pressure_q16;
        }
        g_watchdog_stats.last_level = rs.level;
        sched_yield();
    }
}

static void net_rpc_daemon_task(void *arg) {
    (void)arg;
    for (;;) {
        net_rpc_poll_once();
        sched_yield();
    }
}

enum { BOOT_INNER_WIDTH = 70 };

static void boot_border(const char *left, const char *right) {
    unsigned i;
    kansi("\x1b[38;5;240m  ");
    kansi(left);
    for (i = 0; i < BOOT_INNER_WIDTH; ++i) {
        kansi("─");
    }
    kansi(right);
    kansi(ANSI_RESET "\n");
}

static void boot_row(const char *color, const char *text) {
    const unsigned char *p = (const unsigned char *)text;
    unsigned columns = 1U;
    kansi("\x1b[38;5;240m  │ ");
    kansi(color);
    kputs(text);
    /* All banner glyphs occupy one column, including UTF-8 middle dots. */
    while (*p) {
        if ((*p++ & 0xc0U) != 0x80U) {
            ++columns;
        }
    }
    kansi(ANSI_RESET "\x1b[38;5;240m");
    while (columns < BOOT_INNER_WIDTH) {
        kansi(" ");
        ++columns;
    }
    kansi("│" ANSI_RESET "\n");
}
/* Shift each half-block row left one cell for an italic wordmark. */
static void boot_banner(void) {
    kansi("\x1b[2J\x1b[H\n");
    kansi("\x1b[38;5;45m    ▄    \x1b[97m   ██    █  ▄▀▀▀▀▀▄ █▄   ▄█  ▄▀▀▀▀▀▄ ██    █  \x1b[38;5;51m▄▀▀▀▀▀▀ █▀▀▀▀▀▄  █     █\n");
    kansi("\x1b[38;5;45m   ▄█▄   \x1b[97m  █ ▀▄  █  █     █ █ ▀▄▀ █  █     █ █ ▀▄  █  \x1b[38;5;51m█       █     █   ▀▄ ▄▀\n");
    kansi("\x1b[38;5;45m  █▀███  \x1b[97m █  ▀▄ █  █     █ █     █  █▀▀▀▀▀█ █  ▀▄ █  \x1b[38;5;51m█       █▀▀▀█▀      █\n");
    kansi("\x1b[38;5;45m  ▀███▀  \x1b[97m█    ██  ▀▄▄▄▄▄▀ █     █  █     █ █    ██  \x1b[38;5;51m▀▄▄▄▄▄▄ █    ▀▄     █\n");
    boot_border("╭", "╮");
    boot_row("\x1b[1;97m", "NC-OS v" NCOS_VERSION " (" NCOS_ARCH " Bare-Metal AI Kernel)");
    boot_row("\x1b[38;5;44m", "Strict ISO C99 · Ring-3 ELF64 · Q16.16 AI · VirtIO-Blk/Net");
    boot_border("╰", "╯");
    kansi("\n");
}

/* Keep references to static messages and snapshot variable values at boot. */
typedef struct {
    const char *color;
    const char *glyph;
    const char *message;
    uint64_t value;
    const char *suffix;
} boot_entry_t;

static boot_entry_t boot_entries[24];
static size_t boot_count;
static uint32_t boot_magic;
static uint64_t boot_info;

static void boot_record(const char *color, const char *glyph, const char *message,
                        uint64_t value, const char *suffix) {
    if (boot_count < sizeof(boot_entries) / sizeof(boot_entries[0])) {
        boot_entries[boot_count++] = (boot_entry_t){color, glyph, message, value, suffix};
    }
}

static void boot_log(const char *color, const char *glyph, const char *message) {
    boot_record(color, glyph, message, 0U, NULL);
}

void boot_log_show(void) {
    size_t i;
    kansi(ANSI_DIM);
    kputs("[boot] multiboot_magic=");
    kprint_hex(boot_magic);
    kputs(" mb_info=");
    kprint_hex(boot_info);
    kputs("\n");
    kansi(ANSI_RESET);
    for (i = 0; i < boot_count; ++i) {
        const boot_entry_t *entry = &boot_entries[i];
        kansi(entry->color);
        kansi(entry->glyph);
        kansi(" \x1b[38;5;250m");
        kputs(entry->message);
        if (entry->suffix) {
            kprint_u64(entry->value);
            kputs(entry->suffix);
        }
        kansi(ANSI_RESET);
    }
}

static void boot_status(const char *label, bool ready, const char *status) {
    kansi(ready ? ANSI_GREEN : ANSI_YELLOW);
    kansi(ready ? "  \xe2\x97\x8f " : "  \xe2\x97\x8b ");
    kputs(label);
    kansi(ANSI_RESET);
    kputs(status);
}

static void boot_summary(bool watchdog, bool daemon) {
    bool disk = block_ready();
    bool net = virtio_net_ready();
    boot_status("PIT     ", true, "100 Hz");
    boot_status("PMM  ", true, "");
    kprint_u64(PMM_NUM_PAGES * PMM_PAGE_SIZE / 1024U / 1024U);
    kputs(" MiB");
    boot_status("AI  ", true, "Q16.16");
    boot_status("Watchdog  ", watchdog, watchdog ? "running\n" : "offline\n");
    boot_status("Disk    ", disk, disk ? "" : "RAM-only");
    if (disk) {
        kprint_u64(block_capacity_sectors());
        kputs(" sectors");
        bool mounted = ncfs_is_mounted();
        boot_status("NCFS  ", mounted, mounted ? "mounted" : "unmounted");
    }
    boot_status("Network  ", net, net ? "10.0.2.15" : "offline");
    kputs("\n\n  ");
    kansi(ANSI_CYAN);
    kputs("help");
    kansi(ANSI_RESET);
    kputs("  Commands    ");
    kansi(ANSI_CYAN);
    kputs("bootlog");
    kansi(ANSI_RESET);
    kputs("  Startup log    ");
    kansi(ANSI_CYAN);
    kputs("sysinfo");
    kansi(ANSI_RESET);
    kputs("  Memory usage\n  ");
    kansi(ANSI_CYAN);
    kputs("ai ask <query>");
    kansi(ANSI_RESET);
    kputs("  Neural core");
    if (daemon) {
        kputs("    HTTP  ");
        kansi(ANSI_CYAN);
        kputs("http://localhost:8080/ui");
        kansi(ANSI_RESET);
    } else if (net) {
        boot_status("HTTP / RPC  ", false, "offline");
    }
    kputs("\n\n");
}

void kernel_main(uint32_t mb_magic, uint64_t mb_info_addr) {
    bool watchdog;
    bool daemon;
    uint32_t fb_w = 0U, fb_h = 0U, fb_bpp = 0U;
    serial_init();
    vga_init();
    (void)multiboot2_init_fb(mb_magic, mb_info_addr, &fb_w, &fb_h, &fb_bpp);
    boot_banner();
    platform_acpi(mb_magic, mb_info_addr);
    if (fb_w > 0U && fb_h > 0U) {
        kansi("  \x1b[38;5;51m\xe2\x97\x86 \x1b[38;5;250m[video] Multiboot2 LFB ready (");
        kprint_u64(fb_w); kputc('x'); kprint_u64(fb_h); kputc('x'); kprint_u64(fb_bpp);
        kputs(")\n" ANSI_RESET);
    }
    boot_magic = mb_magic;
    boot_info = mb_info_addr;

    gdt_tss_init();
    boot_log("\x1b[38;5;42m", "\xe2\x97\x8f", "[init] 64-bit GDT (Ring-0 + Ring-3) + TSS loaded\n");

    idt_init();
    boot_log("\x1b[38;5;42m", "\xe2\x97\x8f", "[init] 64-bit IDT + 8259A PIC remapped\n");

    pit_init(100U);
    boot_log("\x1b[38;5;42m", "\xe2\x97\x8f", "[init] 8254 PIT timer configured at 100 Hz\n");

    kbd_init();
    if (usb_keyboard_init()) kputs("[usb] xHCI boot keyboard ready\n");
    else kputs("[input] no supported USB keyboard; use PS/2 or serial\n");
    boot_log("\x1b[38;5;42m", "\xe2\x97\x8f", "[init] PS/2 keyboard IRQ1 driver ready\n");

    pmm_init();
    boot_log("\x1b[38;5;42m", "\xe2\x97\x8f", "[init] PMM 4 MiB (1024 x 4 KiB frames) ready\n");

    kheap_init();
    boot_log("\x1b[38;5;42m", "\xe2\x97\x8f", "[init] KHeap 2 MiB allocator with magic canaries ready\n");

    ipc_init();
    boot_log("\x1b[38;5;42m", "\xe2\x97\x8f", "[init] Kernel IPC mailbox bus ready\n");

    ramfs_init();
    boot_log("\x1b[38;5;42m", "\xe2\x97\x8f", "[init] RamFS virtual filesystem mounted\n");

    if (block_init()) {
        ncfs_blk_ops_t ops;
        ops.read_sector  = block_read_sector;
        ops.write_sector = block_write_sector;
        ncfs_bind_ops(ops);
        boot_record("\x1b[38;5;42m", "\xe2\x97\x8f", nvme_sectors() ? "[init] NVMe disk ready (sectors=" : "[init] VirtIO-Blk PCI disk ready (sectors=",
                    block_capacity_sectors(), ")\n");
        if (!disk_boot(mb_magic, mb_info_addr) && ncfs_mount()) {
            boot_log("\x1b[38;5;42m", "\xe2\x97\x8f", "[init] NCFS persistent filesystem auto-mounted (CRC32 OK)\n");
        } else if (!system_disk_active()) {
            boot_log(ANSI_YELLOW, "!", "[init] NCFS not mounted (RAM-only mode)\n");
        }
    } else {
        kputs("[disk] No supported disk. Installation disabled; RAM-only shell.\n");
    }

    if (virtio_net_init()) {
        boot_log("\x1b[38;5;42m", "\xe2\x97\x8f", "[init] VirtIO-Net PCI NIC ready (IP=10.0.2.15 GW=10.0.2.2)\n");
    } else {
        boot_log("\x1b[38;5;214m", "\xe2\x97\x8b", "[init] VirtIO-Net PCI NIC not attached\n");
    }

    sched_init();
    watchdog_heal_init();
    watchdog = sched_spawn("ai_watchdog", ai_watchdog_task, NULL, 8U) > 0;
    if (watchdog) {
        boot_log("\x1b[38;5;42m", "\xe2\x97\x8f", "[init] Preemptive-tick x86_64 scheduler + ai_watchdog ready\n");
    } else {
        boot_log(ANSI_YELLOW, "!", "[init] ai_watchdog failed to start\n");
    }

    ai_init();
    ai_attn_init();
    ai_mem_init();
    boot_log("\x1b[38;5;51m", "\xe2\x97\x86", "[init] NC-MLP-Q16 + Q16 Self-Attention + EWMA reflex engine ready\n");
    if (block_ready() && ai_mem_load_disk() && ai_mem_count() > 0U) {
        boot_record("\x1b[38;5;51m", "\xe2\x97\x86", "[init] AI vector RAG memory auto-loaded (",
                    ai_mem_count(), " facts, CRC32 OK)\n");
    }

    daemon = virtio_net_ready() && sched_spawn("net_rpc_daemon", net_rpc_daemon_task, NULL, 6U) > 0;
    if (daemon) {
        boot_log("\x1b[38;5;51m", "\xe2\x97\x86", "[init] Bare-metal UDP:9000 AI-RPC & TCP:8080 HTTP/1.0 JSON daemon listening\n");
    } else if (virtio_net_ready()) {
        boot_log(ANSI_YELLOW, "!", "[init] HTTP / RPC daemon failed to start\n");
    }

    cpu_sti();
    boot_log("\x1b[38;5;42m", "\xe2\x97\x8f", "[init] Hardware interrupts enabled (STI)\n");
    boot_summary(watchdog, daemon);

    shell_run();
}
