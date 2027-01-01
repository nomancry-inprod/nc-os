#include "ncos.h"

/*
 * NC-OS Per-Process 4-Level x86_64 Virtual Memory Manager
 * - CR3 Isolation + W^X / NX Protection
 * - Per-process independent physical frames (multi-process Ring-3)
 * - Lazy Demand Paging on #PF via SYS_BRK (0x40004000..0x40010000)
 */

#define PTE_ADDR_MSK      0x000FFFFFFFFFF000ULL
#define PTE_DIR_U         (VMM_PTE_PRESENT | VMM_PTE_WRITABLE | VMM_PTE_USER)
#define VMM_SHM_MAX_SLOTS 8U
#define VMM_SHM_PT_IDX    32U
#define VMM_MMAP_PT_BASE  48U

typedef struct {
    bool     used;
    uint32_t key;
    uint32_t refs;
    void    *page;
} vmm_shm_slot_t;

static vmm_shm_slot_t g_shm_slots[VMM_SHM_MAX_SLOTS];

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

static void vmm_invlpg(uint64_t vaddr) {
    __asm__ __volatile__("invlpg (%0)" : : "r"(vaddr) : "memory");
}
#endif

static bool vmm_alloc_tables(vmm_space_t *out) {
    uint64_t *pml4 = (uint64_t *)pmm_alloc_page();
    uint64_t *pdpt = (uint64_t *)pmm_alloc_page();
    uint64_t *pd   = (uint64_t *)pmm_alloc_page();
    uint64_t *pt   = (uint64_t *)pmm_alloc_page();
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

    pml4[0] = ((uint64_t)(uintptr_t)pdpt & PTE_ADDR_MSK) | PTE_DIR_U;
#ifndef NCOS_HOST_TEST
    pdpt[0] = pdpt_table[0];
    pdpt[4] = pdpt_table[4]; /* supervisor-only devices */
#endif
    pdpt[1] = ((uint64_t)(uintptr_t)pd & PTE_ADDR_MSK) | PTE_DIR_U;
    pd[0]   = ((uint64_t)(uintptr_t)pt & PTE_ADDR_MSK) | PTE_DIR_U;

    kmemset(out, 0, sizeof(*out));
    out->cr3        = (uint64_t)(uintptr_t)pml4;
    out->pml4       = pml4;
    out->pdpt       = pdpt;
    out->pd         = pd;
    out->pt         = pt;
    out->user_vaddr = VMM_USER_VADDR;
    out->brk_base   = VMM_USER_VADDR + VMM_USER_WINDOW_SIZE;
    out->brk_curr   = out->brk_base;
    out->brk_limit  = VMM_USER_VADDR + VMM_USER_BRK_MAX_SIZE;
    return true;
}

bool vmm_create_user_space(uint64_t phys_arena, size_t size_bytes, vmm_space_t *out) {
    size_t num_pages;
    size_t i;

    if (!out || size_bytes == 0U || (phys_arena & 0xFFFULL) != 0U) {
        return false;
    }
    num_pages = (size_bytes + 4095U) / 4096U;
    if (num_pages == 0U || num_pages > 512U) {
        return false;
    }
    if (!vmm_alloc_tables(out)) {
        return false;
    }

    for (i = 0U; i < num_pages; i++) {
        uint64_t paddr = phys_arena + (uint64_t)i * 4096ULL;
        uint64_t flags = (i == 0U)
            ? (VMM_PTE_PRESENT | VMM_PTE_USER)
            : (VMM_PTE_PRESENT | VMM_PTE_WRITABLE | VMM_PTE_USER | VMM_PTE_NX);
        out->pt[i] = (paddr & PTE_ADDR_MSK) | flags;
    }
    out->num_pages = num_pages;
    out->brk_base  = VMM_USER_VADDR + (uint64_t)num_pages * 4096ULL;
    out->brk_curr  = out->brk_base;
    return true;
}

