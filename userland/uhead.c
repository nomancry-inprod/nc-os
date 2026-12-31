#include "ncos_user.h"

static uint64_t parse_num(const char *s) {
    uint64_t v = 0U;
    size_t i = 0U;
    if (!s || s[0] < '0' || s[0] > '9') {
        return 0U;
    }
    while (s[i] >= '0' && s[i] <= '9') {
        v = v * 10U + (uint64_t)(s[i] - '0');
        i++;
    }
    return v;
}

int main(int argc, char **argv) {
    uint64_t max_lines = 5U;
    int fd = 0;
    bool close_fd = false;
    char buf[512];
    uint64_t lines = 0U;
    int64_t r;

    if (argc >= 2 && argv && argv[1]) {
        uint64_t n = parse_num(argv[1]);
        if (n > 0U) {
            max_lines = n;
            if (argc >= 3 && argv[2]) {
                fd = (int)sys_open(argv[2], FD_O_RDONLY);
                if (fd < 0) {
                    (void)sys_print("[user-c/uhead] cannot open file\n");
                    return 1;
                }
                close_fd = true;
            }
        } else {
            fd = (int)sys_open(argv[1], FD_O_RDONLY);
            if (fd < 0) {
                (void)sys_print("[user-c/uhead] cannot open file\n");
                return 1;
            }
            close_fd = true;
        }
    }

    while (lines < max_lines) {
        int64_t i;
        r = sys_read(fd, buf, sizeof(buf) - 1U);
        if (r <= 0) {
            break;
        }
        for (i = 0; i < r && lines < max_lines; i++) {
            char ch = buf[i];
            (void)sys_write(1, &ch, 1U);
            if (ch == '\n') {
                lines++;
            }
        }
    }
    if (close_fd) {
        (void)sys_close(fd);
    }
    return 0;
}
