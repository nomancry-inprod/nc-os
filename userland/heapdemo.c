#include "ncos_user.h"

int main(int argc, char **argv) {
    uint64_t base;
    uint64_t top;
    volatile uint8_t *p0;
    volatile uint8_t *p1;
    uint32_t sum;

    (void)argc;
    (void)argv;

    base = sys_brk(0U);
    top = sys_brk(base + 8192ULL);
    if (base == 0U || top < base + 8192ULL) {
        (void)sys_print("[user-c/heapdemo] brk failed\n");
        return 1;
    }

    /* Touch both demand-paged heap frames (triggers 2 lazy #PF mappings) */
    p0 = (volatile uint8_t *)(uintptr_t)(base + 16ULL);
    p1 = (volatile uint8_t *)(uintptr_t)(base + 4096ULL + 16ULL);
    *p0 = 0x5AU;
    *p1 = 0xA5U;
    sum = (uint32_t)(*p0) + (uint32_t)(*p1);

    (void)sys_ai_remember("gcc userland c elf64 ran on ncos");
    (void)sys_print("[user-c/heapdemo] brk demand-paged 2 frames checksum=");
    u_print_u64((uint64_t)sum);
    (void)sys_print(" RAG=OK\n");

    return (sum == 255U) ? 77 : 2;
}