bool vmm_create_user_space_pages(void *const *phys_pages, size_t num_pages, bool take_ownership, vmm_space_t *out) {
    size_t i;

    if (!out || !phys_pages || num_pages == 0U || num_pages > VMM_MAX_BASE_PAGES) {
        return false;
    }
    for (i = 0U; i < num_pages; i++) {
        if (!phys_pages[i] || (((uint64_t)(uintptr_t)phys_pages[i]) & 0xFFFULL) != 0U) {
            return false;
        }
    }
    if (!vmm_alloc_tables(out)) {
        return false;
    }

    for (i = 0U; i < num_pages; i++) {
        uint64_t paddr = (uint64_t)(uintptr_t)phys_pages[i];
        uint64_t flags = (i == 0U)
            ? (VMM_PTE_PRESENT | VMM_PTE_USER)
            : (VMM_PTE_PRESENT | VMM_PTE_WRITABLE | VMM_PTE_USER | VMM_PTE_NX);
        out->pt[i] = (paddr & PTE_ADDR_MSK) | flags;
        out->base_pages[i] = phys_pages[i];
    }
    out->num_pages       = num_pages;
    out->owns_base_pages = take_ownership;
    out->brk_base        = VMM_USER_VADDR + (uint64_t)num_pages * 4096ULL;
    out->brk_curr        = out->brk_base;
    return true;
}

uint64_t vmm_brk(vmm_space_t *sp, uint64_t new_brk) {
    if (!sp) {
        return 0U;
    }
    if (new_brk == 0U) {
        return sp->brk_curr;
    }
    if (new_brk < sp->brk_base || new_brk > sp->brk_limit) {
        return sp->brk_curr;
    }
    sp->brk_curr = new_brk;
    return sp->brk_curr;
}

bool vmm_handle_demand_pf(vmm_space_t *sp, uint64_t fault_vaddr, uint64_t err_code) {
    size_t pt_i;
    void *page;
    uint64_t paddr;

    if (!sp || !sp->pt) {
        return false;
    }
    /* Only handle Not-Present (P=0) faults within [brk_base, brk_curr) */
    if ((err_code & 1ULL) != 0U) {
        return false;
    }
    if (fault_vaddr < sp->brk_base || fault_vaddr >= sp->brk_curr) {
        return false;
    }
    pt_i = (size_t)((fault_vaddr - VMM_USER_VADDR) >> 12);
    if (pt_i < sp->num_pages || pt_i >= 512U) {
        return false;
    }
    if ((sp->pt[pt_i] & VMM_PTE_PRESENT) != 0U) {
        return false;
    }
    page = pmm_alloc_page();
    if (!page) {
        return false;
    }
    kmemset(page, 0, 4096U);
    paddr = (uint64_t)(uintptr_t)page;
    sp->pt[pt_i] = (paddr & PTE_ADDR_MSK)
                 | VMM_PTE_PRESENT | VMM_PTE_WRITABLE | VMM_PTE_USER | VMM_PTE_NX;
    sp->demand_pages++;
#ifndef NCOS_HOST_TEST
    vmm_invlpg(fault_vaddr & ~0xFFFULL);
#endif
    return true;
}

uint64_t vmm_shm_map(vmm_space_t *sp, uint32_t key) {
    size_t i;
    int free_idx = -1;
    int found_idx = -1;
    uint64_t paddr;

    if (!sp || !sp->pt || key == 0U) {
        return 0U;
    }
    if (sp->shm_mapped) {
        if (sp->shm_key == key) {
            return VMM_USER_SHM_VADDR;
        }
        vmm_shm_unmap(sp);
    }
    for (i = 0U; i < VMM_SHM_MAX_SLOTS; i++) {
        if (g_shm_slots[i].used && g_shm_slots[i].key == key) {
            found_idx = (int)i;
            break;
        }
        if (!g_shm_slots[i].used && free_idx < 0) {
            free_idx = (int)i;
        }
    }
    if (found_idx < 0) {
        void *page;
        if (free_idx < 0) {
            return 0U;
        }
        page = pmm_alloc_page();
        if (!page) {
            return 0U;
        }
        kmemset(page, 0, 4096U);
        g_shm_slots[free_idx].used = true;
        g_shm_slots[free_idx].key  = key;
        g_shm_slots[free_idx].refs = 0U;
        g_shm_slots[free_idx].page = page;
        found_idx = free_idx;
    }
    g_shm_slots[found_idx].refs++;
    paddr = (uint64_t)(uintptr_t)g_shm_slots[found_idx].page;
    sp->pt[VMM_SHM_PT_IDX] = (paddr & PTE_ADDR_MSK)
                           | VMM_PTE_PRESENT | VMM_PTE_WRITABLE | VMM_PTE_USER | VMM_PTE_NX;
    sp->shm_mapped = true;
    sp->shm_key    = key;
#ifndef NCOS_HOST_TEST
    vmm_invlpg(VMM_USER_SHM_VADDR);
#endif
    return VMM_USER_SHM_VADDR;
}

