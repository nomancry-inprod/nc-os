#include "ncos_user.h"

int main(int argc, char **argv) {
    int64_t in_fd;
    int64_t out_fd;
    char buf[512];
    int64_t r;
    uint64_t total = 0U;

    if (argc < 3 || !argv || !argv[1] || !argv[2]) {
        (void)sys_print("[user-c/ucp] usage: ucp <src> <dst>\n");
        return 1;
    }
    in_fd = sys_open(argv[1], FD_O_RDONLY);
    if (in_fd < 0) {
        (void)sys_print("[user-c/ucp] cannot open src\n");
        return 2;
    }
    out_fd = sys_open(argv[2], FD_O_WRONLY | FD_O_CREAT | FD_O_TRUNC);
    if (out_fd < 0) {
        (void)sys_close((int)in_fd);
        (void)sys_print("[user-c/ucp] cannot open dst\n");
        return 3;
    }
    while ((r = sys_read((int)in_fd, buf, sizeof(buf))) > 0) {
        if (sys_write((int)out_fd, buf, (size_t)r) != r) {
            (void)sys_close((int)in_fd);
            (void)sys_close((int)out_fd);
            (void)sys_print("[user-c/ucp] write failed\n");
            return 4;
        }
        total += (uint64_t)r;
    }
    (void)sys_close((int)in_fd);
    (void)sys_close((int)out_fd);
    (void)sys_print("[user-c/ucp] copied ");
    u_print_u64(total);
    (void)sys_print(" bytes\n");
    return 0;
}
