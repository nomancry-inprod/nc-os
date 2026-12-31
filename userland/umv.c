#include "ncos_user.h"

int main(int argc, char **argv) {
    if (argc < 3 || !argv || !argv[1] || !argv[2]) {
        (void)sys_print("[user-c/umv] usage: umv <src> <dst>\n");
        return 1;
    }
    if (sys_rename(argv[1], argv[2]) != 0) {
        (void)sys_print("[user-c/umv] rename failed\n");
        return 2;
    }
    (void)sys_print("[user-c/umv] ");
    (void)sys_print(argv[1]);
    (void)sys_print(" -> ");
    (void)sys_print(argv[2]);
    (void)sys_print("\n");
    return 0;
}