void vmm_shm_unmap(vmm_space_t *sp) {
    size_t i;
    if (!sp || !sp->shm_mapped) {
        return;
    }
    if (sp->pt) {
        sp->pt[VMM_SHM_PT_IDX] = 0U;
#ifndef NCOS_HOST_TEST
        vmm_invlpg(VMM_USER_SHM_VADDR);
#endif
    }
    for (i = 0U; i < VMM_SHM_MAX_SLOTS; i++) {
        if (g_shm_slots[i].used && g_shm_slots[i].key == sp->shm_key) {
            if (g_shm_slots[i].refs > 0U) {
                g_shm_slots[i].refs--;
            }
            if (g_shm_slots[i].refs == 0U) {
                if (g_shm_slots[i].page) {
                    (void)pmm_free_page(g_shm_slots[i].page);
                }
                kmemset(&g_shm_slots[i], 0, sizeof(g_shm_slots[i]));
            }
            break;
        }
    }
    sp->shm_mapped = false;
    sp->shm_key    = 0U;
}

size_t vmm_shm_active_count(void) {
    size_t i;
    size_t count = 0U;
    for (i = 0U; i < VMM_SHM_MAX_SLOTS; i++) {
        if (g_shm_slots[i].used && g_shm_slots[i].refs > 0U) {
            count++;
        }
    }
    return count;
}

uint64_t vmm_mmap(vmm_space_t *sp, size_t len) {
    size_t npages;
    size_t start;
    size_t i;
    void *alloced[VMM_USER_MMAP_PAGES];

    if (!sp || !sp->pt || len == 0U || len > (size_t)VMM_USER_MMAP_PAGES * 4096U) {
        return 0U;
    }
    npages = (len + 4095U) / 4096U;
    for (start = 0U; start + npages <= VMM_USER_MMAP_PAGES; start++) {
        bool fits = true;
        for (i = 0U; i < npages; i++) {
            if ((sp->mmap_bitmap & (uint8_t)(1U << (start + i))) != 0U) {
                fits = false;
                break;
            }
        }
        if (fits) {
            for (i = 0U; i < npages; i++) {
                alloced[i] = pmm_alloc_page();
                if (!alloced[i]) {
                    size_t j;
                    for (j = 0U; j < i; j++) {
                        (void)pmm_free_page(alloced[j]);
                    }
                    return 0U;
                }
            }
            for (i = 0U; i < npages; i++) {
                uint64_t vaddr = VMM_USER_MMAP_BASE + (uint64_t)(start + i) * 4096ULL;
                uint64_t paddr = (uint64_t)(uintptr_t)alloced[i];
                kmemset(alloced[i], 0, 4096U);
                sp->pt[VMM_MMAP_PT_BASE + start + i] =
                    (paddr & PTE_ADDR_MSK) | VMM_PTE_PRESENT | VMM_PTE_WRITABLE | VMM_PTE_USER | VMM_PTE_NX;
                sp->mmap_bitmap |= (uint8_t)(1U << (start + i));
#ifndef NCOS_HOST_TEST
                vmm_invlpg(vaddr);
#else
                (void)vaddr;
#endif
            }
            return VMM_USER_MMAP_BASE + (uint64_t)start * 4096ULL;
        }
    }
    return 0U;
}

bool vmm_munmap(vmm_space_t *sp, uint64_t addr, size_t len) {
    size_t start;
    size_t npages;
    size_t i;

    if (!sp || !sp->pt || len == 0U || (addr & 0xFFFULL) != 0U || addr < VMM_USER_MMAP_BASE) {
        return false;
    }
    start = (size_t)((addr - VMM_USER_MMAP_BASE) >> 12);
    npages = (len + 4095U) / 4096U;
    if (start >= VMM_USER_MMAP_PAGES || npages == 0U || start + npages > VMM_USER_MMAP_PAGES) {
        return false;
    }
    for (i = 0U; i < npages; i++) {
        if ((sp->mmap_bitmap & (uint8_t)(1U << (start + i))) == 0U) {
            return false;
        }
    }
    for (i = 0U; i < npages; i++) {
        uint64_t pte = sp->pt[VMM_MMAP_PT_BASE + start + i];
        uint64_t vaddr = VMM_USER_MMAP_BASE + (uint64_t)(start + i) * 4096ULL;
        if ((pte & VMM_PTE_PRESENT) != 0U) {
            (void)pmm_free_page((void *)(uintptr_t)(pte & PTE_ADDR_MSK));
        }
        sp->pt[VMM_MMAP_PT_BASE + start + i] = 0U;
        sp->mmap_bitmap &= (uint8_t)~(1U << (start + i));
#ifndef NCOS_HOST_TEST
        vmm_invlpg(vaddr);
#else
        (void)vaddr;
#endif
    }
    return true;
}

