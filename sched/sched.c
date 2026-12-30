#include "ncos.h"

#ifndef NCOS_HOST_TEST

#define TASK_STACK_SIZE 8192U

extern void ctx_switch(uint64_t **old_rsp, uint64_t *new_rsp);
extern void task_trampoline(void);

typedef struct {
    uint32_t     pid;
    char         name[SCHED_NAME_MAX];
    task_state_t state;
    uint64_t    *rsp;
    uint64_t     switches;
    uint32_t     priority;
    uint8_t      stack[TASK_STACK_SIZE] __attribute__((aligned(16)));
} ktask_t;

static ktask_t  g_tasks[SCHED_MAX_TASKS];
static size_t   g_current = 0;
static uint32_t g_next_pid = 1U;

void sched_init(void) {
    kmemset(g_tasks, 0, sizeof(g_tasks));
    g_tasks[0].pid      = 0U;
    kstrncpy(g_tasks[0].name, "kernel_shell", SCHED_NAME_MAX);
    g_tasks[0].state    = TASK_RUNNING;
    g_tasks[0].priority = 10U;
    g_tasks[0].switches = 1U;
    g_current  = 0;
    g_next_pid = 1U;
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
    g_tasks[slot].pid      = g_next_pid++;
    kstrncpy(g_tasks[slot].name, name, SCHED_NAME_MAX);
    g_tasks[slot].state    = TASK_READY;
    g_tasks[slot].priority = priority;
    g_tasks[slot].switches = 0U;

    /* Prepare initial stack frame matching ctx_switch pop order:
     * r15, r14, r13 (arg), r12 (entry), rbx, rbp, ret -> task_trampoline
     */
    sp = (uint64_t *)(void *)(&g_tasks[slot].stack[TASK_STACK_SIZE]);
    sp = (uint64_t *)((uintptr_t)sp & ~(uintptr_t)0xFU);

    {
        void (*tramp_fn)(void) = task_trampoline;
        kmemcpy(&tramp_addr, &tramp_fn, sizeof(tramp_addr));
    }
    kmemcpy(&entry_addr, &entry, sizeof(entry_addr));

    *(--sp) = 0U;                     /* Alignment padding */
    *(--sp) = (uint64_t)tramp_addr;   /* Return address for ctx_switch ret */
    *(--sp) = 0U;                     /* rbp */
    *(--sp) = 0U;                     /* rbx */
    *(--sp) = (uint64_t)entry_addr;   /* r12 = entry */
    *(--sp) = (uint64_t)(uintptr_t)arg; /* r13 = arg */
    *(--sp) = 0U;                     /* r14 */
    *(--sp) = 0U;                     /* r15 */

    g_tasks[slot].rsp = sp;
    return (int)g_tasks[slot].pid;
}

bool sched_kill(uint32_t pid) {
    size_t i;
    if (pid == 0U) {
        return false; /* Never kill PID 0 kernel shell */
    }
    for (i = 1; i < SCHED_MAX_TASKS; i++) {
        if (g_tasks[i].pid == pid &&
            (g_tasks[i].state == TASK_READY || g_tasks[i].state == TASK_RUNNING)) {
            g_tasks[i].state = TASK_ZOMBIE;
            return true;
        }
    }
    return false;
}

void sched_yield(void) {
    size_t prev = g_current;
    size_t next = prev;
    size_t i;

    for (i = 1; i <= SCHED_MAX_TASKS; i++) {
        size_t cand = (prev + i) % SCHED_MAX_TASKS;
        if (g_tasks[cand].state == TASK_READY) {
            next = cand;
            break;
        }
    }

    if (next == prev) {
        return;
    }

    if (g_tasks[prev].state == TASK_RUNNING) {
        g_tasks[prev].state = TASK_READY;
    }
    g_tasks[next].state = TASK_RUNNING;
    g_tasks[next].switches++;
    g_current = next;

    ctx_switch(&g_tasks[prev].rsp, g_tasks[next].rsp);
}

void sched_task_exit(void) {
    g_tasks[g_current].state = TASK_ZOMBIE;
    for (;;) {
        sched_yield();
    }
}

size_t sched_list(task_info_t *out, size_t max_items) {
    size_t count = 0;
    size_t i;
    if (!out || max_items == 0) {
        return 0;
    }
    for (i = 0; i < SCHED_MAX_TASKS && count < max_items; i++) {
        if (g_tasks[i].state != TASK_UNUSED) {
            out[count].pid      = g_tasks[i].pid;
            kstrncpy(out[count].name, g_tasks[i].name, SCHED_NAME_MAX);
            out[count].state    = g_tasks[i].state;
            out[count].switches = g_tasks[i].switches;
            out[count].priority = g_tasks[i].priority;
            count++;
        }
    }
    return count;
}

size_t sched_active_count(void) {
    size_t count = 0;
    size_t i;
    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (g_tasks[i].state == TASK_READY || g_tasks[i].state == TASK_RUNNING) {
            count++;
        }
    }
    return count;
}

#endif /* NCOS_HOST_TEST */
