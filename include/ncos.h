#ifndef NCOS_H
#define NCOS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NCOS_VERSION "0.28.0"
#define NCOS_ARCH    "x86_64"

/* ---- Freestanding String, Memory & CRC32 Utils (kernel/kstring.c) ---- */
size_t   kstrlen(const char *s);
int      kstrcmp(const char *a, const char *b);
int      kstrncmp(const char *a, const char *b, size_t n);
char    *kstrncpy(char *dst, const char *src, size_t n);
void    *kmemset(void *dst, int val, size_t n);
void    *kmemcpy(void *dst, const void *src, size_t n);
int      kmemcmp(const void *a, const void *b, size_t n);
char     ktolower(char c);
bool     kparse_u64(const char *s, uint64_t *out);
void     ku64_to_str(uint64_t val, char *buf, size_t buf_sz);
void     ki64_to_str(int64_t val, char *buf, size_t buf_sz);
void     khex_to_str(uint64_t val, char *buf, size_t buf_sz);
uint32_t kcrc32(const void *data, size_t len);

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

#define ANSI_RESET   "\x1b[0m"
#define ANSI_BOLD    "\x1b[1m"
#define ANSI_DIM     "\x1b[90m"
#define ANSI_RED     "\x1b[31m"
#define ANSI_GREEN   "\x1b[32m"
#define ANSI_YELLOW  "\x1b[33m"
#define ANSI_BLUE    "\x1b[34m"
#define ANSI_MAGENTA "\x1b[35m"
#define ANSI_CYAN    "\x1b[36m"

void kputc(char c);
void kputs(const char *s);
void kansi(const char *seq);
void kprint_u64(uint64_t val);
void kprint_i64(int64_t val);
void kprint_hex(uint64_t val);
void kprint_q16(int32_t qval);
char kgetc_blocking(void);
void console_capture_begin(char *buf, size_t cap, size_t *len_out);
void console_capture_end(void);

/* ---- CPU Interrupts, Timer, Keyboard, RTC ---- */
typedef struct {
    uint64_t r15, r14, r13, r12, r11, r10, r9, r8;
    uint64_t rbp, rdi, rsi, rdx, rcx, rbx, rax;
    uint64_t vector, err_code;
    uint64_t rip, cs, rflags, rsp, ss;
} isr_frame_t;

void     idt_init(void);
void     isr_dispatch(isr_frame_t *frame);
uint64_t arch_ring3_fault_count(void);

void     pit_init(uint32_t hz);
void     pit_on_tick(void);
uint64_t pit_ticks(void);
uint64_t pit_uptime_ms(void);

void kbd_init(void);
void kbd_on_irq(void);
bool kbd_has_char(void);
char kbd_getc_nonblock(void);

typedef struct {
    uint16_t year;
    uint8_t  month;
    uint8_t  day;
    uint8_t  hour;
    uint8_t  minute;
    uint8_t  second;
} rtc_time_t;

void rtc_read(rtc_time_t *out);

void arch_shutdown_qemu(uint32_t exit_code);
void arch_reboot(void);

/* ---- PCI & VirtIO-Blk Driver (drivers/pci.c, drivers/virtio_blk.c) ---- */
typedef struct {
    uint8_t  bus;
    uint8_t  slot;
    uint8_t  func;
    uint16_t vendor_id;
    uint16_t device_id;
    uint32_t bar0;
} pci_device_t;

uint32_t pci_cfg_read32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset);
void     pci_cfg_write32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint32_t val);
bool     pci_find_device(uint16_t vendor_id, uint16_t device_id, pci_device_t *out);

bool     virtio_blk_init(void);
bool     virtio_blk_ready(void);
uint64_t virtio_blk_capacity_sectors(void);
bool     virtio_blk_read_sector(uint64_t sector, uint8_t out_buf[512]);
bool     virtio_blk_write_sector(uint64_t sector, const uint8_t in_buf[512]);
#endif /* NCOS_HOST_TEST */

/* ---- Physical Page Frame Allocator (mm/pmm.c) ---- */
#define PMM_PAGE_SIZE  4096U
#define PMM_NUM_PAGES  1024U /* 4 MiB managed physical page pool */

typedef struct {
    size_t total_pages;
    size_t used_pages;
    size_t free_pages;
    size_t alloc_ops;
    size_t free_ops;
    size_t bad_frees;
} pmm_stats_t;

