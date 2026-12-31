#include "ncos_user.h"

int main(int argc, char **argv) {
    static char inbuf[2048];
    size_t total = 0U;
    size_t i;
    uint64_t lines = 0U;
    uint64_t words = 0U;
    int in_word = 0;

    (void)argc;
    (void)argv;

    while (total + 1U < sizeof(inbuf)) {
        int64_t n = sys_read(0, inbuf + total, sizeof(inbuf) - 1U - total);
        if (n <= 0) {
            break;
        }
        total += (size_t)n;
    }

    for (i = 0U; i < total; i++) {
        char c = inbuf[i];
        if (c == '\n') {
            lines++;
        }
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            in_word = 0;
        } else if (!in_word) {
            in_word = 1;
            words++;
        }
    }
    if (total > 0U && inbuf[total - 1U] != '\n') {
        lines++;
    }

    (void)sys_print("[uwc] lines=");
    u_print_u64(lines);
    (void)sys_print(" words=");
    u_print_u64(words);
    (void)sys_print(" bytes=");
    u_print_u64((uint64_t)total);
    (void)sys_print("\n");
    return 0;
}
