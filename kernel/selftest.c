#include "ncos.h"
#include "q16.h"

static bool check_case(const char *name, bool cond) {
    kputs("  [");
    kansi(cond ? (ANSI_BOLD ANSI_GREEN) : (ANSI_BOLD ANSI_RED));
    kputs(cond ? "PASS" : "FAIL");
    kansi(ANSI_RESET);
    kputs("] ");
    kputs(name);
    kputs("\n");
    return cond;
}

static void selftest_dummy_task(void *arg) {
    volatile uint32_t *counter = (volatile uint32_t *)arg;
    if (counter) {
        (*counter)++;
    }
    sched_yield();
}

bool kernel_run_selftest(void) {
    bool all_ok = true;

    kputs("[selftest] running NC-OS v0.3.0 bare-metal verification suite...\n");

    /* 1. PMM 4 KiB page allocator + negative guards */
    {
        void *pg = pmm_alloc_page();
        uint8_t stack_byte = 0;
        all_ok &= check_case("pmm alloc 4KiB aligned page",
                             pg != NULL && (((uintptr_t)pg & 0xFFFU) == 0U));
        all_ok &= check_case("pmm free valid page", pmm_free_page(pg));
        all_ok &= check_case("pmm NEG: reject double-free", !pmm_free_page(pg));
        all_ok &= check_case("pmm NEG: reject foreign stack ptr", !pmm_free_page(&stack_byte));
    }

    /* 2. KHeap positive + negative tests */
    {
        void *p1 = kmalloc(128U);
        void *p2 = kcalloc(16U, 32U);
        uint8_t fake_stack_var = 0;
        all_ok &= check_case("kheap alloc & calloc", p1 != NULL && p2 != NULL);
        all_ok &= check_case("kheap canary intact", kheap_verify());
        all_ok &= check_case("kheap free valid ptrs", kfree(p1) && kfree(p2));
        all_ok &= check_case("kheap NEG: reject double-free", !kfree(p1));
        all_ok &= check_case("kheap NEG: reject foreign stack ptr", !kfree(&fake_stack_var));
        all_ok &= check_case("kheap NEG: reject OOM alloc", kmalloc(KHEAP_SIZE + 64U) == NULL);
    }

    /* 3. RamFS positive + negative tests */
    {
        char buf[64];
        size_t len = 0;
        all_ok &= check_case("ramfs write/read",
                             ramfs_write("/tmp/test.txt", "hello_os", 8U, false) &&
                             ramfs_read("/tmp/test.txt", buf, sizeof(buf), &len) &&
                             len == 8U && kstrcmp(buf, "hello_os") == 0);
        all_ok &= check_case("ramfs delete writable", ramfs_delete("/tmp/test.txt"));
        all_ok &= check_case("ramfs NEG: reject path traversal",
                             !ramfs_write("/../evil", "x", 1U, false));
        all_ok &= check_case("ramfs NEG: reject delete readonly /etc/motd",
                             !ramfs_delete("/etc/motd"));
    }

    /* 4. IPC Mailbox positive + negative tests */
    {
        ipc_msg_t m;
        all_ok &= check_case("ipc send/recv loopback",
                             ipc_send(0U, 99U, 7U, "ping") &&
                             ipc_recv(99U, &m) &&
                             m.tag == 7U && kstrcmp(m.payload, "ping") == 0);
        all_ok &= check_case("ipc NEG: reject empty payload", !ipc_send(0U, 99U, 1U, ""));
    }

    /* 5. Q16.16 fixed-point math + Self-Attention */
    {
        ai_attn_result_t ar;
        q16_t a = q16_from_int(3);
        q16_t b = q16_from_int(4);
        all_ok &= check_case("q16 mul 3*4 == 12", q16_mul(a, b) == q16_from_int(12));
        all_ok &= check_case("q16 NEG: overflow saturates to Q16_MAX",
                             q16_add(Q16_MAX, Q16_ONE) == Q16_MAX);
        all_ok &= check_case("q16 NEG: div-by-zero saturates safely",
                             q16_div(Q16_ONE, 0) == Q16_MAX);
        all_ok &= check_case("ai_attn Q16 self-attention forward",
                             ai_attn_forward("kernel memory neural core", &ar) && ar.num_tokens == 4U);
        all_ok &= check_case("ai_attn NEG: reject empty sentence", !ai_attn_forward("", &ar));
    }

    /* 6. AI Core classification + live online training + negative test */
    {
        ai_infer_result_t r;
        bool ok_mem = ai_classify("check memory heap leak", &r) && r.intent == INTENT_MEM_DIAG;
        bool ok_neg = !ai_classify("", &r);
        bool ok_train = ai_train_sample(INTENT_SECURITY_CHECK, "quantumshield audit", 10U) &&
                        ai_classify("quantumshield audit", &r) &&
                        r.intent == INTENT_SECURITY_CHECK;
        all_ok &= check_case("ai classify MEM_DIAG", ok_mem);
        all_ok &= check_case("ai live online learning", ok_train);
        all_ok &= check_case("ai NEG: reject empty query", ok_neg);
    }

    /* 7. Scheduler real context switch + negative kill PID 0 */
    {
        volatile uint32_t ran = 0U;
        int pid = sched_spawn("st_worker", selftest_dummy_task, (void *)&ran, 5U);
        if (pid > 0) {
            sched_yield();
            sched_yield();
            sched_kill((uint32_t)pid);
        }
        all_ok &= check_case("sched spawn & real x86_64 ctx_switch", pid > 0 && ran > 0U);
        all_ok &= check_case("sched NEG: reject kill PID 0", !sched_kill(0U));
    }


    /* 8. Real x86_64 int 0x80 syscall gate + vector RAG memory */
    {
        ai_mem_hit_t hit;
        uint64_t pid_sys = sys_call1(SYS_GETPID, 0U);
        uint64_t bad_sys = sys_call1(999U, 0U);
        all_ok &= check_case("syscall int 0x80 SYS_GETPID == 0", pid_sys == 0U);
        all_ok &= check_case("syscall NEG: invalid syscall returns UINT64_MAX", bad_sys == UINT64_MAX);
        all_ok &= check_case("ai_mem remember & recall via Q16 vector store",
                             sys_call1(SYS_AI_REMEMBER, (uint64_t)(uintptr_t)"virtio disk stores persistent weights") == 1U &&
                             ai_mem_recall("persistent weights disk", &hit));
    }

    return all_ok;
}
