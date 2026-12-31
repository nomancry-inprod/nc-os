#include "ncos_user.h"

int main(int argc, char **argv) {
    static char buf[1024];
    int fd = 0;
    int close_fd = 0;
    int64_t n;

    if (argc >= 2 && argv && argv[1] && argv[1][0] != '\0') {
        int64_t opened = sys_open(argv[1], 0U);
        if (opened < 0) {
            (void)sys_print("[ucat] cannot open: ");
            (void)sys_print(argv[1]);
            (void)sys_print("\n");
            return 1;
        }
        fd = (int)opened;
        close_fd = 1;
    }

    for (;;) {
        n = sys_read(fd, buf, sizeof(buf));
        if (n <= 0) {
            break;
        }
        (void)sys_write(1, buf, (size_t)n);
    }

    if (close_fd) {
        (void)sys_close(fd);
    }
    return 0;
}
