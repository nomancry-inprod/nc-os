#include "ncos.h"

/*
 * NC-OS Per-Process 4-Level x86_64 Virtual Memory Manager (CR3 Isolation + W^X / NX)
 * Maps an isolated Ring-3 user virtual window at VMM_USER_VADDR (0x40000000)
 * using 4 KiB pages allocated from the PMM, while sharing PML4[0]->PDPT[0]
 * (supervisor-only) so kernel trap handlers remain accessible on Ring-0 entry
 * and completely inaccessible to Ring-3.
 *
 * W^X Policy:
 *   - Page 0 (0x40000000..0x40000FFF): Code/Rodata -> P | U (Read + Exec, NO Write)
 *   - Pages 1..N-1 (0x40001000..):     Data/Stack  -> P | W | U | NX (Read + Write, NO Exec)
 */

#define PTE_ADDR_MSK 0x000FFFFFFFFFF000ULL
#define PTE_DIR_U    (VMM_PTE_PRESENT | VMM_PTE_WRITABLE | VMM_PTE_USER)

#ifndef NCOS_HOST_TEST
extern uint64_t pml4_table[512];
extern uint64_t pdpt_table[512];

uint64_t vmm_kernel_cr3(void) {
    return (uint64_t)(uintptr_t)&pml4_table[0];
}

uint64_t vmm_read_cr3(void) {
    uint64_t val = 0U;
    __asm__ __volatile__("movq %%cr3, %0" : "=r"(val));
    return val;
}

void vmm_write_cr3(uint64_t cr3) {
    __asm__ __volatile__("movq %0, %%cr3" : : "r"(cr3) : "memory");
}
#endif

bool vmm_create_user_space(uint64_t phys_arena, size_t size_bytes, vmm_space_t *out) {
    uint64_t *pml4;
    uint64_t *pdpt;
    uint64_t *pd;
    uint64_t *pt;
    size_t num_pages;
    size_t i;

    if (!out || size_bytes == 0U || (phys_arena & 0xFFFULL) != 0U) {
        return false;
    }
    num_pages = (size_bytes + 4095U) / 4096U;
    if (num_pages == 0U || num_pages > 512U) {
        return false;
    }

    pml4 = (uint64_t *)pmm_alloc_page();
    pdpt = (uint64_t *)pmm_alloc_page();
    pd   = (uint64_t *)pmm_alloc_page();
    pt   = (uint64_t *)pmm_alloc_page();
    if (!pml4 || !pdpt || !pd || !pt) {
        if (pml4) (void)pmm_free_page(pml4);
        if (pdpt) (void)pmm_free_page(pdpt);
        if (pd)   (void)pmm_free_page(pd);
        if (pt)   (void)pmm_free_page(pt);
        return false;
    }

    kmemset(pml4, 0, 4096U);
    kmemset(pdpt, 0, 4096U);
    kmemset(pd,   0, 4096U);
    kmemset(pt,   0, 4096U);

    /* PML4[0] -> user PDPT */
    pml4[0] = ((uint64_t)(uintptr_t)pdpt & PTE_ADDR_MSK) | PTE_DIR_U;

#ifndef NCOS_HOST_TEST
    /* Share supervisor-only kernel first 1 GiB (PDPT[0]) for IDT/GDT/TSS/syscall entry */
    pdpt[0] = pdpt_table[0];
#endif

    /* PDPT[1] covers 0x40000000..0x7FFFFFFF (1 GiB..2 GiB) -> user PD -> user PT */
    pdpt[1] = ((uint64_t)(uintptr_t)pd & PTE_ADDR_MSK) | PTE_DIR_U;
    pd[0]   = ((uint64_t)(uintptr_t)pt & PTE_ADDR_MSK) | PTE_DIR_U;

    for (i = 0U; i < num_pages; i++) {
        uint64_t paddr = phys_arena + (uint64_t)i * 4096ULL;
        uint64_t flags = (i == 0U)
            ? (VMM_PTE_PRESENT | VMM_PTE_USER)
            : (VMM_PTE_PRESENT | VMM_PTE_WRITABLE | VMM_PTE_USER | VMM_PTE_NX);
        pt[i] = (paddr & PTE_ADDR_MSK) | flags;
    }

    out->cr3        = (uint64_t)(uintptr_t)pml4;
    out->pml4       = pml4;
    out->pdpt       = pdpt;
    out->pd         = pd;
    out->pt         = pt;
    out->user_vaddr = VMM_USER_VADDR;
    out->num_pages  = num_pages;
    return true;
}

