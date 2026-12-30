#ifndef NCOS_H
#define NCOS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NCOS_VERSION "0.1.0"
#define NCOS_ARCH    "x86_64"

/* ---- Freestanding String & Memory Utils (kernel/kstring.c) ---- */
size_t kstrlen(const char *s);
int    kstrcmp(const char *a, const char *b);
int    kstrncmp(const char *a, const char *b, size_t n);
char  *kstrncpy(char *dst, const char *src, size_t n);
void  *kmemset(void *dst, int val, size_t n);
void  *kmemcpy(void *dst, const void *src, size_t n);
int    kmemcmp(const void *a, const void *b, size_t n);
char   ktolower(char c);
bool   kparse_u64(const char *s, uint64_t *out);
void   ku64_to_str(uint64_t val, char *buf, size_t buf_sz);
void   ki64_to_str(int64_t val, char *buf, size_t buf_sz);
void   khex_to_str(uint64_t val, char *buf, size_t buf_sz);

/* ---- Hardware I/O & Console ---- */
#ifndef NCOS_HOST_TEST
void serial_init(void);
void serial_putc(char c);
void serial_puts(const char *s);
bool serial_has_char(void);
char serial_getc_nonblock(void);

void vga_init(void);
void vga_clear(void);
void vga_set_color(uint8_t fg, uint8_t bg);
void vga_putc(char c);
void vga_puts(const char *s);

void kputc(char c);
void kputs(const char *s);
void kprint_u64(uint64_t val);
void kprint_i64(int64_t val);
void kprint_hex(uint64_t val);
void kprint_q16(int32_t qval);
char kgetc_blocking(void);

/* ---- CPU Interrupts, Timer, Keyboard ---- */
typedef struct {
    uint64_t r15, r14, r13, r12, r11, r10, r9, r8;
    uint64_t rbp, rdi, rsi, rdx, rcx, rbx, rax;
    uint64_t vector, err_code;
    uint64_t rip, cs, rflags, rsp, ss;
} isr_frame_t;

void idt_init(void);
void isr_dispatch(isr_frame_t *frame);

void     pit_init(uint32_t hz);
void     pit_on_tick(void);
uint64_t pit_ticks(void);
uint64_t pit_uptime_ms(void);

void kbd_init(void);
void kbd_on_irq(void);
bool kbd_has_char(void);
char kbd_getc_nonblock(void);

void arch_shutdown_qemu(uint32_t exit_code);
void arch_reboot(void);
#endif /* NCOS_HOST_TEST */

/* ---- Kernel Heap Allocator with Canaries (mm/kheap.c) ---- */
#define KHEAP_SIZE (2U * 1024U * 1024U) /* 2 MiB kernel heap */

typedef struct {
    size_t   total_bytes;
    size_t   used_bytes;
    size_t   free_bytes;
    size_t   alloc_count;
    size_t   free_count;
    size_t   failed_allocs;
    size_t   bad_frees;
    uint32_t canary_errors;
} kheap_stats_t;

void  kheap_init(void);
void *kmalloc(size_t size);
void *kcalloc(size_t count, size_t elem_size);
bool  kfree(void *ptr);
bool  kheap_verify(void);
void  kheap_get_stats(kheap_stats_t *out);

/* ---- Cooperative x86_64 Kernel Task Scheduler (sched/sched.c) ---- */
#define SCHED_MAX_TASKS 16
#define SCHED_NAME_MAX  24

typedef enum {
    TASK_UNUSED = 0,
    TASK_READY,
    TASK_RUNNING,
    TASK_ZOMBIE
} task_state_t;

typedef void (*task_entry_fn)(void *arg);

typedef struct {
    uint32_t     pid;
    char         name[SCHED_NAME_MAX];
    task_state_t state;
    uint64_t     switches;
    uint32_t     priority;
} task_info_t;

void   sched_init(void);
int    sched_spawn(const char *name, task_entry_fn entry, void *arg, uint32_t priority);
bool   sched_kill(uint32_t pid);
void   sched_yield(void);
void   sched_task_exit(void);
size_t sched_list(task_info_t *out, size_t max_items);
size_t sched_active_count(void);

/* ---- In-Memory Virtual Filesystem (fs/ramfs.c) ---- */
#define RAMFS_MAX_FILES    32
#define RAMFS_MAX_PATH     48
#define RAMFS_MAX_CONTENT  1024

typedef struct {
    char   path[RAMFS_MAX_PATH];
    size_t size;
    bool   readonly;
} ramfs_stat_t;

void   ramfs_init(void);
bool   ramfs_write(const char *path, const char *data, size_t len, bool readonly);
bool   ramfs_read(const char *path, char *out_buf, size_t out_cap, size_t *out_len);
bool   ramfs_delete(const char *path);
bool   ramfs_stat(const char *path, ramfs_stat_t *out);
size_t ramfs_list(ramfs_stat_t *out, size_t max_items);

/* ---- Zero-Dependency Q16.16 Fixed-Point AI Core (ai/neuro_core.c) ---- */
#define AI_FEAT_DIM     64
#define AI_HIDDEN_DIM   16
#define AI_NUM_INTENTS  6

typedef enum {
    INTENT_SYS_STATUS = 0,
    INTENT_MEM_DIAG,
    INTENT_FS_HELP,
    INTENT_SCHED_INFO,
    INTENT_AI_EXPLAIN,
    INTENT_SECURITY_CHECK
} ai_intent_t;

typedef struct {
    ai_intent_t intent;
    int32_t     confidence_pct; /* 0..100 */
    int32_t     raw_scores[AI_NUM_INTENTS];
    uint32_t    inferences_total;
} ai_infer_result_t;

typedef enum {
    REFLEX_NOMINAL = 0,
    REFLEX_ELEVATED,
    REFLEX_CRITICAL
} ai_reflex_level_t;

typedef struct {
    ai_reflex_level_t level;
    int32_t           pressure_q16;    /* Q16.16 smoothed pressure 0..1.0 */
    int32_t           mem_ratio_q16;
    int32_t           task_ratio_q16;
    uint32_t          samples;
} ai_reflex_state_t;

void        ai_init(void);
const char *ai_intent_name(ai_intent_t intent);
bool        ai_parse_intent(const char *name, ai_intent_t *out);
bool        ai_classify(const char *query, ai_infer_result_t *out);
bool        ai_train_sample(ai_intent_t target, const char *phrase, uint32_t epochs);
void        ai_reflex_update(size_t mem_used, size_t mem_total, size_t active_tasks, size_t max_tasks, ai_reflex_state_t *out);
void        ai_get_stats(uint32_t *out_inferences, uint32_t *out_updates);

/* ---- Shell & Self-Test ---- */
#ifndef NCOS_HOST_TEST
void shell_run(void);
bool kernel_run_selftest(void);
#endif

#endif /* NCOS_H */
