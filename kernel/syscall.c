#include "ncos.h"

#ifndef NCOS_HOST_TEST

#define SYS_EFAULT ((uint64_t)(int64_t)-14)

static bool check_user_cstr(const vmm_space_t *sp, uint64_t addr, bool is_user, size_t max_len) {
    if (addr == 0U) {
        return false;
    }
    if (!is_user) {
        return true;
    }
    if (!vmm_is_user_range_space(sp, addr, 1U, false)) {
        return false;
    }
    {
        const char *s = (const char *)(uintptr_t)addr;
        size_t i;
        for (i = 0U; i < max_len; i++) {
            if (!vmm_is_user_range_space(sp, addr + i, 1U, false)) {
                return false;
            }
            if (s[i] == '\0') {
                return true;
            }
        }
    }
    return false;
}

uint64_t syscall_dispatch(uint64_t num, uint64_t arg0, uint64_t arg1, uint64_t arg2) {
    vmm_space_t *cur_vmm = sched_current_vmm();
    bool is_user = (cur_vmm != NULL) || (vmm_read_cr3() != vmm_kernel_cr3());

    switch (num) {
        case SYS_UPTIME:
            return pit_uptime_ms();
        case SYS_GETPID:
            return (uint64_t)sched_current_pid();
        case SYS_ACTIVE_TASKS:
            return (uint64_t)sched_active_count();
        case SYS_AI_REMEMBER:
            if (!check_user_cstr(cur_vmm, arg0, is_user, AI_MEM_TEXT_MAX)) {
                return is_user ? SYS_EFAULT : 0U;
            }
            return ai_mem_remember((const char *)(uintptr_t)arg0) ? 1U : 0U;
        case SYS_PRINT:
            if (!check_user_cstr(cur_vmm, arg0, is_user, 256U)) {
                return is_user ? SYS_EFAULT : 0U;
            }
            kputs((const char *)(uintptr_t)arg0);
            return 1U;
        case SYS_EXIT:
            usermode_exit_to_kernel((int64_t)arg0, sched_current_umode_rsp());
            return 0U;
        case SYS_OPEN:
            if (!check_user_cstr(cur_vmm, arg0, is_user, RAMFS_MAX_PATH)) {
                return SYS_EFAULT;
            }
            return (uint64_t)fd_open((const char *)(uintptr_t)arg0, (uint32_t)arg1);
        case SYS_READ:
            if (is_user && !vmm_is_user_range_space(cur_vmm, arg1, (size_t)arg2, true)) {
                return SYS_EFAULT;
            }
            return (uint64_t)fd_read((int)arg0, (void *)(uintptr_t)arg1, (size_t)arg2);
        case SYS_WRITE:
            if (is_user && !vmm_is_user_range_space(cur_vmm, arg1, (size_t)arg2, false)) {
                return SYS_EFAULT;
            }
            return (uint64_t)fd_write((int)arg0, (const void *)(uintptr_t)arg1, (size_t)arg2);
        case SYS_CLOSE:
            return (uint64_t)fd_close((int)arg0);
        case SYS_BRK:
            return vmm_brk(cur_vmm, arg0);
        case SYS_PIPE:
            if (is_user && !vmm_is_user_range_space(cur_vmm, arg0, sizeof(int32_t) * 2U, true)) {
                return SYS_EFAULT;
            }
            return (uint64_t)fd_pipe((int32_t *)(uintptr_t)arg0);
        case SYS_SLEEP: {
            uint64_t ms = arg0;
            if (ms > 5000U) {
                ms = 5000U;
            }
            sched_sleep_ms(ms);
            return 0U;
        }
        case SYS_WAIT:
            return sched_wait_pid((uint32_t)arg0, 5000U) ? 0U : (uint64_t)(int64_t)-1;
        case SYS_IPC_SEND:
            if (!check_user_cstr(cur_vmm, arg2, is_user, IPC_MSG_MAX)) {
                return SYS_EFAULT;
            }
            return ipc_send(sched_current_pid(), (uint32_t)arg0, (uint32_t)arg1,
                            (const char *)(uintptr_t)arg2) ? 1U : 0U;
        case SYS_IPC_RECV: {
            ipc_msg_t m;
            size_t cap = (size_t)arg1;
            if (cap == 0U || (is_user && !vmm_is_user_range_space(cur_vmm, arg0, cap, true))) {
                return SYS_EFAULT;
            }
            if (!ipc_recv(sched_current_pid(), &m)) {
                return (uint64_t)(int64_t)-1;
            }
            kstrncpy((char *)(uintptr_t)arg0, m.payload, cap);
            return (uint64_t)kstrlen((const char *)(uintptr_t)arg0);
        }
        case SYS_AI_ASK: {
            ai_infer_result_t res;
            size_t cap = (size_t)arg2;
            if (!check_user_cstr(cur_vmm, arg0, is_user, 128U) ||
                cap == 0U || (is_user && !vmm_is_user_range_space(cur_vmm, arg1, cap, true))) {
                return SYS_EFAULT;
            }
            if (!ai_classify((const char *)(uintptr_t)arg0, &res)) {
                return (uint64_t)(int64_t)-1;
            }
            kstrncpy((char *)(uintptr_t)arg1, ai_intent_name(res.intent), cap);
            return (uint64_t)(res.confidence_pct >= 0 ? res.confidence_pct : 0);
        }
        case SYS_AI_RECALL: {
            ai_mem_hit_t hit;
            size_t cap = (size_t)arg2;
            if (!check_user_cstr(cur_vmm, arg0, is_user, 128U) ||
                cap == 0U || (is_user && !vmm_is_user_range_space(cur_vmm, arg1, cap, true))) {
                return SYS_EFAULT;
            }
            if (!ai_mem_recall((const char *)(uintptr_t)arg0, &hit)) {
                ((char *)(uintptr_t)arg1)[0] = '\0';
                return 0U;
            }
            kstrncpy((char *)(uintptr_t)arg1, hit.text, cap);
            return (uint64_t)(hit.score_q16 > 0 ? hit.score_q16 : 1);
        }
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
