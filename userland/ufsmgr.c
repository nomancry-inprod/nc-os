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
    char cwd[64];
    int64_t fd;
    uint64_t sz = 0U;

    (void)argc;
    (void)argv;

    (void)sys_mkdir("/tmp/r3dir");
    if (sys_chdir("/tmp/r3dir") != 0) {
        (void)sys_print("[user-c/ufsmgr] chdir failed\n");
        return 1;
    }
    if (sys_getcwd(cwd, sizeof(cwd)) <= 0 || !str_eq(cwd, "/tmp/r3dir")) {
        (void)sys_print("[user-c/ufsmgr] getcwd mismatch\n");
        return 2;
    }
    fd = sys_open("/tmp/r3dir/note.txt", FD_O_WRONLY | FD_O_CREAT | FD_O_TRUNC);
    if (fd < 3) {
        (void)sys_print("[user-c/ufsmgr] open failed\n");
        return 3;
    }
    (void)sys_write((int)fd, "R3_FS_MGR_OK", 12U);
    (void)sys_close((int)fd);

    if (sys_stat("/tmp/r3dir/note.txt", &sz) != 1 || sz != 12U) {
        (void)sys_print("[user-c/ufsmgr] stat failed\n");
        return 4;
    }
    if (sys_unlink("/tmp/r3dir/note.txt") != 0) {
        (void)sys_print("[user-c/ufsmgr] unlink failed\n");
        return 5;
    }
    if (sys_stat("/tmp/r3dir/note.txt", &sz) != 0) {
        (void)sys_print("[user-c/ufsmgr] file still exists\n");
        return 6;
    }

    (void)sys_print("[user-c/ufsmgr] cwd=");
    (void)sys_print(cwd);
    (void)sys_print(" unlink=OK\n");
    return 0;
}
