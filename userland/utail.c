#include "ncos_user.h"

#define UTAIL_DEFAULT_LINES 10U
#define UTAIL_RING_CAP      4096U
#define UTAIL_READ_CAP      512U

static char g_ring[UTAIL_RING_CAP];
static char g_read[UTAIL_READ_CAP];

static bool parse_num(const char *s, uint64_t *out) {
    uint64_t v = 0U;
    size_t i = 0U;
    if (!s || s[0] < '0' || s[0] > '9') {
        return false;
    }
    while (s[i] != '\0') {
        if (s[i] < '0' || s[i] > '9') {
            return false;
        }
        v = v * 10U + (uint64_t)(s[i] - '0');
        i++;
    }
    *out = v;
    return true;
}

static void write_all(const char *buf, size_t len) {
    size_t off = 0U;
    while (off < len) {
        int64_t w = sys_write(1, buf + off, len - off);
        if (w <= 0) {
            break;
        }
        off += (size_t)w;
    }
}

int main(int argc, char **argv) {
    uint64_t max_lines = UTAIL_DEFAULT_LINES;
    int fd = 0;
    bool close_fd = false;
    size_t wpos = 0U;
    size_t avail = 0U;
    size_t head;
    size_t start = 0U;
    size_t scan;
    uint64_t seen_nl = 0U;
    size_t out_len;
    size_t phys_start;
    size_t first;
    int64_t r;

    if (argc >= 2 && argv && argv[1]) {
        uint64_t n = 0U;
        if (parse_num(argv[1], &n)) {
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

    if (max_lines == 0U) {
        if (close_fd) {
            (void)sys_close(fd);
        }
        return 0;
    }

    for (;;) {
        int64_t i;
        r = sys_read(fd, g_read, UTAIL_READ_CAP);
        if (r <= 0) {
            break;
        }
        for (i = 0; i < r; i++) {
            g_ring[wpos] = g_read[i];
            wpos++;
            if (wpos == UTAIL_RING_CAP) {
                wpos = 0U;
            }
            if (avail < UTAIL_RING_CAP) {
                avail++;
            }
        }
    }

    if (close_fd) {
        (void)sys_close(fd);
    }

    if (avail == 0U) {
        return 0;
    }

    head = (avail < UTAIL_RING_CAP) ? 0U : wpos;
    scan = avail;
    if (g_ring[(head + avail - 1U) % UTAIL_RING_CAP] == '\n') {
        scan = avail - 1U;
    }

    while (scan > 0U) {
        scan--;
        if (g_ring[(head + scan) % UTAIL_RING_CAP] == '\n') {
            seen_nl++;
            if (seen_nl == max_lines) {
                start = scan + 1U;
                break;
            }
        }
    }

    out_len = avail - start;
    phys_start = (head + start) % UTAIL_RING_CAP;
    first = UTAIL_RING_CAP - phys_start;
    if (first > out_len) {
        first = out_len;
    }
    write_all(g_ring + phys_start, first);
    if (out_len > first) {
        write_all(g_ring, out_len - first);
    }
    return 0;
}
