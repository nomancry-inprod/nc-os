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

static int str_eq(const char *a, const char *b) {
    size_t i = 0U;
    if (!a || !b) {
        return 0;
    }
    while (a[i] != '\0' && b[i] != '\0') {
        if (a[i] != b[i]) {
            return 0;
        }
        i++;
    }
    return a[i] == b[i];
}

int main(int argc, char **argv) {
    uint64_t my_pid = sys_getpid();
    if (argc >= 2 && argv && argv[1] && str_eq(argv[1], "sleep")) {
        (void)sys_sleep(2000U);
        return 0;
    }
    if (argc >= 2 && argv && argv[1] && str_eq(argv[1], "shm")) {
        uint64_t shm_addr = sys_shm_map(777U);
        char *shm = (char *)(uintptr_t)shm_addr;
        const char *reply = "SHM_REPLY_CHILD_OK";
        size_t i = 0U;
        if (shm_addr == 0U || !str_eq(shm, "SHM_FROM_PARENT")) {
            return 1;
        }
        while (reply[i] != '\0') {
            shm[i] = reply[i];
            i++;
        }
        shm[i] = '\0';
        return 77;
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