void     pmm_init(void);
void    *pmm_alloc_page(void);
bool     pmm_free_page(void *page_ptr);
void     pmm_get_stats(pmm_stats_t *out);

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

/* ---- Per-Process 4-Level x86_64 VMM / CR3 Isolation (mm/vmm.c) ---- */
#define VMM_USER_VADDR        0x40000000ULL
#define VMM_USER_WINDOW_SIZE  16384ULL
#define VMM_USER_BRK_MAX_SIZE 65536ULL
#define VMM_USER_SHM_VADDR    0x40020000ULL
#define VMM_USER_MMAP_BASE    0x40030000ULL
#define VMM_USER_MMAP_PAGES   4U
#define VMM_MAX_BASE_PAGES    4U
#define VMM_PTE_PRESENT       0x001ULL
#define VMM_PTE_WRITABLE      0x002ULL
#define VMM_PTE_USER          0x004ULL
#define VMM_PTE_NX            (1ULL << 63)

typedef struct {
    uint64_t  cr3;
    uint64_t *pml4;
    uint64_t *pdpt;
    uint64_t *pd;
    uint64_t *pt;
    uint64_t  user_vaddr;
    size_t    num_pages;
    uint64_t  brk_base;
    uint64_t  brk_curr;
    uint64_t  brk_limit;
    uint64_t  demand_pages;
    bool      owns_base_pages;
    void     *base_pages[VMM_MAX_BASE_PAGES];
    bool      shm_mapped;
    uint32_t  shm_key;
    uint8_t   mmap_bitmap;
} vmm_space_t;

bool     vmm_create_user_space(uint64_t phys_arena, size_t size_bytes, vmm_space_t *out);
bool     vmm_create_user_space_pages(void *const *phys_pages, size_t num_pages, bool take_ownership, vmm_space_t *out);
uint64_t vmm_brk(vmm_space_t *sp, uint64_t new_brk);
bool     vmm_handle_demand_pf(vmm_space_t *sp, uint64_t fault_vaddr, uint64_t err_code);
uint64_t vmm_shm_map(vmm_space_t *sp, uint32_t key);
void     vmm_shm_unmap(vmm_space_t *sp);
size_t   vmm_shm_active_count(void);
uint64_t vmm_mmap(vmm_space_t *sp, size_t len);
bool     vmm_munmap(vmm_space_t *sp, uint64_t addr, size_t len);
void     vmm_destroy_user_space(vmm_space_t *sp);
bool     vmm_translate(const vmm_space_t *sp, uint64_t vaddr, uint64_t *out_phys);
bool     vmm_page_flags(const vmm_space_t *sp, uint64_t vaddr, uint64_t *out_flags);
bool     vmm_is_user_range(uint64_t addr, size_t len, bool write_access);
bool     vmm_is_user_range_space(const vmm_space_t *sp, uint64_t addr, size_t len, bool write_access);
#ifndef NCOS_HOST_TEST
uint64_t vmm_kernel_cr3(void);
uint64_t vmm_read_cr3(void);
void     vmm_write_cr3(uint64_t cr3);
#endif

/* ---- Kernel Task & Preemptive-Tick Scheduler (sched/sched.c) ---- */
#define SCHED_MAX_TASKS 16
#define SCHED_NAME_MAX  24

typedef enum {
    TASK_UNUSED = 0,
    TASK_READY,
    TASK_RUNNING,
    TASK_SLEEPING,
    TASK_ZOMBIE
} task_state_t;

typedef void (*task_entry_fn)(void *arg);

typedef struct {
    uint32_t     pid;
    uint32_t     ppid;
    char         name[SCHED_NAME_MAX];
    task_state_t state;
    uint64_t     switches;
    uint64_t     ticks_run;
    uint32_t     priority;
} task_info_t;

