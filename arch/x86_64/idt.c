#include "ncos.h"
#include "io.h"

#define IDT_ENTRIES 256
#define PIC1_CMD    0x20U
#define PIC1_DATA   0x21U
#define PIC2_CMD    0xA0U
#define PIC2_DATA   0xA1U
#define PIC_EOI     0x20U

typedef struct __attribute__((packed)) {
    uint16_t offset_low;
    uint16_t selector;
    uint8_t  ist;
    uint8_t  type_attr;
    uint16_t offset_mid;
    uint32_t offset_high;
    uint32_t zero;
} idt_entry_t;

typedef struct __attribute__((packed)) {
    uint16_t limit;
    uint64_t base;
} idt_ptr_t;

static idt_entry_t idt_table[IDT_ENTRIES];
static volatile uint64_t g_ring3_faults = 0U;

uint64_t arch_ring3_fault_count(void) {
    return g_ring3_faults;
}

static uint64_t read_cr2(void) {
    uint64_t val = 0U;
    __asm__ __volatile__("movq %%cr2, %0" : "=r"(val));
    return val;
}

#define DECL_ISR(n) extern void isr_##n(void);
DECL_ISR(0)  DECL_ISR(1)  DECL_ISR(2)  DECL_ISR(3)
DECL_ISR(4)  DECL_ISR(5)  DECL_ISR(6)  DECL_ISR(7)
DECL_ISR(8)  DECL_ISR(9)  DECL_ISR(10) DECL_ISR(11)
DECL_ISR(12) DECL_ISR(13) DECL_ISR(14) DECL_ISR(15)
DECL_ISR(16) DECL_ISR(17) DECL_ISR(18) DECL_ISR(19)
DECL_ISR(20) DECL_ISR(21) DECL_ISR(22) DECL_ISR(23)
DECL_ISR(24) DECL_ISR(25) DECL_ISR(26) DECL_ISR(27)
DECL_ISR(28) DECL_ISR(29) DECL_ISR(30) DECL_ISR(31)
DECL_ISR(32) DECL_ISR(33) DECL_ISR(34) DECL_ISR(35)
DECL_ISR(36) DECL_ISR(37) DECL_ISR(38) DECL_ISR(39)
DECL_ISR(40) DECL_ISR(41) DECL_ISR(42) DECL_ISR(43)
DECL_ISR(44) DECL_ISR(45) DECL_ISR(46) DECL_ISR(47)
DECL_ISR(128)
#undef DECL_ISR

static void idt_set_gate(uint8_t vec, void (*handler)(void), uint8_t flags) {
    uintptr_t addr = 0;
    kmemcpy(&addr, &handler, sizeof(addr));
    idt_table[vec].offset_low  = (uint16_t)(addr & 0xFFFFU);
    idt_table[vec].selector    = 0x08U;
    idt_table[vec].ist         = 0U;
    idt_table[vec].type_attr   = flags;
    idt_table[vec].offset_mid  = (uint16_t)((addr >> 16) & 0xFFFFU);
    idt_table[vec].offset_high = (uint32_t)((addr >> 32) & 0xFFFFFFFFU);
    idt_table[vec].zero        = 0U;
}

static void pic_remap(void) {
    outb(PIC1_CMD, 0x11U);
    io_wait();
    outb(PIC2_CMD, 0x11U);
    io_wait();

    outb(PIC1_DATA, 0x20U); /* Master PIC offset 32 */
    io_wait();
    outb(PIC2_DATA, 0x28U); /* Slave PIC offset 40 */
    io_wait();

    outb(PIC1_DATA, 0x04U);
    io_wait();
    outb(PIC2_DATA, 0x02U);
    io_wait();

    outb(PIC1_DATA, 0x01U);
    io_wait();
    outb(PIC2_DATA, 0x01U);
    io_wait();

    /* Unmask IRQ0 (PIT) and IRQ1 (Keyboard), mask others */
    outb(PIC1_DATA, 0xFCU);
    outb(PIC2_DATA, 0xFFU);
}

static void pic_send_eoi(uint8_t irq) {
    if (irq >= 8U) {
        outb(PIC2_CMD, PIC_EOI);
    }
    outb(PIC1_CMD, PIC_EOI);
}

