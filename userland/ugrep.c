#include "ncos_user.h"

static size_t u_strlen(const char *s) {
    size_t n = 0U;
    while (s && s[n] != '\0') {
        n++;
    }
    return n;
}

static int line_contains(const char *line, size_t llen, const char *pat) {
    size_t plen = u_strlen(pat);
    size_t i;
    size_t j;
    if (plen == 0U || plen > llen) {
        return 0;
    }
    for (i = 0U; i + plen <= llen; i++) {
        int ok = 1;
        for (j = 0U; j < plen; j++) {
            if (line[i + j] != pat[j]) {
                ok = 0;
                break;
            }
        }
        if (ok) {
            return 1;
        }
    }
    return 0;
}

int main(int argc, char **argv) {
    static char inbuf[2048];
    size_t total = 0U;
    size_t pos = 0U;
    size_t hits = 0U;
    const char *pat;

    if (argc < 2 || !argv || !argv[1] || argv[1][0] == '\0') {
        (void)sys_write(1, "[ugrep] usage: <cmd> | ugrep <pattern>\n", 39U);
        return 1;
    }
    pat = argv[1];

    while (total + 1U < sizeof(inbuf)) {
        int64_t n = sys_read(0, inbuf + total, sizeof(inbuf) - 1U - total);
        if (n <= 0) {
            break;
        }
        total += (size_t)n;
    }
    inbuf[total] = '\0';

    while (pos < total) {
        size_t start = pos;
        size_t llen;
        while (pos < total && inbuf[pos] != '\n') {
            pos++;
        }
        llen = pos - start;
        if (llen > 0U && inbuf[start + llen - 1U] == '\r') {
            llen--;
        }
        if (line_contains(inbuf + start, llen, pat)) {
            (void)sys_write(1, "[ugrep] ", 8U);
            (void)sys_write(1, inbuf + start, llen);
            (void)sys_write(1, "\n", 1U);
            hits++;
        }
        if (pos < total && inbuf[pos] == '\n') {
            pos++;
        }
    }
    return (hits > 0U) ? 0 : 1;
}
