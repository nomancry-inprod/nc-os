#include "ncos_user.h"

static uint64_t parse_u64(const char *s) {
    uint64_t v = 0U;
    size_t i = 0U;
    if (!s) {
        return 0U;
    }
    while (s[i] >= '0' && s[i] <= '9') {
        v = v * 10U + (uint64_t)(s[i] - '0');
        i++;
    }
    return v;
}

int main(int argc, char **argv) {
    uint64_t my_pid = sys_getpid();
    if (argc >= 2 && argv && argv[1] &&
        argv[1][0] == 's' && argv[1][1] == 'l' && argv[1][2] == 'e' &&
        argv[1][3] == 'e' && argv[1][4] == 'p' && argv[1][5] == '\0') {
        (void)sys_sleep(2000U);
        return 0;
    }
    if (argc >= 2 && argv && argv[1]) {
        uint64_t parent_pid = parse_u64(argv[1]);
        (void)sys_ipc_send(parent_pid, 99U, "worker_pong_ok");
        (void)sys_print("[user-c/worker] pid=");
        u_print_u64(my_pid);
        (void)sys_print(" replied_to=");
        u_print_u64(parent_pid);
        (void)sys_print("\n");
        return 42;
    }
    (void)sys_print("[user-c/worker] pid=");
    u_print_u64(my_pid);
    (void)sys_print(" standalone\n");
    return 42;
}