void idt_init(void) {
    idt_ptr_t idtr;
    kmemset(idt_table, 0, sizeof(idt_table));

    pic_remap();

#define SET_GATE(n) idt_set_gate((n), isr_##n, 0x8EU)
    SET_GATE(0);  SET_GATE(1);  SET_GATE(2);  SET_GATE(3);
    SET_GATE(4);  SET_GATE(5);  SET_GATE(6);  SET_GATE(7);
    SET_GATE(8);  SET_GATE(9);  SET_GATE(10); SET_GATE(11);
    SET_GATE(12); SET_GATE(13); SET_GATE(14); SET_GATE(15);
    SET_GATE(16); SET_GATE(17); SET_GATE(18); SET_GATE(19);
    SET_GATE(20); SET_GATE(21); SET_GATE(22); SET_GATE(23);
    SET_GATE(24); SET_GATE(25); SET_GATE(26); SET_GATE(27);
    SET_GATE(28); SET_GATE(29); SET_GATE(30); SET_GATE(31);
    SET_GATE(32); SET_GATE(33); SET_GATE(34); SET_GATE(35);
    SET_GATE(36); SET_GATE(37); SET_GATE(38); SET_GATE(39);
    SET_GATE(40); SET_GATE(41); SET_GATE(42); SET_GATE(43);
    SET_GATE(44); SET_GATE(45); SET_GATE(46); SET_GATE(47);
    idt_set_gate(128U, isr_128, 0xEEU);
#undef SET_GATE

    idtr.limit = (uint16_t)(sizeof(idt_table) - 1U);
    idtr.base  = (uint64_t)(uintptr_t)&idt_table[0];
    __asm__ __volatile__("lidt %0" : : "m"(idtr));
}

void isr_dispatch(isr_frame_t *frame) {
    if (!frame) {
        return;
    }
    if (frame->vector == 128U) {
        frame->rax = syscall_dispatch(frame->rax, frame->rdi, frame->rsi, frame->rdx);
        return;
    }
    if (frame->vector >= 32U && frame->vector < 48U) {
        uint8_t irq = (uint8_t)(frame->vector - 32U);
        if (irq == 0U) {
            pit_on_tick();
            pic_send_eoi(irq);
            /* True hardware preemption for BOTH Ring-0 and Ring-3 processes! */
            sched_maybe_preempt();
            return;
        } else if (irq == 1U) {
            kbd_on_irq();
        }
        pic_send_eoi(irq);
        return;
    }

    /* Ring-3 exceptions: first attempt lazy demand paging on #PF, else kill safely */
    if ((frame->cs & 3U) == 3U) {
        uint64_t cr2 = 0U;
        if (frame->vector == 14U) {
            cr2 = read_cr2();
            if (vmm_handle_demand_pf(sched_current_vmm(), cr2, frame->err_code)) {
                return;
            }
        }
        g_ring3_faults++;
        kputs("\n[ring3-fault] vec=");
        kprint_u64(frame->vector);
        if (frame->vector == 14U) {
            kputs(" (#PF SIGSEGV) cr2=");
            kprint_hex(cr2);
        } else if (frame->vector == 13U) {
            kputs(" (#GP SIGGPF)");
        } else if (frame->vector == 6U) {
            kputs(" (#UD SIGILL)");
        } else if (frame->vector == 0U) {
            kputs(" (#DE SIGFPE)");
        }
        kputs(" err=");
        kprint_hex(frame->err_code);
        kputs(" rip=");
        kprint_hex(frame->rip);
        kputs(" -> process killed safely\n");
        usermode_exit_to_kernel(-(int64_t)frame->vector, sched_current_umode_rsp());
        return;
    }

    kputs("\n[KERNEL PANIC] CPU Exception vec=");
    kprint_u64(frame->vector);
    if (frame->vector == 14U) {
        kputs(" cr2=");
        kprint_hex(read_cr2());
    }
    kputs(" err=");
    kprint_hex(frame->err_code);
    kputs(" rip=");
    kprint_hex(frame->rip);
    kputs("\n");
    arch_shutdown_qemu(1U);
}
