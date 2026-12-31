#include "ncos_user.h"

int main(int argc, char **argv) {
    const char *query = (argc >= 2 && argv && argv[1]) ? argv[1] : "check memory heap";
    char intent[32];
    char fact[96];
    char ipc_buf[64];
    int64_t conf;
    int64_t score;
    int64_t ipc_len;
    uint64_t my_pid = sys_getpid();

    intent[0] = '\0';
    fact[0] = '\0';
    ipc_buf[0] = '\0';

    conf = sys_ai_ask(query, intent, sizeof(intent));
    score = sys_ai_recall("int 0x80", fact, sizeof(fact));

    (void)sys_ipc_send(my_pid, 42U, "ring3_ipc_ok");
    ipc_len = sys_ipc_recv(ipc_buf, sizeof(ipc_buf));

    (void)sys_print("[user-c/aiclient] intent=");
    (void)sys_print(intent);
    (void)sys_print(" conf=");
    u_print_u64((uint64_t)(conf > 0 ? conf : 0));
    (void)sys_print("% ipc=");
    (void)sys_print(ipc_len > 0 ? ipc_buf : "NONE");
    if (score > 0 && fact[0] != '\0') {
        (void)sys_print(" recall=");
        (void)sys_print(fact);
    }
    (void)sys_print("\n");

    return (conf >= 0 && ipc_len > 0) ? 0 : 1;
}
