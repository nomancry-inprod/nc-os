#include "ncos_user.h"

static void u64_to_dec(uint64_t val, char *buf) {
    size_t i = 0U;
    size_t j;
    if (val == 0U) {
        buf[0] = '0';
        buf[1] = '\0';
        return;
    }
    while (val > 0U && i < 20U) {
        buf[i++] = (char)('0' + (val % 10U));
        val /= 10U;
    }
    for (j = 0U; j < i / 2U; j++) {
        char tmp = buf[j];
        buf[j] = buf[i - 1U - j];
        buf[i - 1U - j] = tmp;
    }
    buf[i] = '\0';
}

int main(int argc, char **argv) {
    char pid_str[24];
    char ipc_buf[64];
    int64_t child_pid;
    int64_t child_rc;
    int64_t ipc_len;
    int64_t sleeper_pid;
    int64_t kill_ok;
    int64_t sleeper_rc;

    (void)argc;
    (void)argv;

    u64_to_dec(sys_getpid(), pid_str);
    ipc_buf[0] = '\0';

    child_pid = sys_spawn("/bin/worker.elf", pid_str);
    if (child_pid <= 0) {
        (void)sys_print("[user-c/spawndemo] spawn failed\n");
        return 1;
    }
    child_rc = sys_wait((uint64_t)child_pid);
    ipc_len = sys_ipc_recv(ipc_buf, sizeof(ipc_buf));

    sleeper_pid = sys_spawn("/bin/worker.elf", "sleep");
    kill_ok = (sleeper_pid > 0) ? sys_kill((uint64_t)sleeper_pid) : 0;
    sleeper_rc = (sleeper_pid > 0) ? sys_wait((uint64_t)sleeper_pid) : -1;

    (void)sys_print("[user-c/spawndemo] child=");
    u_print_u64((uint64_t)child_pid);
    (void)sys_print(" exit=");
    u_print_u64((uint64_t)(child_rc >= 0 ? child_rc : 0));
    (void)sys_print(" ipc=");
    (void)sys_print(ipc_len > 0 ? ipc_buf : "NONE");
    (void)sys_print(" killed=");
    u_print_u64((uint64_t)(sleeper_pid > 0 ? sleeper_pid : 0));
    (void)sys_print(" kcode=");
    if (sleeper_rc < 0) {
        (void)sys_print("-");
        u_print_u64((uint64_t)(-sleeper_rc));
    } else {
        u_print_u64((uint64_t)sleeper_rc);
    }
    (void)sys_print("\n");

    return (child_rc == 42 && ipc_len > 0 && kill_ok == 1 && sleeper_rc == -9) ? 0 : 2;
}
