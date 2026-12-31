#include "ncos_user.h"

static const char *state_name(uint32_t st) {
    if (st == 1U) return "READY   ";
    if (st == 2U) return "RUNNING ";
    if (st == 3U) return "SLEEPING";
    if (st == 4U) return "ZOMBIE  ";
    return "UNUSED  ";
}

int main(int argc, char **argv) {
    ncos_proc_info_t procs[12];
    int64_t n;
    int64_t i;

    (void)argc;
    (void)argv;

    n = sys_ps(procs, 12U);
    if (n <= 0) {
        (void)sys_print("[user-c/ups] sys_ps failed\n");
        return 1;
    }
    (void)sys_print("PID PPID STATE    PRIO NAME\n");
    for (i = 0; i < n; i++) {
        u_print_u64((uint64_t)procs[i].pid);
        (void)sys_print("   ");
        u_print_u64((uint64_t)procs[i].ppid);
        (void)sys_print("    ");
        (void)sys_print(state_name(procs[i].state));
        (void)sys_print(" ");
        u_print_u64((uint64_t)procs[i].priority);
        (void)sys_print("   ");
        (void)sys_print(procs[i].name);
        (void)sys_print("\n");
    }
    return 0;
}
