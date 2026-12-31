#include "ncos_user.h"

static void usage_bar(const char *label, uint64_t used, uint64_t total) {
    char bar[25];
    unsigned i;
    uint64_t filled = total ? used * 24U / total : 0U;
    uint64_t percent = total ? used * 100U / total : 0U;
    for (i = 0; i < 24U; ++i) {
        bar[i] = i < filled ? '#' : '-';
    }
    if (used && total && !filled) {
        bar[0] = '+';
    }
    bar[i] = '\0';
    sys_print(label);
    sys_print("[");
    sys_print(bar);
    sys_print("] ");
    if (total) {
        if (used && !percent) {
            sys_print("<1");
        } else {
            u_print_u64(percent);
        }
        sys_print("%  ");
    }
    u_print_u64(used);
    sys_print(" / ");
    u_print_u64(total);
    sys_print(" bytes\n");
}

int main(int argc, char **argv) {
    ncos_mem_stats_t stats;
    uint64_t pid = sys_getpid();
    uint64_t tasks = sys_active_tasks();
    uint64_t up = sys_uptime();

    (void)sys_print("[user-c/sysinfo] pid=");
    u_print_u64(pid);
    (void)sys_print(" tasks=");
    u_print_u64(tasks);
    (void)sys_print(" uptime_ms=");
    u_print_u64(up);
    (void)sys_print(" argc=");
    u_print_u64((uint64_t)(argc > 0 ? argc : 0));
    if (argc >= 2 && argv && argv[1]) {
        (void)sys_print(" arg1=");
        (void)sys_print(argv[1]);
    }
    (void)sys_print("\n");
    if (sys_mem_stats(&stats) == 0) {
        usage_bar("RAM (PMM)  ", stats.ram_used, stats.ram_total);
        usage_bar("Heap       ", stats.heap_used, stats.heap_total);
    } else {
        sys_print("Memory statistics unavailable\n");
    }
    return 0;
}
