#include "ncos.h"

#ifndef NCOS_HOST_TEST

uint64_t syscall_dispatch(uint64_t num, uint64_t arg0, uint64_t arg1, uint64_t arg2) {
    (void)arg1;
    (void)arg2;
    switch (num) {
        case SYS_UPTIME:
            return pit_uptime_ms();
        case SYS_GETPID:
            return (uint64_t)sched_current_pid();
        case SYS_ACTIVE_TASKS:
            return (uint64_t)sched_active_count();
        case SYS_AI_REMEMBER:
            if (arg0 == 0U) {
                return 0U;
            }
            return ai_mem_remember((const char *)(uintptr_t)arg0) ? 1U : 0U;
        case SYS_PRINT:
            if (arg0 != 0U) {
                kputs((const char *)(uintptr_t)arg0);
                return 1U;
            }
            return 0U;
        case SYS_EXIT:
            usermode_exit_to_kernel((int64_t)arg0);
            return 0U;
        default:
            return UINT64_MAX;
    }
}

uint64_t sys_call1(uint64_t num, uint64_t arg0) {
    uint64_t ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(num), "D"(arg0)
        : "memory"
    );
    return ret;
}

#endif /* NCOS_HOST_TEST */
