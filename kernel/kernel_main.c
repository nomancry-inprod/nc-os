#include "ncos.h"
#include "io.h"

void kernel_main(uint32_t mb_magic, uint64_t mb_info_addr);

static void ai_watchdog_task(void *arg) {
    (void)arg;
    for (;;) {
        kheap_stats_t hs;
        kheap_get_stats(&hs);
        ai_reflex_update(hs.used_bytes, hs.total_bytes, sched_active_count(), SCHED_MAX_TASKS, NULL);
        sched_yield();
    }
}

void kernel_main(uint32_t mb_magic, uint64_t mb_info_addr) {
    char motd[RAMFS_MAX_CONTENT];
    size_t motd_len = 0;

    serial_init();
    vga_init();

    kputs("\n============================================================\n");
    kputs("  NC-OS v" NCOS_VERSION " (" NCOS_ARCH " Bare-Metal AI Kernel)\n");
    kputs("============================================================\n");
    kputs("[boot] multiboot_magic=");
    kprint_hex((uint64_t)mb_magic);
    kputs(" mb_info=");
    kprint_hex(mb_info_addr);
    kputs("\n");

    idt_init();
    kputs("[init] 64-bit IDT + 8259A PIC remapped\n");

    pit_init(100U);
    kputs("[init] 8254 PIT timer configured at 100 Hz\n");

    kbd_init();
    kputs("[init] PS/2 keyboard IRQ1 driver ready\n");

    kheap_init();
    kputs("[init] KHeap 2 MiB allocator with magic canaries ready\n");

    ramfs_init();
    kputs("[init] RamFS virtual filesystem mounted\n");

    sched_init();
    if (sched_spawn("ai_watchdog", ai_watchdog_task, NULL, 8U) > 0) {
        kputs("[init] Cooperative x86_64 scheduler + ai_watchdog task ready\n");
    }

    ai_init();
    kputs("[init] NC-MLP-Q16 neural core & EWMA reflex engine ready\n");

    cpu_sti();
    kputs("[init] Hardware interrupts enabled (STI)\n\n");

    if (ramfs_read("/etc/motd", motd, sizeof(motd), &motd_len)) {
        kputs(motd);
        kputs("\n");
    }

    shell_run();
}