void vmm_destroy_user_space(vmm_space_t *sp) {
    size_t i;
    if (!sp) {
        return;
    }
    vmm_shm_unmap(sp);
    if (sp->pt && sp->mmap_bitmap != 0U) {
        for (i = 0U; i < VMM_USER_MMAP_PAGES; i++) {
            if ((sp->mmap_bitmap & (uint8_t)(1U << i)) != 0U) {
                uint64_t pte = sp->pt[VMM_MMAP_PT_BASE + i];
                if ((pte & VMM_PTE_PRESENT) != 0U) {
                    (void)pmm_free_page((void *)(uintptr_t)(pte & PTE_ADDR_MSK));
                }
                sp->pt[VMM_MMAP_PT_BASE + i] = 0U;
            }
        }
        sp->mmap_bitmap = 0U;
    }
    /* Free any lazily demand-paged heap frames */
    if (sp->pt) {
        size_t max_pt = (size_t)((sp->brk_limit - VMM_USER_VADDR) >> 12);
        if (max_pt > 512U) {
            max_pt = 512U;
        }
        for (i = sp->num_pages; i < max_pt; i++) {
            if ((sp->pt[i] & VMM_PTE_PRESENT) != 0U) {
                void *page = (void *)(uintptr_t)(sp->pt[i] & PTE_ADDR_MSK);
                (void)pmm_free_page(page);
                sp->pt[i] = 0U;
            }
        }
    }
    if (sp->owns_base_pages) {
        for (i = 0U; i < sp->num_pages && i < VMM_MAX_BASE_PAGES; i++) {
            if (sp->base_pages[i]) {
                (void)pmm_free_page(sp->base_pages[i]);
                sp->base_pages[i] = NULL;
            }
        }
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

bool vmm_is_user_range_space(const vmm_space_t *sp, uint64_t addr, size_t len, bool write_access) {
    if (sp && sp->shm_mapped && addr >= VMM_USER_SHM_VADDR && addr < VMM_USER_SHM_VADDR + 4096ULL) {
        if (len == 0U) {
            return true;
        }
        return (uint64_t)len <= (VMM_USER_SHM_VADDR + 4096ULL - addr);
    }
    if (sp && sp->mmap_bitmap != 0U &&
        addr >= VMM_USER_MMAP_BASE &&
        addr < VMM_USER_MMAP_BASE + (uint64_t)VMM_USER_MMAP_PAGES * 4096ULL) {
        uint64_t end = (len == 0U) ? (addr + 1ULL) : (addr + (uint64_t)len);
        uint64_t max_end = VMM_USER_MMAP_BASE + (uint64_t)VMM_USER_MMAP_PAGES * 4096ULL;
        size_t p_start;
        size_t p_end;
        size_t pi;
        if (end < addr || end > max_end) {
            return false;
        }
        p_start = (size_t)((addr - VMM_USER_MMAP_BASE) >> 12);
        p_end   = (size_t)(((end - 1ULL) - VMM_USER_MMAP_BASE) >> 12);
        for (pi = p_start; pi <= p_end; pi++) {
            if ((sp->mmap_bitmap & (uint8_t)(1U << pi)) == 0U) {
                return false;
            }
        }
        return true;
    }
    uint64_t lo = write_access ? (VMM_USER_VADDR + 4096ULL) : VMM_USER_VADDR;
    uint64_t hi = (sp && sp->brk_curr >= VMM_USER_VADDR + VMM_USER_WINDOW_SIZE)
        ? sp->brk_curr
        : (VMM_USER_VADDR + VMM_USER_WINDOW_SIZE);
    if (len == 0U) {
        return (addr >= lo && addr < hi);
    }
    if (addr < lo || addr >= hi) {
        return false;
    }
    return (uint64_t)len <= (hi - addr);
}

bool vmm_is_user_range(uint64_t addr, size_t len, bool write_access) {
    return vmm_is_user_range_space(NULL, addr, len, write_access);
}
