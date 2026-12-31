#include "ncos.h"
#include "io.h"

#ifndef NCOS_HOST_TEST

#define TASK_STACK_SIZE     16384U
#define TASK_IRQ_STACK_SIZE 8192U
#define SCHED_QUANTUM       5U /* 5 PIT ticks = 50 ms */

extern void ctx_switch(uint64_t **old_rsp, uint64_t *new_rsp);
extern void task_trampoline(void);

typedef struct {
    uint32_t     pid;
    uint32_t     ppid;
    char         name[SCHED_NAME_MAX];
    task_state_t state;
    uint64_t    *rsp;
    uint64_t     switches;
    uint64_t     ticks_run;
    uint64_t     wake_tick;
    uint32_t     priority;
    vmm_space_t *vmm;
    uint64_t     umode_saved_rsp;
    int64_t      exit_code;
    bool         has_exit_code;
    uint32_t     sig_pending;
    char         cwd[RAMFS_MAX_PATH];
    uint64_t     kstack_top;
    uint8_t      stack[TASK_STACK_SIZE] __attribute__((aligned(16)));
    uint8_t      irq_stack[TASK_IRQ_STACK_SIZE] __attribute__((aligned(16)));
} ktask_t;

static ktask_t           g_tasks[SCHED_MAX_TASKS];
static size_t            g_current = 0;
static uint32_t          g_next_pid = 1U;
static volatile uint32_t g_slice_ticks = 0U;
static volatile uint64_t g_preempt_marks = 0U;
static volatile uint64_t g_preempt_switches = 0U;
static volatile uint64_t g_ring3_preempt_switches = 0U;
static volatile bool     g_preempt_pending = false;
static bool              g_sched_ready = false;

void sched_init(void) {
    kmemset(g_tasks, 0, sizeof(g_tasks));
    g_tasks[0].pid        = 0U;
    g_tasks[0].ppid       = 0U;
    kstrncpy(g_tasks[0].name, "kernel_shell", SCHED_NAME_MAX);
    g_tasks[0].state      = TASK_RUNNING;
    g_tasks[0].priority   = 10U;
    g_tasks[0].switches   = 1U;
    kstrncpy(g_tasks[0].cwd, "/", RAMFS_MAX_PATH);
    g_tasks[0].kstack_top = tss_default_rsp0();
    g_current             = 0;
    g_next_pid            = 1U;
    g_slice_ticks         = 0U;
    g_preempt_marks       = 0U;
    g_preempt_switches    = 0U;
    g_ring3_preempt_switches = 0U;
    g_preempt_pending     = false;
    g_sched_ready         = true;
}

int sched_spawn(const char *name, task_entry_fn entry, void *arg, uint32_t priority) {
    size_t i;
    int slot = -1;
    uint64_t *sp;
    uintptr_t tramp_addr = 0;
    uintptr_t entry_addr = 0;

    if (!name || !entry || name[0] == '\0') {
        return -1;
    }

    for (i = 1; i < SCHED_MAX_TASKS; i++) {
        if (g_tasks[i].state == TASK_UNUSED || g_tasks[i].state == TASK_ZOMBIE) {
            slot = (int)i;
            break;
        }
    }
    if (slot < 0) {
        return -1;
    }

    kmemset(&g_tasks[slot], 0, sizeof(ktask_t));
    g_tasks[slot].pid        = g_next_pid++;
    g_tasks[slot].ppid       = g_tasks[g_current].pid;
    kstrncpy(g_tasks[slot].name, name, SCHED_NAME_MAX);
    g_tasks[slot].state      = TASK_READY;
    g_tasks[slot].priority   = priority;
    g_tasks[slot].switches   = 0U;
    kstrncpy(g_tasks[slot].cwd, g_tasks[g_current].cwd[0] ? g_tasks[g_current].cwd : "/", RAMFS_MAX_PATH);
    g_tasks[slot].kstack_top = ((uint64_t)(uintptr_t)&g_tasks[slot].irq_stack[TASK_IRQ_STACK_SIZE]) & ~(uint64_t)0xFULL;

    sp = (uint64_t *)(void *)(&g_tasks[slot].stack[TASK_STACK_SIZE]);
    sp = (uint64_t *)((uintptr_t)sp & ~(uintptr_t)0xFU);

    {
        void (*tramp_fn)(void) = task_trampoline;
        kmemcpy(&tramp_addr, &tramp_fn, sizeof(tramp_addr));
    }
    kmemcpy(&entry_addr, &entry, sizeof(entry_addr));

    *(--sp) = (uint64_t)tramp_addr;
    *(--sp) = 0U; /* rbp */
    *(--sp) = 0U; /* rbx */
    *(--sp) = (uint64_t)entry_addr; /* r12 */
    *(--sp) = (uint64_t)(uintptr_t)arg; /* r13 */
    *(--sp) = 0U; /* r14 */
    *(--sp) = 0U; /* r15 */
    *(--sp) = 0x202U; /* rflags (IF=1) */

    g_tasks[slot].rsp = sp;
    return (int)g_tasks[slot].pid;
}

