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
    uint64_t shm_addr;
    char *shm;
    int64_t child_pid;
    int64_t child_rc;

    (void)argc;
    (void)argv;

    shm_addr = sys_shm_map(777U);
    if (shm_addr == 0U) {
        (void)sys_print("[user-c/shmdemo] shm_map failed\n");
        return 1;
    }
    shm = (char *)(uintptr_t)shm_addr;
    u_strcpy(shm, "SHM_FROM_PARENT");

    child_pid = sys_spawn("/bin/worker.elf", "shm");
    if (child_pid <= 0) {
        (void)sys_print("[user-c/shmdemo] spawn failed\n");
        return 2;
    }
    child_rc = sys_wait((uint64_t)child_pid);

    (void)sys_print("[user-c/shmdemo] child=");
    u_print_u64((uint64_t)child_pid);
    (void)sys_print(" rc=");
    u_print_u64((uint64_t)(child_rc >= 0 ? child_rc : 0));
    (void)sys_print(" shm=");
    (void)sys_print(shm);
    (void)sys_print("\n");

    return (child_rc == 77 && shm[0] == 'S' && shm[4] == 'R') ? 0 : 3;
}
