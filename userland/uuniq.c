#include "ncos_user.h"

#define UUNIQ_LINE_MAX 512U
#define UUNIQ_READ_MAX 512U

static char g_read_buf[UUNIQ_READ_MAX];
static char g_prev_line[UUNIQ_LINE_MAX];
static char g_cur_line[UUNIQ_LINE_MAX];

static bool str_eq(const char *a, const char *b) {
    size_t i = 0U;
    if (!a || !b) {
        return false;
    }
    while (a[i] != '\0' && b[i] != '\0') {
        if (a[i] != b[i]) {
            return false;
        }
        i++;
    }
    return a[i] == b[i];
}

static bool buf_eq(const char *a, const char *b, size_t len) {
    size_t i;
    for (i = 0U; i < len; i++) {
        if (a[i] != b[i]) {
            return false;
        }
    }
    return true;
}

static void buf_copy(char *dst, const char *src, size_t len) {
    size_t i;
    for (i = 0U; i < len; i++) {
        dst[i] = src[i];
    }
}

static void write_all(int fd, const char *buf, size_t len) {
    size_t off = 0U;
    while (off < len) {
        int64_t w = sys_write(fd, buf + off, len - off);
        if (w <= 0) {
            break;
        }
        off += (size_t)w;
    }
}

static void write_u64(int fd, uint64_t val) {
    char num[24];
    size_t i = 0U;
    size_t j;
    if (val == 0U) {
        num[0] = '0';
        write_all(fd, num, 1U);
        return;
    }
    while (val > 0U && i < sizeof(num)) {
        num[i++] = (char)('0' + (val % 10U));
        val /= 10U;
    }
    for (j = 0U; j < i / 2U; j++) {
        char tmp = num[j];
        num[j] = num[i - 1U - j];
        num[i - 1U - j] = tmp;
    }
    write_all(fd, num, i);
}

static void emit_line(const char *line, size_t len, bool has_nl, uint64_t count, bool count_mode) {
    if (count_mode) {
        write_u64(1, count);
        write_all(1, " ", 1U);
    }
    if (len > 0U) {
        write_all(1, line, len);
    }
    if (has_nl) {
        write_all(1, "\n", 1U);
    }
}

int main(int argc, char **argv) {
    bool count_mode = false;
    const char *path = NULL;
    int fd = 0;
    bool close_fd = false;
    bool has_prev = false;
    size_t prev_len = 0U;
    bool prev_has_nl = false;
    uint64_t prev_count = 0U;
    size_t cur_len = 0U;
    bool cur_truncated = false;
    int i;

    for (i = 1; i < argc; i++) {
        if (!argv || !argv[i]) {
            continue;
        }
        if (str_eq(argv[i], "-c")) {
            count_mode = true;
        } else if (path == NULL) {
            path = argv[i];
        }
    }

    if (path != NULL) {
        fd = (int)sys_open(path, FD_O_RDONLY);
        if (fd < 0) {
            (void)sys_print("[user-c/uuniq] cannot open file\n");
            return 1;
        }
        close_fd = true;
    }

    for (;;) {
        int64_t r = sys_read(fd, g_read_buf, sizeof(g_read_buf));
        int64_t pos;
        if (r <= 0) {
            break;
        }
        for (pos = 0; pos < r; pos++) {
            char ch = g_read_buf[pos];
            if (ch == '\n') {
                if (has_prev && cur_len == prev_len && buf_eq(g_prev_line, g_cur_line, cur_len)) {
                    prev_count++;
                } else {
                    if (has_prev) {
                        emit_line(g_prev_line, prev_len, prev_has_nl, prev_count, count_mode);
                    }
                    buf_copy(g_prev_line, g_cur_line, cur_len);
                    prev_len = cur_len;
                    prev_has_nl = true;
                    prev_count = 1U;
                    has_prev = true;
                }
                cur_len = 0U;
                cur_truncated = false;
            } else if (cur_len < UUNIQ_LINE_MAX) {
                g_cur_line[cur_len++] = ch;
            } else {
                cur_truncated = true;
            }
        }
    }

    if (cur_len > 0U || cur_truncated) {
        if (has_prev && cur_len == prev_len && buf_eq(g_prev_line, g_cur_line, cur_len)) {
            prev_count++;
        } else {
            if (has_prev) {
                emit_line(g_prev_line, prev_len, prev_has_nl, prev_count, count_mode);
            }
            buf_copy(g_prev_line, g_cur_line, cur_len);
            prev_len = cur_len;
            prev_has_nl = false;
            prev_count = 1U;
            has_prev = true;
        }
    }

    if (has_prev) {
        emit_line(g_prev_line, prev_len, prev_has_nl, prev_count, count_mode);
    }

    if (close_fd) {
        (void)sys_close(fd);
    }
    return 0;
}