void     sched_init(void);
int      sched_spawn(const char *name, task_entry_fn entry, void *arg, uint32_t priority);
bool     sched_kill(uint32_t pid);
bool     sched_send_signal(uint32_t pid, uint32_t sig);
uint32_t sched_poll_signals(void);
bool     sched_set_cwd(const char *path);
const char *sched_get_cwd(void);
void     sched_yield(void);
void     sched_sleep_ms(uint64_t ms);
bool     sched_is_alive(uint32_t pid);
void     sched_set_current_exit_code(int64_t code);
bool     sched_get_exit_code(uint32_t pid, int64_t *out_code);
bool     sched_wait_pid_code(uint32_t pid, uint64_t timeout_ms, int64_t *out_code);
bool     sched_wait_pid(uint32_t pid, uint64_t timeout_ms);
void     sched_on_pit_tick(void);
void     sched_task_exit(void);
uint32_t sched_current_pid(void);
uint32_t sched_current_ppid(void);
uint64_t sched_preempt_count(void);
uint64_t     sched_preempt_switches(void);
uint64_t     sched_ring3_preempt_switches(void);
void         sched_maybe_preempt(void);
void         sched_set_current_vmm(vmm_space_t *sp);
vmm_space_t *sched_current_vmm(void);
uint64_t    *sched_current_umode_rsp_slot(void);
uint64_t     sched_current_umode_rsp(void);
size_t   sched_list(task_info_t *out, size_t max_items);
size_t   sched_active_count(void);

/* ---- Kernel IPC Mailbox Bus (kernel/ipc.c) ---- */
#define IPC_QUEUE_CAP 32
#define IPC_MSG_MAX   64

typedef struct {
    uint32_t src_pid;
    uint32_t dst_pid;
    uint32_t tag;
    char     payload[IPC_MSG_MAX];
} ipc_msg_t;

typedef struct {
    size_t   queued;
    uint64_t sent_total;
    uint64_t recv_total;
    uint64_t dropped_total;
} ipc_stats_t;

void ipc_init(void);
bool ipc_send(uint32_t src_pid, uint32_t dst_pid, uint32_t tag, const char *payload);
bool ipc_recv(uint32_t dst_pid, ipc_msg_t *out);
void ipc_get_stats(ipc_stats_t *out);

/* ---- In-Memory Virtual Filesystem (fs/ramfs.c) ---- */
#define RAMFS_MAX_FILES    56
#define RAMFS_MAX_PATH     48
#define RAMFS_MAX_CONTENT  4096

typedef struct {
    char   path[RAMFS_MAX_PATH];
    size_t size;
    bool   readonly;
    bool   is_dir;
} ramfs_stat_t;

void   ramfs_init(void);
bool   ramfs_mkdir(const char *path);
bool   ramfs_is_dir(const char *path);
bool   ramfs_write(const char *path, const char *data, size_t len, bool readonly);
bool   ramfs_read(const char *path, char *out_buf, size_t out_cap, size_t *out_len);
bool   ramfs_delete(const char *path);
bool   ramfs_stat(const char *path, ramfs_stat_t *out);
size_t ramfs_list(ramfs_stat_t *out, size_t max_items);

/* ---- Zero-Dependency Q16.16 AI Core + Persistence (ai/neuro_core.c) ---- */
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
    int32_t           pressure_q16;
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

typedef struct {
    uint64_t          cycles;
    uint64_t          canary_checks;
    uint64_t          canary_failures;
    int32_t           peak_pressure_q16;
    ai_reflex_level_t last_level;
} ai_agent_stats_t;

#ifndef NCOS_HOST_TEST
void ai_watchdog_get_stats(ai_agent_stats_t *out);
#endif
size_t      ai_serialize_size(void);
bool        ai_serialize(uint8_t *buf, size_t cap, size_t *out_len);
bool        ai_deserialize(const uint8_t *buf, size_t len);

/* ---- Bare-Metal Q16.16 Self-Attention Engine (ai/tiny_attn.c) ---- */
#define ATTN_MAX_TOKENS 12
#define ATTN_DIM        8
#define ATTN_TOK_LEN    16

typedef struct {
    size_t  num_tokens;
    char    tokens[ATTN_MAX_TOKENS][ATTN_TOK_LEN];
    int32_t weights_q16[ATTN_MAX_TOKENS][ATTN_MAX_TOKENS]; /* Row-normalized softmax weights */
    int32_t context_q16[ATTN_DIM];                         /* Mean-pooled attended vector */
    size_t  top_focus_idx;
} ai_attn_result_t;

#define ATTN_HEADS 2U

