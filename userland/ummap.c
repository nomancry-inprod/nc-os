#include "ncos_user.h"

static void u_strcpy(char *dst, const char *src) {
    size_t i = 0U;
    while (src[i] != '\0') {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

int main(int argc, char **argv) {
    uint64_t a0;
    char *p0;
    char *p1;

    (void)argc;
    (void)argv;

    if (sys_mmap(0U) != 0U || sys_mmap(32768U) != 0U) {
        (void)sys_print("[user-c/ummap] negative guard failed\n");
        return 1;
    }

    a0 = sys_mmap(8192U);
    if (a0 == 0U) {
        (void)sys_print("[user-c/ummap] mmap 8192 failed\n");
        return 2;
    }
    p0 = (char *)(uintptr_t)a0;
    p1 = (char *)(uintptr_t)(a0 + 4096ULL);
    u_strcpy(p0, "MMAP_P0_OK");
    u_strcpy(p1, "MMAP_P1_OK");

    (void)sys_print("[user-c/ummap] ");
    (void)sys_print(p0);
    (void)sys_print(" ");
    (void)sys_print(p1);
    (void)sys_print("\n");

    if (sys_munmap(a0, 8192U) != 0) {
        (void)sys_print("[user-c/ummap] munmap failed\n");
        return 3;
    }
    if (sys_munmap(a0, 8192U) == 0) {
        (void)sys_print("[user-c/ummap] double munmap should fail\n");
        return 4;
    }
    return 0;
}
