#include "ncos_user.h"

#define SORT_MAX_LINES 48U

static int line_cmp(const char *a, size_t alen, const char *b, size_t blen) {
    size_t i = 0U;
    while (i < alen && i < blen) {
        if ((unsigned char)a[i] != (unsigned char)b[i]) {
            return ((unsigned char)a[i] < (unsigned char)b[i]) ? -1 : 1;
        }
        i++;
    }
    if (alen == blen) return 0;
    return (alen < blen) ? -1 : 1;
}

int main(int argc, char **argv) {
    static char data[2048];
    const char *ptrs[SORT_MAX_LINES];
    size_t lens[SORT_MAX_LINES];
    size_t total = 0U;
    size_t nlines = 0U;
    int fd = 0;
    bool close_fd = false;
    int64_t r;
    size_t pos = 0U;
    size_t i;
    size_t j;

    if (argc >= 2 && argv && argv[1]) {
        fd = (int)sys_open(argv[1], FD_O_RDONLY);
        if (fd < 0) {
            (void)sys_print("[user-c/usort] cannot open file\n");
            return 1;
        }
        close_fd = true;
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

    while (pos < total && nlines < SORT_MAX_LINES) {
        size_t start = pos;
        while (pos < total && data[pos] != '\n') {
            pos++;
        }
        if (pos > start) {
            ptrs[nlines] = data + start;
            lens[nlines] = pos - start;
            nlines++;
        }
        if (pos < total && data[pos] == '\n') {
            pos++;
        }
    }

    for (i = 0U; i < nlines; i++) {
        for (j = i + 1U; j < nlines; j++) {
            if (line_cmp(ptrs[j], lens[j], ptrs[i], lens[i]) < 0) {
                const char *tp = ptrs[i];
                size_t tl = lens[i];
                ptrs[i] = ptrs[j];
                lens[i] = lens[j];
                ptrs[j] = tp;
                lens[j] = tl;
            }
        }
    }

    for (i = 0U; i < nlines; i++) {
        (void)sys_write(1, ptrs[i], lens[i]);
        (void)sys_write(1, "\n", 1U);
    }
    return 0;
}
