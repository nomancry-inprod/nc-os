#include "ncos_user.h"

static void print_2d(uint32_t v) {
    char buf[3];
    buf[0] = (char)('0' + ((v / 10U) % 10U));
    buf[1] = (char)('0' + (v % 10U));
    buf[2] = '\0';
    (void)sys_print(buf);
}

int main(int argc, char **argv) {
    ncos_time_t t;
    (void)argc;
    (void)argv;

    if (sys_time(&t) != 0) {
        (void)sys_print("[user-c/udate] sys_time failed\n");
        return 1;
    }
    (void)sys_print("[user-c/udate] ");
    u_print_u64((uint64_t)t.year);
    (void)sys_print("-");
    print_2d((uint32_t)t.month);
    (void)sys_print("-");
    print_2d((uint32_t)t.day);
    (void)sys_print(" ");
    print_2d((uint32_t)t.hour);
    (void)sys_print(":");
    print_2d((uint32_t)t.minute);
    (void)sys_print(":");
    print_2d((uint32_t)t.second);
    (void)sys_print(" UTC uptime=");
    u_print_u64(t.uptime_ms);
    (void)sys_print("ms\n");
    return (t.year >= 2020U) ? 0 : 2;
}
