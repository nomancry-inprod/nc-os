#include "ncos_user.h"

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
    if (argc >= 2 && argv && argv[1] && str_eq(argv[1], "child")) {
        int tries;
        for (tries = 0; tries < 40; tries++) {
            uint32_t mask = sys_sigpoll();
            if ((mask & (1U << SIG_USR1)) != 0U) {
                (void)sys_print("[user-c/usig] caught SIGUSR1!\n");
                return 10;
            }
            (void)sys_sleep(50U);
        }
        (void)sys_print("[user-c/usig] timeout waiting for SIGUSR1\n");
        return 1;
    }

    {
        int64_t child_pid = sys_spawn("/bin/usig.elf", "child");
        int64_t rc;
        if (child_pid <= 0) {
            (void)sys_print("[user-c/usig] spawn failed\n");
            return 2;
        }
        (void)sys_sleep(80U);
        if (sys_sigsend((uint64_t)child_pid, SIG_USR1) == 0U) {
            (void)sys_print("[user-c/usig] sigsend failed\n");
            return 3;
        }
        rc = sys_wait((uint64_t)child_pid);
        (void)sys_print("[user-c/usig] parent sent SIGUSR1 to child=");
        u_print_u64((uint64_t)child_pid);
        (void)sys_print(" rc=");
        u_print_u64((uint64_t)(rc >= 0 ? rc : 0));
        (void)sys_print("\n");
        return (rc == 10) ? 0 : 4;
    }
}