bool sched_kill(uint32_t pid) {
    size_t i;
    uint64_t flags;
    if (pid == 0U) {
        return false;
    }
    flags = irq_save_disable();
    if (pid == g_tasks[g_current].pid) {
        irq_restore(flags);
        return false;
    }
    for (i = 1; i < SCHED_MAX_TASKS; i++) {
        if (g_tasks[i].pid == pid &&
            (g_tasks[i].state == TASK_READY ||
             g_tasks[i].state == TASK_RUNNING ||
             g_tasks[i].state == TASK_SLEEPING)) {
            if (g_tasks[i].vmm != NULL) {
                vmm_destroy_user_space(g_tasks[i].vmm);
                g_tasks[i].vmm = NULL;
            }
            fd_cleanup_pid(pid);
            g_tasks[i].exit_code = -9;
            g_tasks[i].has_exit_code = true;
            g_tasks[i].state = TASK_ZOMBIE;
            irq_restore(flags);
            return true;
        }
    }
    irq_restore(flags);
    return false;
}

void sched_on_pit_tick(void) {
    size_t i;
    uint64_t now;
    if (!g_sched_ready) {
        return;
    }
    now = pit_ticks();
    g_tasks[g_current].ticks_run++;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (g_tasks[i].state == TASK_SLEEPING && now >= g_tasks[i].wake_tick) {
            g_tasks[i].state = TASK_READY;
        }
    }

    g_slice_ticks++;
    if (g_slice_ticks >= SCHED_QUANTUM) {
        g_slice_ticks = 0U;
        g_preempt_marks++;
        g_preempt_pending = true;
    }
}

void sched_sleep_ms(uint64_t ms) {
    uint64_t ticks = (ms + 9U) / 10U;
    if (ticks == 0U) {
        ticks = 1U;
    }
    g_tasks[g_current].wake_tick = pit_ticks() + ticks;
    g_tasks[g_current].state     = TASK_SLEEPING;
    while (g_tasks[g_current].state == TASK_SLEEPING) {
        sched_yield();
        if (g_tasks[g_current].state == TASK_SLEEPING) {
            cpu_hlt();
        }
    }
}

void sched_set_current_vmm(vmm_space_t *sp) {
    uint64_t flags = irq_save_disable();
    g_tasks[g_current].vmm = sp;
    if (sp) {
        tss_set_rsp0(g_tasks[g_current].kstack_top);
        vmm_write_cr3(sp->cr3);
    } else {
        vmm_write_cr3(vmm_kernel_cr3());
    }
    irq_restore(flags);
}

vmm_space_t *sched_current_vmm(void) {
    return g_tasks[g_current].vmm;
}

uint64_t *sched_current_umode_rsp_slot(void) {
    return &g_tasks[g_current].umode_saved_rsp;
}

