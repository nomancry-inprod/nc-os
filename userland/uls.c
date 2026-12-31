#include "ncos_user.h"

int main(int argc, char **argv) {
    static char listbuf[2048];
    const char *dir = (argc >= 2 && argv && argv[1] && argv[1][0] != '\0') ? argv[1] : "/bin";
    int64_t n = sys_listdir(dir, listbuf, sizeof(listbuf));
    if (n < 0) {
        (void)sys_print("[uls] cannot list directory: ");
        (void)sys_print(dir);
        (void)sys_print("\n");
        return 1;
    }
    if (n > 0) {
        (void)sys_write(1, listbuf, (size_t)n);
    }
    return 0;
}
