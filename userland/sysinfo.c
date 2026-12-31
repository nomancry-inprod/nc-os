#include "ncos_user.h"

int main(int argc, char **argv) {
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
    return 0;
}