uint64_t sched_current_umode_rsp(void) {
    return g_tasks[g_current].umode_saved_rsp;
}

static bool sched_switch_locked(void) {
    size_t prev = g_current;
    size_t next = prev;
    size_t i;
    uint64_t prev_cr3;
    uint64_t next_cr3;

    for (i = 1; i <= SCHED_MAX_TASKS; i++) {
        size_t cand = (prev + i) % SCHED_MAX_TASKS;
        if (g_tasks[cand].state == TASK_READY) {
            next = cand;
            break;
        }
    }

    if (next == prev) {
        return false;
    }

    if (g_tasks[prev].state == TASK_RUNNING) {
        g_tasks[prev].state = TASK_READY;
    }
    g_tasks[next].state = TASK_RUNNING;
    g_tasks[next].switches++;
    g_current = next;

    prev_cr3 = g_tasks[prev].vmm ? g_tasks[prev].vmm->cr3 : vmm_kernel_cr3();
    next_cr3 = g_tasks[next].vmm ? g_tasks[next].vmm->cr3 : vmm_kernel_cr3();
    tss_set_rsp0(g_tasks[next].kstack_top);
    if (next_cr3 != prev_cr3) {
        vmm_write_cr3(next_cr3);
    }

    ctx_switch(&g_tasks[prev].rsp, g_tasks[next].rsp);
    return true;
}

void sched_yield(void) {
    uint64_t flags = irq_save_disable();
    g_preempt_pending = false;
    (void)sched_switch_locked();
    irq_restore(flags);
}

void sched_maybe_preempt(void) {
    bool was_ring3;
    if (!g_sched_ready || !g_preempt_pending) {
        return;
    }
    g_preempt_pending = false;
    was_ring3 = (g_tasks[g_current].vmm != NULL);
    if (sched_switch_locked()) {
        g_preempt_switches++;
        if (was_ring3) {
            g_ring3_preempt_switches++;
        }
    }
}

void sched_task_exit(void) {
    g_tasks[g_current].vmm = NULL;
    vmm_write_cr3(vmm_kernel_cr3());
    g_tasks[g_current].state = TASK_ZOMBIE;
    for (;;) {
        sched_yield();
    }
}

bool sched_is_alive(uint32_t pid) {
    size_t i;
    for (i = 0U; i < SCHED_MAX_TASKS; i++) {
        if (g_tasks[i].pid == pid &&
            (g_tasks[i].state == TASK_READY ||
             g_tasks[i].state == TASK_RUNNING ||
             g_tasks[i].state == TASK_SLEEPING)) {
            return true;
        }
    }
    return false;
}

void sched_set_current_exit_code(int64_t code) {
    g_tasks[g_current].exit_code = code;
    g_tasks[g_current].has_exit_code = true;
}

bool sched_get_exit_code(uint32_t pid, int64_t *out_code) {
    size_t i;
    for (i = 0U; i < SCHED_MAX_TASKS; i++) {
        if (g_tasks[i].pid == pid && g_tasks[i].state != TASK_UNUSED) {
            if (out_code) {
                *out_code = g_tasks[i].has_exit_code ? g_tasks[i].exit_code : 0;
            }
            return true;
        }
    }
    return false;
}

bool sched_wait_pid_code(uint32_t pid, uint64_t timeout_ms, int64_t *out_code) {
    uint64_t start_ms;
    bool found = false;
    size_t i;
    if (pid == 0U || pid == sched_current_pid()) {
        return false;
    }
    for (i = 0U; i < SCHED_MAX_TASKS; i++) {
        if (g_tasks[i].pid == pid && g_tasks[i].state != TASK_UNUSED) {
            found = true;
            break;
        }
    }
    if (!found) {
        return false;
    }
    start_ms = pit_uptime_ms();
    while (sched_is_alive(pid)) {
        if (sched_current_pid() == 0U) {
            char ic = 0;
            if (serial_has_char()) {
                ic = serial_getc_nonblock();
            } else if (kbd_has_char()) {
                ic = kbd_getc_nonblock();
            }
            if (ic == 0x03) {
                kputs("^C\n");
                (void)sched_kill(pid);
                break;
            }
        }
        if (timeout_ms > 0U && (pit_uptime_ms() - start_ms) >= timeout_ms) {
            return false;
        }
        sched_yield();
    }
    (void)sched_get_exit_code(pid, out_code);
    return true;
}

