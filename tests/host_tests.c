#include <assert.h>
#include <stdio.h>
#include "ncos.h"
#include "q16.h"

static void test_kstring(void) {
    uint64_t v = 0;
    char buf[32];
    assert(kstrlen("nc-os") == 5U);
    assert(kstrcmp("abc", "abc") == 0);
    assert(kstrcmp("abc", "abd") < 0);
    assert(kparse_u64("12345", &v) && v == 12345U);
    assert(!kparse_u64("12x", &v));
    assert(!kparse_u64("", &v));
    ku64_to_str(42U, buf, sizeof(buf));
    assert(kstrcmp(buf, "42") == 0);
    ki64_to_str(-99, buf, sizeof(buf));
    assert(kstrcmp(buf, "-99") == 0);
    khex_to_str(0xBEEFU, buf, sizeof(buf));
    assert(kstrcmp(buf, "0xBEEF") == 0);
}

static void test_kheap(void) {
    void *a;
    void *b;
    kheap_stats_t st;
    int stack_dummy = 123;

    kheap_init();
    a = kmalloc(256U);
    b = kcalloc(32U, 16U);
    assert(a != NULL && b != NULL);
    assert(kheap_verify());

    assert(kfree(a));
    assert(!kfree(a));             /* Negative: double free */
    assert(!kfree(NULL));          /* Negative: null free */
    assert(!kfree(&stack_dummy));  /* Negative: foreign pointer */
    assert(kfree(b));

    assert(kmalloc(0U) == NULL);                      /* Negative: zero alloc */
    assert(kmalloc(KHEAP_SIZE + 1U) == NULL);         /* Negative: OOM */
    assert(kcalloc(SIZE_MAX, 2U) == NULL);            /* Negative: overflow */

    kheap_get_stats(&st);
    assert(st.used_bytes == 0U);
    assert(st.bad_frees >= 3U);
    assert(kheap_verify());
}

static void test_ramfs(void) {
    char buf[128];
    size_t len = 0;

    ramfs_init();
    assert(ramfs_read("/etc/motd", buf, sizeof(buf), &len));
    assert(len > 10U);

    assert(ramfs_write("/notes/a.txt", "ncos_data", 9U, false));
    assert(ramfs_read("/notes/a.txt", buf, sizeof(buf), &len));
    assert(len == 9U && kstrcmp(buf, "ncos_data") == 0);

    /* Negative tests */
    assert(!ramfs_write("relative.txt", "x", 1U, false));
    assert(!ramfs_write("/bad/../path", "x", 1U, false));
    assert(!ramfs_write("/etc/motd", "overwrite", 9U, false));
    assert(!ramfs_delete("/etc/motd"));
    assert(!ramfs_read("/does/not/exist", buf, sizeof(buf), &len));

    assert(ramfs_delete("/notes/a.txt"));
    assert(!ramfs_delete("/notes/a.txt"));
}

static void test_q16_and_ai(void) {
    ai_infer_result_t res;
    ai_reflex_state_t rfx;

    assert(q16_mul(q16_from_int(5), q16_from_int(-3)) == q16_from_int(-15));
    assert(q16_add(Q16_MAX, Q16_ONE) == Q16_MAX);
    assert(q16_sub(Q16_MIN, Q16_ONE) == Q16_MIN);
    assert(q16_div(Q16_ONE, 0) == Q16_MAX);
    assert(q16_div(-Q16_ONE, 0) == Q16_MIN);

    ai_init();
    assert(ai_classify("memory ram heap leak", &res));
    assert(res.intent == INTENT_MEM_DIAG);
    assert(res.confidence_pct >= 40 && res.confidence_pct <= 99);

    assert(ai_classify("tasks process scheduler pid", &res));
    assert(res.intent == INTENT_SCHED_INFO);

    /* Online learning test */
    assert(ai_train_sample(INTENT_FS_HELP, "nvme superblock mount", 12U));
    assert(ai_classify("nvme superblock mount", &res));
    assert(res.intent == INTENT_FS_HELP);

    /* Negative tests */
    assert(!ai_classify("", &res));
    assert(!ai_classify("   ", &res));
    assert(!ai_train_sample((ai_intent_t)99, "bad", 1U));
    assert(!ai_train_sample(INTENT_SYS_STATUS, "zero epochs", 0U));

    /* Reflex controller */
    ai_reflex_update(1024U * 100U, 1024U * 2048U, 2U, 16U, &rfx);
    assert(rfx.level == REFLEX_NOMINAL);
    ai_reflex_update(1024U * 2000U, 1024U * 2048U, 16U, 16U, &rfx);
    ai_reflex_update(1024U * 2000U, 1024U * 2048U, 16U, 16U, &rfx);
    ai_reflex_update(1024U * 2000U, 1024U * 2048U, 16U, 16U, &rfx);
    ai_reflex_update(1024U * 2000U, 1024U * 2048U, 16U, 16U, &rfx);
    ai_reflex_update(1024U * 2000U, 1024U * 2048U, 16U, 16U, &rfx);
    assert(rfx.level == REFLEX_CRITICAL);
}

int main(void) {
    test_kstring();
    test_kheap();
    test_ramfs();
    test_q16_and_ai();
    printf("HOST ASAN+UBSAN TESTS PASSED (all positive & negative cases)\n");
    return 0;
}