typedef struct {
    size_t  num_tokens;
    char    tokens[ATTN_MAX_TOKENS][ATTN_TOK_LEN];
    int32_t head_weights_q16[ATTN_HEADS][ATTN_MAX_TOKENS][ATTN_MAX_TOKENS];
    size_t  head_focus_idx[ATTN_HEADS];
    int32_t context_q16[ATTN_DIM];
} ai_xform_result_t;

void ai_attn_init(void);
bool ai_attn_forward(const char *sentence, ai_attn_result_t *out);
bool ai_transformer_forward(const char *sentence, ai_xform_result_t *out);


/* ---- Persistent Disk Filesystem (NCFS: fs/ncfs.c) ---- */
#define NCFS_MAX_FILES 16U
#define NCFS_NAME_MAX  32U

typedef struct {
    bool (*read_sector)(uint64_t sector, uint8_t out_buf[512]);
    bool (*write_sector)(uint64_t sector, const uint8_t in_buf[512]);
} ncfs_blk_ops_t;

typedef struct {
    char   name[NCFS_NAME_MAX];
    size_t size;
} ncfs_stat_t;

void   ncfs_bind_ops(ncfs_blk_ops_t ops);
bool   ncfs_mount(void);
bool   ncfs_format(void);
bool   ncfs_is_mounted(void);
bool   ncfs_write(const char *name, const uint8_t *data, size_t len);
bool   ncfs_read(const char *name, uint8_t *out_buf, size_t out_cap, size_t *out_len);
bool   ncfs_delete(const char *name);
size_t ncfs_list(ncfs_stat_t *out, size_t max_items);

/* ---- Bare-Metal Q16.16 Associative Vector Memory (ai/vec_mem.c) ---- */
#define AI_MEM_MAX_ITEMS 24U
#define AI_MEM_TEXT_MAX  96U

typedef struct {
    int32_t score_q16;
    char    text[AI_MEM_TEXT_MAX];
} ai_mem_hit_t;

#define AI_MEM_DISK_START_SEC 32U

void   ai_mem_init(void);
bool   ai_mem_remember(const char *fact);
bool   ai_mem_recall(const char *query, ai_mem_hit_t *out);
size_t ai_mem_count(void);
size_t ai_mem_serialize_size(void);
bool   ai_mem_serialize(uint8_t *buf, size_t cap, size_t *out_len);
bool   ai_mem_deserialize(const uint8_t *buf, size_t len);
bool   ai_mem_persist_disk(void);
bool   ai_mem_load_disk(void);

/* ---- Software Interrupt int 0x80 Syscalls (kernel/syscall.c) ---- */
#define SYS_UPTIME       1U
#define SYS_GETPID       2U
#define SYS_ACTIVE_TASKS 3U
#define SYS_AI_REMEMBER  4U
#define SYS_PRINT        5U
#define SYS_EXIT         6U
#define SYS_OPEN         7U
#define SYS_READ         8U
#define SYS_WRITE        9U
#define SYS_CLOSE        10U
#define SYS_BRK          11U
#define SYS_PIPE         12U
#define SYS_SLEEP        13U
#define SYS_WAIT         14U
#define SYS_IPC_SEND     15U
#define SYS_IPC_RECV     16U
#define SYS_AI_ASK       17U
#define SYS_AI_RECALL    18U
#define SYS_SPAWN        19U
#define SYS_KILL         20U
#define SYS_DUP2         21U
#define SYS_STAT         22U
#define SYS_LISTDIR      23U
#define SYS_SHM_MAP      24U
#define SYS_SHM_UNMAP    25U
#define SYS_SIGSEND      26U
#define SYS_SIGPOLL      27U
#define SYS_CHDIR        28U
#define SYS_GETCWD       29U
#define SYS_MKDIR        30U
#define SYS_UNLINK       31U
#define SYS_MMAP         32U
#define SYS_MUNMAP       33U
#define SYS_TIME         34U
#define SYS_RENAME       35U
#define SYS_GETPPID      36U
#define SYS_PS           37U
#define SYS_MEM_STATS    38U

typedef struct {
    uint64_t ram_used, ram_total;
    uint64_t heap_used, heap_total;
} ncos_mem_stats_t;

typedef struct {
    uint32_t pid;
    uint32_t ppid;
    uint32_t state;
    uint32_t priority;
    uint64_t switches;
    char     name[24];
} ncos_proc_info_t;

