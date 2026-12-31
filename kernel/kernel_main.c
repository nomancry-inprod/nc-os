#include "ncos.h"
#include "io.h"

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
        ai_reflex_state_t rs;
        kheap_get_stats(&hs);
        ai_reflex_update(hs.used_bytes, hs.total_bytes, sched_active_count(), SCHED_MAX_TASKS, &rs);
        g_watchdog_stats.cycles++;
        g_watchdog_stats.canary_checks++;
        if (!kheap_verify()) {
            g_watchdog_stats.canary_failures++;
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

void kernel_main(uint32_t mb_magic, uint64_t mb_info_addr) {
    char motd[RAMFS_MAX_CONTENT];
    size_t motd_len = 0;

    serial_init();
    vga_init();

    kansi(ANSI_BOLD ANSI_CYAN);
    kputs("\n+==========================================================+\n");
    kputs("|  NC-OS v" NCOS_VERSION " (" NCOS_ARCH " Bare-Metal AI Kernel)            |\n");
    kputs("+==========================================================+\n");
    kansi(ANSI_RESET);

    kansi(ANSI_DIM);
    kputs("[boot] multiboot_magic=");
    kprint_hex((uint64_t)mb_magic);
    kputs(" mb_info=");
    kprint_hex(mb_info_addr);
    kputs("\n");
    kansi(ANSI_RESET);

    gdt_tss_init();
    kansi(ANSI_GREEN); kputs("[init] 64-bit GDT (Ring-0 + Ring-3) + TSS loaded\n"); kansi(ANSI_RESET);

    idt_init();
    kansi(ANSI_GREEN); kputs("[init] 64-bit IDT + 8259A PIC remapped\n"); kansi(ANSI_RESET);

    pit_init(100U);
    kansi(ANSI_GREEN); kputs("[init] 8254 PIT timer configured at 100 Hz\n"); kansi(ANSI_RESET);

    kbd_init();
    kansi(ANSI_GREEN); kputs("[init] PS/2 keyboard IRQ1 driver ready\n"); kansi(ANSI_RESET);

    pmm_init();
    kansi(ANSI_GREEN); kputs("[init] PMM 4 MiB (1024 x 4 KiB frames) ready\n"); kansi(ANSI_RESET);

    kheap_init();
    kansi(ANSI_GREEN); kputs("[init] KHeap 2 MiB allocator with magic canaries ready\n"); kansi(ANSI_RESET);

    ipc_init();
    kansi(ANSI_GREEN); kputs("[init] Kernel IPC mailbox bus ready\n"); kansi(ANSI_RESET);

    ramfs_init();
    kansi(ANSI_GREEN); kputs("[init] RamFS virtual filesystem mounted\n"); kansi(ANSI_RESET);

    if (virtio_blk_init()) {
        ncfs_blk_ops_t ops;
        ops.read_sector  = virtio_blk_read_sector;
        ops.write_sector = virtio_blk_write_sector;
        ncfs_bind_ops(ops);
        kansi(ANSI_GREEN);
        kputs("[init] VirtIO-Blk PCI disk ready (sectors=");
        kprint_u64(virtio_blk_capacity_sectors());
        kputs(")\n");
        kansi(ANSI_RESET);
        if (ncfs_mount()) {
            kansi(ANSI_GREEN);
            kputs("[init] NCFS persistent filesystem auto-mounted (CRC32 OK)\n");
            kansi(ANSI_RESET);
        }
    } else {
        kansi(ANSI_YELLOW);
        kputs("[init] VirtIO-Blk PCI disk not attached (RAM-only mode)\n");
        kansi(ANSI_RESET);
    }

    if (virtio_net_init()) {
        kansi(ANSI_GREEN);
        kputs("[init] VirtIO-Net PCI NIC ready (IP=10.0.2.15 GW=10.0.2.2)\n");
        kansi(ANSI_RESET);
    } else {
        kansi(ANSI_YELLOW);
        kputs("[init] VirtIO-Net PCI NIC not attached\n");
        kansi(ANSI_RESET);
    }

    sched_init();
    if (sched_spawn("ai_watchdog", ai_watchdog_task, NULL, 8U) > 0) {
        kansi(ANSI_GREEN);
        kputs("[init] Preemptive-tick x86_64 scheduler + ai_watchdog ready\n");
        kansi(ANSI_RESET);
    }

    ai_init();
    ai_attn_init();
    ai_mem_init();
    kansi(ANSI_CYAN);
    kputs("[init] NC-MLP-Q16 + Q16 Self-Attention + EWMA reflex engine ready\n");
    kansi(ANSI_RESET);
    if (virtio_blk_ready() && ai_mem_load_disk() && ai_mem_count() > 0U) {
        kansi(ANSI_CYAN);
        kputs("[init] AI vector RAG memory auto-loaded (");
        kprint_u64(ai_mem_count());
        kputs(" facts, CRC32 OK)\n");
        kansi(ANSI_RESET);
    }

    if (virtio_net_ready() && sched_spawn("net_rpc_daemon", net_rpc_daemon_task, NULL, 6U) > 0) {
        kansi(ANSI_CYAN);
        kputs("[init] Bare-metal UDP:9000 AI-RPC & TCP:8080 HTTP/1.0 JSON daemon listening\n");
        kansi(ANSI_RESET);
    }

    cpu_sti();
    kputs("[init] Hardware interrupts enabled (STI)\n\n");

    if (ramfs_read("/etc/motd", motd, sizeof(motd), &motd_len)) {
        kputs(motd);
        kputs("\n");
    }

    shell_run();
}