bool sched_wait_pid(uint32_t pid, uint64_t timeout_ms) {
    return sched_wait_pid_code(pid, timeout_ms, NULL);
}

bool sched_send_signal(uint32_t pid, uint32_t sig) {
    size_t i;
    uint64_t flags;
    if (pid == 0U || sig == 0U || sig >= 32U) {
        return false;
    }
    if (sig == SIG_KILL) {
        return sched_kill(pid);
    }
    flags = irq_save_disable();
    for (i = 1U; i < SCHED_MAX_TASKS; i++) {
        if (g_tasks[i].pid == pid &&
            (g_tasks[i].state == TASK_READY ||
             g_tasks[i].state == TASK_RUNNING ||
             g_tasks[i].state == TASK_SLEEPING)) {
            g_tasks[i].sig_pending |= (1U << sig);
            if (g_tasks[i].state == TASK_SLEEPING) {
                g_tasks[i].state = TASK_READY;
                g_tasks[i].wake_tick = 0U;
            }
            irq_restore(flags);
            return true;
        }
    }
    irq_restore(flags);
    return false;
}

uint32_t sched_poll_signals(void) {
    uint64_t flags = irq_save_disable();
    uint32_t mask = g_tasks[g_current].sig_pending;
    g_tasks[g_current].sig_pending = 0U;
    irq_restore(flags);
    return mask;
}

bool sched_set_cwd(const char *path) {
    if (!path || path[0] != '/') {
        return false;
    }
    if (kstrcmp(path, "/mnt/ncfs") != 0 && !ramfs_is_dir(path)) {
        return false;
    }
    kstrncpy(g_tasks[g_current].cwd, path, RAMFS_MAX_PATH);
    return true;
}

const char *sched_get_cwd(void) {
    if (g_tasks[g_current].cwd[0] == '\0') {
        return "/";
    }
    return g_tasks[g_current].cwd;
}

uint32_t sched_current_pid(void) {
    return g_tasks[g_current].pid;
}

uint32_t sched_current_ppid(void) {
    return g_tasks[g_current].ppid;
}

uint64_t sched_preempt_count(void) {
    return g_preempt_marks;
}

uint64_t sched_preempt_switches(void) {
    return g_preempt_switches;
}

uint64_t sched_ring3_preempt_switches(void) {
    return g_ring3_preempt_switches;
}

size_t sched_list(task_info_t *out, size_t max_items) {
    size_t count = 0;
    size_t i;
    if (!out || max_items == 0) {
        return 0;
    }
    for (i = 0; i < SCHED_MAX_TASKS && count < max_items; i++) {
        if (g_tasks[i].state != TASK_UNUSED) {
            out[count].pid       = g_tasks[i].pid;
            out[count].ppid      = g_tasks[i].ppid;
            kstrncpy(out[count].name, g_tasks[i].name, SCHED_NAME_MAX);
            out[count].state     = g_tasks[i].state;
            out[count].switches  = g_tasks[i].switches;
            out[count].ticks_run = g_tasks[i].ticks_run;
            out[count].priority  = g_tasks[i].priority;
            count++;
        }
    }
    return count;
}

size_t sched_active_count(void) {
    size_t count = 0;
    size_t i;
    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (g_tasks[i].state == TASK_READY ||
            g_tasks[i].state == TASK_RUNNING ||
            g_tasks[i].state == TASK_SLEEPING) {
            count++;
        }
    }
    return count;
}

#endif /* NCOS_HOST_TEST */