typedef struct {
    uint16_t year;
    uint8_t  month;
    uint8_t  day;
    uint8_t  hour;
    uint8_t  minute;
    uint8_t  second;
    uint8_t  reserved;
    uint64_t uptime_ms;
} ncos_time_t;

#define SIG_INT          2U
#define SIG_KILL         9U
#define SIG_USR1         10U
#define SIG_TERM         15U

/* ---- Per-Process POSIX-like File Descriptor Table (kernel/fd.c) ---- */
#define FD_MAX      16U
#define FD_O_RDONLY 0x00U
#define FD_O_WRONLY 0x01U
#define FD_O_CREAT  0x02U
#define FD_O_TRUNC  0x04U

void    fd_reset_table(void);
size_t  fd_open_count(void);
size_t  fd_pipe_active_count(void);
int64_t fd_pipe(int32_t out_fds[2]);
int64_t fd_open(const char *path, uint32_t flags);
int64_t fd_read(int fd, void *buf, size_t len);
int64_t fd_write(int fd, const void *buf, size_t len);
int64_t fd_close(int fd);
int64_t fd_dup2(int oldfd, int newfd);
void    fd_set_stdin_buf(const char *data, size_t len);
void    fd_clear_stdin(void);
void    fd_cleanup_pid(uint32_t pid);
#ifdef NCOS_HOST_TEST
const char *fd_host_stdout_buf(void);
void        fd_set_test_pid(uint32_t pid);
#endif

#ifndef NCOS_HOST_TEST
uint64_t syscall_dispatch(uint64_t num, uint64_t arg0, uint64_t arg1, uint64_t arg2);
uint64_t sys_call1(uint64_t num, uint64_t arg0);
#endif


/* ---- Ring-3 GDT/TSS, User-Mode & ELF64 Loader ---- */
uint64_t elf_user_arena_base(void);
bool     elf64_load_into_arena(const uint8_t *img, size_t img_len, uint64_t *out_entry);
bool     elf64_load_into_pages(const uint8_t *img, size_t img_len, void *const *pages, size_t num_pages, uint64_t *out_entry);
size_t   elf64_build_ring3_demo(uint8_t *out_buf, size_t cap);
size_t   elf64_build_ring3_probe(uint8_t *out_buf, size_t cap);
size_t   elf64_build_ring3_fault(uint8_t *out_buf, size_t cap);
size_t   elf64_build_ring3_fsio(uint8_t *out_buf, size_t cap);
size_t   elf64_build_ring3_brk(uint8_t *out_buf, size_t cap);
size_t   elf64_build_ring3_spin(uint8_t *out_buf, size_t cap, uint32_t exit_code);
size_t   elf64_build_ring3_pipe(uint8_t *out_buf, size_t cap);
size_t   elf64_build_ring3_args(uint8_t *out_buf, size_t cap);
size_t   elf64_build_ring3_sleep(uint8_t *out_buf, size_t cap);
bool     elf64_setup_user_argv(uint8_t *stack_page_phys, uint64_t stack_page_vaddr,
                               int argc, const char *const *argv,
                               uint64_t *out_rsp, uint64_t *out_argv_vaddr);

#ifndef NCOS_HOST_TEST
void     gdt_tss_init(void);
uint64_t tss_default_rsp0(void);
void     tss_set_rsp0(uint64_t rsp0);
int64_t  usermode_enter(uint64_t entry_rip, uint64_t user_rsp, uint64_t *saved_rsp_slot);
int64_t  usermode_enter_args(uint64_t entry_rip, uint64_t user_rsp, uint64_t *saved_rsp_slot,
                             uint64_t user_rdi, uint64_t user_rsi);
void     usermode_exit_to_kernel(int64_t exit_code, uint64_t saved_rsp);

/* ---- VirtIO-Net PCI Driver (drivers/virtio_net.c) ---- */
bool virtio_net_init(void);
bool virtio_net_ready(void);
void virtio_net_get_mac(uint8_t out_mac[6]);
void virtio_net_get_counts(uint64_t *out_tx, uint64_t *out_rx);
bool virtio_net_send(const uint8_t *frame, size_t len);
bool virtio_net_poll_recv(uint8_t *out_frame, size_t cap, size_t *out_len);
/* Single HTTP/1.0 exchange with QEMU's host gateway. NULL means success. */
const char *net_gateway_request(uint16_t port, const char *request, size_t len,
                                char *reply, size_t capacity);
