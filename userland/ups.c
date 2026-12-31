#include "ncos_user.h"

static const char *state_name(uint32_t st) {
    if (st == 1U) return "READY   ";
    if (st == 2U) return "RUNNING ";
    if (st == 3U) return "SLEEPING";
    if (st == 4U) return "ZOMBIE  ";
    return "UNUSED  ";
}

static void print_u64_col(uint64_t val, uint32_t width) {
    uint64_t tmp = val;
    uint32_t digits = 1U;
    uint32_t i;
    while (tmp >= 10ULL) {
        tmp /= 10ULL;
        digits++;
    }
    u_print_u64(val);
    for (i = digits; i < width; i++) {
        (void)sys_print(" ");
    }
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
    (void)sys_print("PID  PPID STATE    PRIO NAME\n");
    for (i = 0; i < n; i++) {
        print_u64_col((uint64_t)procs[i].pid, 5U);
        print_u64_col((uint64_t)procs[i].ppid, 5U);
        (void)sys_print(state_name(procs[i].state));
        (void)sys_print(" ");
        print_u64_col((uint64_t)procs[i].priority, 5U);
        (void)sys_print(procs[i].name);
        (void)sys_print("\n");
    }
    return 0;
}
