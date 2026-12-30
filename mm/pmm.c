#include "ncos.h"

#define PMM_BITMAP_WORDS (PMM_NUM_PAGES / 64U)

static uint8_t  g_pmm_pool[PMM_NUM_PAGES * PMM_PAGE_SIZE] __attribute__((aligned(4096)));
static uint64_t g_pmm_bitmap[PMM_BITMAP_WORDS];
static pmm_stats_t g_pmm_stats;
static bool     g_pmm_ready = false;

static bool pmm_bit_get(size_t idx) {
    return (g_pmm_bitmap[idx / 64U] & (1ULL << (idx % 64U))) != 0ULL;
}

static void pmm_bit_set(size_t idx) {
    g_pmm_bitmap[idx / 64U] |= (1ULL << (idx % 64U));
}

static void pmm_bit_clear(size_t idx) {
    g_pmm_bitmap[idx / 64U] &= ~(1ULL << (idx % 64U));
}

void pmm_init(void) {
    kmemset(g_pmm_bitmap, 0, sizeof(g_pmm_bitmap));
    kmemset(&g_pmm_stats, 0, sizeof(g_pmm_stats));
    g_pmm_stats.total_pages = PMM_NUM_PAGES;
    g_pmm_stats.free_pages  = PMM_NUM_PAGES;
    g_pmm_stats.used_pages  = 0U;
    g_pmm_ready = true;
}

void *pmm_alloc_page(void) {
    size_t i;
    if (!g_pmm_ready) {
        pmm_init();
    }
    for (i = 0; i < PMM_NUM_PAGES; i++) {
        if (!pmm_bit_get(i)) {
            void *ptr = (void *)&g_pmm_pool[i * PMM_PAGE_SIZE];
            pmm_bit_set(i);
            g_pmm_stats.used_pages++;
            g_pmm_stats.free_pages--;
            g_pmm_stats.alloc_ops++;
            kmemset(ptr, 0, PMM_PAGE_SIZE);
            return ptr;
        }
    }
    return NULL;
}

bool pmm_free_page(void *page_ptr) {
    uintptr_t addr = (uintptr_t)page_ptr;
    uintptr_t base = (uintptr_t)&g_pmm_pool[0];
    uintptr_t end  = base + (uintptr_t)(PMM_NUM_PAGES * PMM_PAGE_SIZE);
    size_t idx;

    if (!g_pmm_ready || page_ptr == NULL) {
        g_pmm_stats.bad_frees++;
        return false;
    }
    if (addr < base || addr >= end || ((addr - base) % PMM_PAGE_SIZE) != 0U) {
        g_pmm_stats.bad_frees++;
        return false;
    }

    idx = (size_t)((addr - base) / PMM_PAGE_SIZE);
    if (!pmm_bit_get(idx)) {
        g_pmm_stats.bad_frees++; /* Double-free guard */
        return false;
    }

    pmm_bit_clear(idx);
    g_pmm_stats.used_pages--;
    g_pmm_stats.free_pages++;
    g_pmm_stats.free_ops++;
    return true;
}

void pmm_get_stats(pmm_stats_t *out) {
    if (out) {
        *out = g_pmm_stats;
    }
}