void vmm_destroy_user_space(vmm_space_t *sp) {
    if (!sp) {
        return;
    }
    if (sp->pt)   (void)pmm_free_page(sp->pt);
    if (sp->pd)   (void)pmm_free_page(sp->pd);
    if (sp->pdpt) (void)pmm_free_page(sp->pdpt);
    if (sp->pml4) (void)pmm_free_page(sp->pml4);
    kmemset(sp, 0, sizeof(*sp));
}

bool vmm_translate(const vmm_space_t *sp, uint64_t vaddr, uint64_t *out_phys) {
    size_t pml4_i;
    size_t pdpt_i;
    size_t pd_i;
    size_t pt_i;
    uint64_t pte;

    if (!sp || !sp->pml4 || !sp->pdpt || !sp->pd || !sp->pt || !out_phys) {
        return false;
    }
    pml4_i = (size_t)((vaddr >> 39) & 0x1FFU);
    pdpt_i = (size_t)((vaddr >> 30) & 0x1FFU);
    pd_i   = (size_t)((vaddr >> 21) & 0x1FFU);
    pt_i   = (size_t)((vaddr >> 12) & 0x1FFU);

    if (pml4_i != 0U || (sp->pml4[0] & VMM_PTE_PRESENT) == 0U) {
        return false;
    }
    if (pdpt_i != 1U || (sp->pdpt[1] & VMM_PTE_PRESENT) == 0U) {
        return false;
    }
    if (pd_i != 0U || (sp->pd[0] & VMM_PTE_PRESENT) == 0U) {
        return false;
    }
    pte = sp->pt[pt_i];
    if ((pte & VMM_PTE_PRESENT) == 0U || (pte & VMM_PTE_USER) == 0U) {
        return false;
    }
    *out_phys = (pte & PTE_ADDR_MSK) | (vaddr & 0xFFFULL);
    return true;
}

bool vmm_page_flags(const vmm_space_t *sp, uint64_t vaddr, uint64_t *out_flags) {
    size_t pml4_i;
    size_t pdpt_i;
    size_t pd_i;
    size_t pt_i;
    uint64_t pte;

    if (!sp || !sp->pml4 || !sp->pdpt || !sp->pd || !sp->pt || !out_flags) {
        return false;
    }
    pml4_i = (size_t)((vaddr >> 39) & 0x1FFU);
    pdpt_i = (size_t)((vaddr >> 30) & 0x1FFU);
    pd_i   = (size_t)((vaddr >> 21) & 0x1FFU);
    pt_i   = (size_t)((vaddr >> 12) & 0x1FFU);

    if (pml4_i != 0U || pdpt_i != 1U || pd_i != 0U) {
        return false;
    }
    pte = sp->pt[pt_i];
    if ((pte & VMM_PTE_PRESENT) == 0U) {
        return false;
    }
    *out_flags = pte & ~PTE_ADDR_MSK;
    return true;
}

bool vmm_is_user_range(uint64_t addr, size_t len, bool write_access) {
    uint64_t lo = write_access ? (VMM_USER_VADDR + 4096ULL) : VMM_USER_VADDR;
    uint64_t hi = VMM_USER_VADDR + VMM_USER_WINDOW_SIZE;
    if (len == 0U) {
        return (addr >= lo && addr < hi);
    }
    if (addr < lo || addr >= hi) {
        return false;
    }
    return (uint64_t)len <= (hi - addr);
}
