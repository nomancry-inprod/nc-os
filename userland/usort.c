#include "ncos_user.h"

#define USORT_MAX_BUF   4096U
#define USORT_MAX_LINES 64U

static char g_buf[USORT_MAX_BUF];
static char *g_lines[USORT_MAX_LINES];

static size_t str_len(const char *s) {
    size_t n = 0U;
    while (s[n] != '\0') {
        n++;
    }
    return n;
}

static int line_cmp(const char *a, const char *b) {
    size_t i = 0U;
    while (a[i] != '\0' && b[i] != '\0') {
        unsigned char ca = (unsigned char)a[i];
        unsigned char cb = (unsigned char)b[i];
        if (ca != cb) {
            return (ca < cb) ? -1 : 1;
        }
        i++;
    }
    if (a[i] == b[i]) {
        return 0;
    }
    return (a[i] == '\0') ? -1 : 1;
}

static bool is_flag_r(const char *s) {
    return (s != NULL && s[0] == '-' && s[1] == 'r' && s[2] == '\0');
}

int main(int argc, char **argv) {
    bool reverse = false;
    const char *path = NULL;
    int fd = 0;
    bool close_fd = false;
    size_t total = 0U;
    size_t nlines = 0U;
    size_t idx;
    size_t line_start;
    int argi;

    if (argv != NULL) {
        for (argi = 1; argi < argc; argi++) {
            const char *arg = argv[argi];
            if (arg == NULL) {
                continue;
            }
            if (is_flag_r(arg)) {
                reverse = true;
            } else if (path == NULL) {
                path = arg;
            }
        }
    }

    if (path != NULL) {
        fd = (int)sys_open(path, FD_O_RDONLY);
        if (fd < 0) {
            (void)sys_print("[user-c/usort] cannot open file\n");
            return 1;
        }
        close_fd = true;
    }

    while (total < USORT_MAX_BUF - 1U) {
        int64_t r = sys_read(fd, g_buf + total, (USORT_MAX_BUF - 1U) - total);
        if (r <= 0) {
            break;
        }
        total += (size_t)r;
    }
    g_buf[total] = '\0';

    if (close_fd) {
        (void)sys_close(fd);
    }

    line_start = 0U;
    for (idx = 0U; idx < total && nlines < USORT_MAX_LINES; idx++) {
        if (g_buf[idx] == '\n') {
            g_buf[idx] = '\0';
            g_lines[nlines++] = g_buf + line_start;
            line_start = idx + 1U;
        }
    }
    if (line_start < total && nlines < USORT_MAX_LINES) {
        g_lines[nlines++] = g_buf + line_start;
    }

    for (idx = 1U; idx < nlines; idx++) {
        char *key = g_lines[idx];
        size_t j = idx;
        while (j > 0U) {
            int cmp = line_cmp(g_lines[j - 1U], key);
            if ((!reverse && cmp > 0) || (reverse && cmp < 0)) {
                g_lines[j] = g_lines[j - 1U];
                j--;
            } else {
                break;
            }
        }
        g_lines[j] = key;
    }

    for (idx = 0U; idx < nlines; idx++) {
        const char *line = g_lines[idx];
        size_t len = str_len(line);
        if (len > 0U) {
            (void)sys_write(1, line, len);
        }
        (void)sys_write(1, "\n", 1U);
    }

    return 0;
}
