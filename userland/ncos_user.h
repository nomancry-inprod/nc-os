#ifndef NCOS_USER_H
#define NCOS_USER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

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

#define FD_O_RDONLY      0x00U
#define FD_O_WRONLY      0x01U
#define FD_O_CREAT       0x02U
#define FD_O_TRUNC       0x04U

static inline uint64_t ncos_syscall0(uint64_t num) {
    uint64_t ret;
    __asm__ __volatile__("int $0x80" : "=a"(ret) : "a"(num) : "memory");
    return ret;
}

static inline uint64_t ncos_syscall1(uint64_t num, uint64_t a0) {
    uint64_t ret;
    __asm__ __volatile__("int $0x80" : "=a"(ret) : "a"(num), "D"(a0) : "memory");
    return ret;
}

static inline uint64_t ncos_syscall3(uint64_t num, uint64_t a0, uint64_t a1, uint64_t a2) {
    uint64_t ret;
    __asm__ __volatile__("int $0x80" : "=a"(ret) : "a"(num), "D"(a0), "S"(a1), "d"(a2) : "memory");
    return ret;
}

static inline uint64_t sys_uptime(void) { return ncos_syscall0(SYS_UPTIME); }
static inline uint64_t sys_getpid(void) { return ncos_syscall0(SYS_GETPID); }
static inline uint64_t sys_active_tasks(void) { return ncos_syscall0(SYS_ACTIVE_TASKS); }
static inline uint64_t sys_ai_remember(const char *s) { return ncos_syscall1(SYS_AI_REMEMBER, (uint64_t)(uintptr_t)s); }
static inline uint64_t sys_print(const char *s) { return ncos_syscall1(SYS_PRINT, (uint64_t)(uintptr_t)s); }
static inline void     sys_exit(int64_t code) { (void)ncos_syscall1(SYS_EXIT, (uint64_t)code); for (;;) {} }
static inline uint64_t sys_brk(uint64_t addr) { return ncos_syscall1(SYS_BRK, addr); }
static inline uint64_t sys_sleep(uint64_t ms) { return ncos_syscall1(SYS_SLEEP, ms); }
static inline uint64_t ncos_syscall2(uint64_t num, uint64_t a0, uint64_t a1) {
    uint64_t ret;
    __asm__ __volatile__("int $0x80" : "=a"(ret) : "a"(num), "D"(a0), "S"(a1) : "memory");
    return ret;
}

