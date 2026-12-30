#include "ncos.h"

#define KHEAP_MAGIC_ALLOC 0x4E434F53U
#define KHEAP_MAGIC_FREE  0x534F434EU
#define KHEAP_ALIGN       16U

typedef struct heap_block {
    uint32_t           magic;
    uint32_t           reserved;
    size_t             size; /* Payload size in bytes */
    struct heap_block *next;
} heap_block_t;

static uint8_t       g_heap_arena[KHEAP_SIZE] __attribute__((aligned(16)));
static heap_block_t *g_heap_head = NULL;
static kheap_stats_t g_stats;
static bool          g_heap_ready = false;

static size_t align16(size_t n) {
    if (n > SIZE_MAX - (KHEAP_ALIGN - 1U)) {
        return 0;
    }
    return (n + (KHEAP_ALIGN - 1U)) & ~(size_t)(KHEAP_ALIGN - 1U);
}

static bool ptr_in_arena(const void *p) {
    uintptr_t addr = (uintptr_t)p;
    uintptr_t lo   = (uintptr_t)&g_heap_arena[0];
    uintptr_t hi   = lo + KHEAP_SIZE;
    return (addr >= lo) && (addr < hi);
}

void kheap_init(void) {
    kmemset(&g_stats, 0, sizeof(g_stats));
    g_heap_head = (heap_block_t *)(void *)&g_heap_arena[0];
    g_heap_head->magic    = KHEAP_MAGIC_FREE;
    g_heap_head->reserved = 0U;
    g_heap_head->size     = KHEAP_SIZE - sizeof(heap_block_t);
    g_heap_head->next     = NULL;

    g_stats.total_bytes = g_heap_head->size;
    g_stats.free_bytes  = g_heap_head->size;
    g_stats.used_bytes  = 0;
    g_heap_ready = true;
}

void *kmalloc(size_t size) {
    heap_block_t *cur;
    size_t req;

    if (!g_heap_ready) {
        kheap_init();
    }
    if (size == 0 || size > KHEAP_SIZE) {
        g_stats.failed_allocs++;
        return NULL;
    }
    req = align16(size);
    if (req == 0 || req > KHEAP_SIZE) {
        g_stats.failed_allocs++;
        return NULL;
    }

    cur = g_heap_head;
    while (cur != NULL) {
        if (cur->magic != KHEAP_MAGIC_FREE && cur->magic != KHEAP_MAGIC_ALLOC) {
            g_stats.canary_errors++;
            g_stats.failed_allocs++;
            return NULL;
        }
        if (cur->magic == KHEAP_MAGIC_FREE && cur->size >= req) {
            if (cur->size >= req + sizeof(heap_block_t) + KHEAP_ALIGN) {
                uint8_t *raw = (uint8_t *)(void *)cur;
                heap_block_t *split = (heap_block_t *)(void *)(raw + sizeof(heap_block_t) + req);
                split->magic    = KHEAP_MAGIC_FREE;
                split->reserved = 0U;
                split->size     = cur->size - req - sizeof(heap_block_t);
                split->next     = cur->next;
                cur->size       = req;
                cur->next       = split;
                g_stats.free_bytes -= sizeof(heap_block_t);
            }
            cur->magic = KHEAP_MAGIC_ALLOC;
            g_stats.used_bytes += cur->size;
            g_stats.free_bytes -= cur->size;
            g_stats.alloc_count++;
            return (void *)((uint8_t *)(void *)cur + sizeof(heap_block_t));
        }
        cur = cur->next;
    }

    g_stats.failed_allocs++;
    return NULL;
}

void *kcalloc(size_t count, size_t elem_size) {
    size_t total;
    void *p;
    if (count == 0 || elem_size == 0) {
        g_stats.failed_allocs++;
        return NULL;
    }
    if (count > SIZE_MAX / elem_size) {
        g_stats.failed_allocs++;
        return NULL;
    }
    total = count * elem_size;
    p = kmalloc(total);
    if (p) {
        kmemset(p, 0, total);
    }
    return p;
}

static void kheap_coalesce(void) {
    heap_block_t *cur = g_heap_head;
    while (cur != NULL && cur->next != NULL) {
        if (cur->magic == KHEAP_MAGIC_FREE && cur->next->magic == KHEAP_MAGIC_FREE) {
            cur->size += sizeof(heap_block_t) + cur->next->size;
            cur->next  = cur->next->next;
            g_stats.free_bytes += sizeof(heap_block_t);
        } else {
            cur = cur->next;
        }
    }
}

bool kfree(void *ptr) {
    heap_block_t *blk;
    heap_block_t *cur;
    bool found = false;

    if (!g_heap_ready || ptr == NULL) {
        g_stats.bad_frees++;
        return false;
    }
    if (!ptr_in_arena(ptr) || ((uintptr_t)ptr < (uintptr_t)&g_heap_arena[0] + sizeof(heap_block_t))) {
        g_stats.bad_frees++;
        return false;
    }

    blk = (heap_block_t *)(void *)((uint8_t *)ptr - sizeof(heap_block_t));

    /* Walk list to verify blk is a genuine block header (prevents arbitrary pointer free) */
    cur = g_heap_head;
    while (cur != NULL) {
        if (cur == blk) {
            found = true;
            break;
        }
        cur = cur->next;
    }
    if (!found || blk->magic != KHEAP_MAGIC_ALLOC) {
        g_stats.bad_frees++;
        return false;
    }

    blk->magic = KHEAP_MAGIC_FREE;
    g_stats.used_bytes -= blk->size;
    g_stats.free_bytes += blk->size;
    g_stats.free_count++;
    kheap_coalesce();
    return true;
}

bool kheap_verify(void) {
    heap_block_t *cur = g_heap_head;
    size_t seen = 0;
    if (!g_heap_ready) {
        return false;
    }
    while (cur != NULL) {
        if (!ptr_in_arena(cur)) {
            g_stats.canary_errors++;
            return false;
        }
        if (cur->magic != KHEAP_MAGIC_ALLOC && cur->magic != KHEAP_MAGIC_FREE) {
            g_stats.canary_errors++;
            return false;
        }
        seen++;
        if (seen > 65536U) {
            return false;
        }
        cur = cur->next;
    }
    return true;
}

void kheap_get_stats(kheap_stats_t *out) {
    if (out) {
        *out = g_stats;
    }
}