bool     net_ping_gateway(uint16_t seq, uint64_t *out_rtt_ms);
void     net_rpc_poll_once(void);
uint64_t net_rpc_handled_count(void);
uint64_t net_http_handled_count(void);
#endif

/* ---- Bare-Metal Ethernet/ARP/IPv4/ICMP/UDP/TCP + HTTP/AI-RPC Stack (net/net.c) ---- */
#define NET_RPC_PORT        9000U
#define NET_HTTP_PORT       8080U
#define NET_TCP_PAYLOAD_MAX 1536U

#define TCP_FLAG_FIN 0x01U
#define TCP_FLAG_SYN 0x02U
#define TCP_FLAG_RST 0x04U
#define TCP_FLAG_PSH 0x08U
#define TCP_FLAG_ACK 0x10U

typedef struct {
    uint8_t  src_mac[6];
    uint8_t  src_ip[4];
    uint16_t src_port;
    uint16_t dst_port;
    uint32_t seq;
    uint32_t ack;
    uint8_t  flags;
    uint8_t  payload[NET_TCP_PAYLOAD_MAX];
    size_t   payload_len;
} net_tcp_packet_t;
#define NET_UDP_PAYLOAD_MAX 256U

typedef struct {
    uint8_t  src_mac[6];
    uint8_t  src_ip[4];
    uint16_t src_port;
    uint16_t dst_port;
    uint8_t  payload[NET_UDP_PAYLOAD_MAX];
    size_t   payload_len;
} net_udp_packet_t;

uint16_t net_checksum16(const uint8_t *data, size_t len);
size_t   net_build_arp_request(uint8_t *out, size_t cap, const uint8_t src_mac[6], const uint8_t src_ip[4], const uint8_t target_ip[4]);
bool     net_parse_arp_reply(const uint8_t *frame, size_t len, const uint8_t expected_ip[4], uint8_t out_mac[6]);
bool     net_is_arp_request_for(const uint8_t *frame, size_t len, const uint8_t my_ip[4], uint8_t out_sender_mac[6], uint8_t out_sender_ip[4]);
size_t   net_build_arp_reply(uint8_t *out, size_t cap, const uint8_t src_mac[6], const uint8_t src_ip[4], const uint8_t dst_mac[6], const uint8_t dst_ip[4]);
size_t   net_build_icmp_echo(uint8_t *out, size_t cap, const uint8_t src_mac[6], const uint8_t dst_mac[6], const uint8_t src_ip[4], const uint8_t dst_ip[4], uint16_t id, uint16_t seq);
bool     net_parse_icmp_reply(const uint8_t *frame, size_t len, uint16_t expected_id, uint16_t expected_seq);
size_t   net_build_udp(uint8_t *out, size_t cap, const uint8_t src_mac[6], const uint8_t dst_mac[6], const uint8_t src_ip[4], const uint8_t dst_ip[4], uint16_t src_port, uint16_t dst_port, const uint8_t *payload, size_t payload_len);
bool     net_parse_udp(const uint8_t *frame, size_t len, const uint8_t expected_dst_ip[4], uint16_t expected_dst_port, net_udp_packet_t *out);
size_t   net_rpc_handle_command(const char *req, char *resp, size_t resp_cap);
size_t   net_build_tcp(uint8_t *out, size_t cap, const uint8_t src_mac[6], const uint8_t dst_mac[6], const uint8_t src_ip[4], const uint8_t dst_ip[4], uint16_t src_port, uint16_t dst_port, uint32_t seq, uint32_t ack, uint8_t flags, const uint8_t *payload, size_t payload_len);
bool     net_parse_tcp(const uint8_t *frame, size_t len, const uint8_t expected_dst_ip[4], uint16_t expected_dst_port, net_tcp_packet_t *out);
size_t   net_http_handle_request(const char *req, char *resp, size_t resp_cap);

/* ---- Shell & Self-Test ---- */
#ifndef NCOS_HOST_TEST
void boot_log_show(void);
void shell_run(void);
void shell_exec_capture(const char *cmd_line, char *out_buf, size_t out_cap, size_t *out_len);
bool kernel_run_selftest(void);
#endif

#endif /* NCOS_H */