static inline int64_t  sys_read(int fd, void *buf, size_t len) {
    return (int64_t)ncos_syscall3(SYS_READ, (uint64_t)fd, (uint64_t)(uintptr_t)buf, (uint64_t)len);
}
static inline int64_t  sys_write(int fd, const void *buf, size_t len) {
    return (int64_t)ncos_syscall3(SYS_WRITE, (uint64_t)fd, (uint64_t)(uintptr_t)buf, (uint64_t)len);
}
static inline int64_t  sys_wait(uint64_t pid) {
    return (int64_t)ncos_syscall1(SYS_WAIT, pid);
}
static inline int64_t  sys_spawn(const char *path, const char *arg1) {
    return (int64_t)ncos_syscall2(SYS_SPAWN, (uint64_t)(uintptr_t)path, (uint64_t)(uintptr_t)arg1);
}
static inline int64_t  sys_kill(uint64_t pid) {
    return (int64_t)ncos_syscall1(SYS_KILL, pid);
}
static inline int64_t  sys_dup2(int oldfd, int newfd) {
    return (int64_t)ncos_syscall2(SYS_DUP2, (uint64_t)oldfd, (uint64_t)newfd);
}
static inline int64_t  sys_open(const char *path, uint32_t flags) {
    return (int64_t)ncos_syscall2(SYS_OPEN, (uint64_t)(uintptr_t)path, (uint64_t)flags);
}
static inline int64_t  sys_close(int fd) {
    return (int64_t)ncos_syscall1(SYS_CLOSE, (uint64_t)fd);
}
static inline int64_t  sys_stat(const char *path, uint64_t *out_size) {
    return (int64_t)ncos_syscall2(SYS_STAT, (uint64_t)(uintptr_t)path, (uint64_t)(uintptr_t)out_size);
}
static inline int64_t  sys_listdir(const char *dir, char *out_buf, size_t cap) {
    return (int64_t)ncos_syscall3(SYS_LISTDIR, (uint64_t)(uintptr_t)dir, (uint64_t)(uintptr_t)out_buf, (uint64_t)cap);
}
static inline uint64_t sys_shm_map(uint32_t key) {
    return ncos_syscall1(SYS_SHM_MAP, (uint64_t)key);
}
static inline void     sys_shm_unmap(void) {
    (void)ncos_syscall0(SYS_SHM_UNMAP);
}
static inline uint64_t sys_sigsend(uint64_t pid, uint32_t sig) {
    return ncos_syscall2(SYS_SIGSEND, pid, (uint64_t)sig);
}
static inline uint32_t sys_sigpoll(void) {
    return (uint32_t)ncos_syscall0(SYS_SIGPOLL);
}
static inline int64_t  sys_chdir(const char *path) {
    return (int64_t)ncos_syscall1(SYS_CHDIR, (uint64_t)(uintptr_t)path);
}
static inline int64_t  sys_getcwd(char *buf, size_t cap) {
    return (int64_t)ncos_syscall2(SYS_GETCWD, (uint64_t)(uintptr_t)buf, (uint64_t)cap);
}
static inline int64_t  sys_mkdir(const char *path) {
    return (int64_t)ncos_syscall1(SYS_MKDIR, (uint64_t)(uintptr_t)path);
}
static inline int64_t  sys_unlink(const char *path) {
    return (int64_t)ncos_syscall1(SYS_UNLINK, (uint64_t)(uintptr_t)path);
}
static inline uint64_t sys_mmap(size_t len) {
    return ncos_syscall1(SYS_MMAP, (uint64_t)len);
}
static inline int64_t  sys_munmap(uint64_t addr, size_t len) {
    return (int64_t)ncos_syscall2(SYS_MUNMAP, addr, (uint64_t)len);
}
static inline int64_t  sys_time(ncos_time_t *out) {
    return (int64_t)ncos_syscall1(SYS_TIME, (uint64_t)(uintptr_t)out);
}
static inline int64_t  sys_rename(const char *src, const char *dst) {
    return (int64_t)ncos_syscall2(SYS_RENAME, (uint64_t)(uintptr_t)src, (uint64_t)(uintptr_t)dst);
}
static inline uint64_t sys_getppid(void) {
    return ncos_syscall0(SYS_GETPPID);
}
static inline int64_t sys_mem_stats(ncos_mem_stats_t *out) {
    return (int64_t)ncos_syscall1(SYS_MEM_STATS, (uint64_t)(uintptr_t)out);
}

static inline int64_t  sys_ps(ncos_proc_info_t *out, size_t max_items) {
    return (int64_t)ncos_syscall2(SYS_PS, (uint64_t)(uintptr_t)out, (uint64_t)max_items);
}
static inline uint64_t sys_ipc_send(uint64_t dst_pid, uint32_t tag, const char *msg) {
    return ncos_syscall3(SYS_IPC_SEND, dst_pid, (uint64_t)tag, (uint64_t)(uintptr_t)msg);
}
static inline int64_t  sys_ipc_recv(char *out_buf, size_t cap) {
    return (int64_t)ncos_syscall2(SYS_IPC_RECV, (uint64_t)(uintptr_t)out_buf, (uint64_t)cap);
}
static inline int64_t  sys_ai_ask(const char *query, char *out_intent, size_t cap) {
    return (int64_t)ncos_syscall3(SYS_AI_ASK, (uint64_t)(uintptr_t)query, (uint64_t)(uintptr_t)out_intent, (uint64_t)cap);
}
static inline int64_t  sys_ai_recall(const char *query, char *out_fact, size_t cap) {
    return (int64_t)ncos_syscall3(SYS_AI_RECALL, (uint64_t)(uintptr_t)query, (uint64_t)(uintptr_t)out_fact, (uint64_t)cap);
}

static inline void u_print_u64(uint64_t val) {
    char buf[24];
    size_t i = 0U;
    size_t j;
    if (val == 0U) {
        buf[0] = '0';
        buf[1] = '\0';
        (void)sys_print(buf);
        return;
    }
    while (val > 0U && i < 22U) {
        buf[i++] = (char)('0' + (val % 10U));
        val /= 10U;
    }
    for (j = 0U; j < i / 2U; j++) {
        char tmp = buf[j];
        buf[j] = buf[i - 1U - j];
        buf[i - 1U - j] = tmp;
    }
    buf[i] = '\0';
    (void)sys_print(buf);
}

#endif /* NCOS_USER_H */
