#include "ncos.h"

#ifndef NCOS_HOST_TEST

typedef struct __attribute__((packed)) {
    uint32_t reserved0;
    uint64_t rsp0;
    uint64_t rsp1;
    uint64_t rsp2;
    uint64_t reserved1;
    uint64_t ist1;
    uint64_t ist2;
    uint64_t ist3;
    uint64_t ist4;
    uint64_t ist5;
    uint64_t ist6;
    uint64_t ist7;
    uint64_t reserved2;
    uint16_t reserved3;
    uint16_t iomap_base;
} tss64_t;

typedef struct __attribute__((packed)) {
    uint16_t limit;
    uint64_t base;
} gdt_ptr_t;

static uint64_t g_gdt[7] __attribute__((aligned(16)));
static tss64_t  g_tss    __attribute__((aligned(16)));
static uint8_t  g_tss_kstack[16384] __attribute__((aligned(16)));

uint64_t tss_default_rsp0(void) {
    return (uint64_t)(uintptr_t)&g_tss_kstack[sizeof(g_tss_kstack)];
}

void tss_set_rsp0(uint64_t rsp0) {
    if (rsp0 != 0U) {
        g_tss.rsp0 = rsp0;
    }
}

void gdt_tss_init(void) {
    uint64_t tss_base  = (uint64_t)(uintptr_t)&g_tss;
    uint64_t tss_limit = (uint64_t)(sizeof(tss64_t) - 1U);
    gdt_ptr_t gdtr;

    kmemset(&g_tss, 0, sizeof(g_tss));
    g_tss.rsp0       = tss_default_rsp0();
    g_tss.iomap_base = (uint16_t)sizeof(tss64_t);

    g_gdt[0] = 0x0000000000000000ULL; /* 0x00: Null */
    g_gdt[1] = 0x00AF9A000000FFFFULL; /* 0x08: Ring-0 Kernel Code (L=1) */
    g_gdt[2] = 0x00AF92000000FFFFULL; /* 0x10: Ring-0 Kernel Data */
    g_gdt[3] = 0x00AFF2000000FFFFULL; /* 0x18: Ring-3 User Data (selector 0x1B) */
    g_gdt[4] = 0x00AFFA000000FFFFULL; /* 0x20: Ring-3 User Code (selector 0x23) */

    /* 0x28: 16-byte 64-bit TSS descriptor */
    g_gdt[5] = (tss_limit & 0xFFFFULL)
             | ((tss_base & 0xFFFFFFULL) << 16)
             | (0x89ULL << 40)
             | (((tss_limit >> 16) & 0xFULL) << 48)
             | (((tss_base >> 24) & 0xFFULL) << 56);
    g_gdt[6] = (tss_base >> 32) & 0xFFFFFFFFULL;

    gdtr.limit = (uint16_t)(sizeof(g_gdt) - 1U);
    gdtr.base  = (uint64_t)(uintptr_t)&g_gdt[0];

    __asm__ __volatile__(
        "lgdt %0\n\t"
        "movw $0x10, %%ax\n\t"
        "movw %%ax, %%ds\n\t"
        "movw %%ax, %%es\n\t"
        "movw %%ax, %%fs\n\t"
        "movw %%ax, %%gs\n\t"
        "movw %%ax, %%ss\n\t"
        "pushq $0x08\n\t"
        "leaq 1f(%%rip), %%rax\n\t"
        "pushq %%rax\n\t"
        "lretq\n\t"
        "1:\n\t"
        "movw $0x28, %%ax\n\t"
        "ltr %%ax\n\t"
        :
        : "m"(gdtr)
        : "rax", "memory"
    );
}

#endif /* NCOS_HOST_TEST */
