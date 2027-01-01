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
    static char data[2048];
    size_t total = 0U;
    uint64_t max_lines = 5U;
    int fd = 0;
    bool close_fd = false;
    int64_t r;
    size_t start = 0U;
    uint64_t seen = 0U;
    size_t i;

    if (argc >= 2 && argv && argv[1]) {
        uint64_t n = parse_num(argv[1]);
        if (n > 0U) {
            max_lines = n;
            if (argc >= 3 && argv[2]) {
                fd = (int)sys_open(argv[2], FD_O_RDONLY);
                if (fd < 0) {
                    (void)sys_print("[user-c/utail] cannot open file\n");
                    return 1;
                }
                close_fd = true;
            }
        } else {
            fd = (int)sys_open(argv[1], FD_O_RDONLY);
            if (fd < 0) {
                (void)sys_print("[user-c/utail] cannot open file\n");
                return 1;
            }
            close_fd = true;
        }
    }

    while (total + 1U < sizeof(data)) {
        r = sys_read(fd, data + total, sizeof(data) - 1U - total);
        if (r <= 0) {
            break;
        }
        total += (size_t)r;
    }
    if (close_fd) {
        (void)sys_close(fd);
    }
    if (total == 0U) {
        return 0;
    }

    i = total;
    if (i > 0U && data[i - 1U] == '\n') {
        i--;
    }
    while (i > 0U) {
        i--;
        if (data[i] == '\n') {
            seen++;
            if (seen == max_lines) {
                start = i + 1U;
                break;
            }
        }
    }
    (void)sys_write(1, data + start, total - start);
    return 0;
}
