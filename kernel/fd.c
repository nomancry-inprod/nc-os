#include "system_disk.h"
#include "ncos.h"

/*
 * NC-OS Per-Process File Descriptor Table (POSIX-like VFS + Anonymous Pipes)
 * Isolated per PID across concurrent Ring-3 processes.
 * fd 0 = stdin, fd 1 = stdout, fd 2 = stderr, fd 3..FD_MAX-1 = files & pipes
 * Supports RamFS ("/tmp/..."), NCFS ("ncfs:<name>"), and kernel pipe ring buffers.
 */

#define FD_BUF_CAP    1024U
#define PIPE_MAX      8U
#define PIPE_BUF_CAP  512U
#define FD_PROC_SLOTS 6U

typedef enum {
    FD_BACKEND_NONE = 0,
    FD_BACKEND_RAMFS,
    FD_BACKEND_NCFS,
    FD_BACKEND_PIPE_R,
    FD_BACKEND_PIPE_W
} fd_backend_t;

typedef struct {
    bool    in_use;
    uint8_t buf[PIPE_BUF_CAP];
    size_t  head;
    size_t  tail;
    size_t  count;
    size_t  readers;
    size_t  writers;
} kpipe_t;

typedef struct {
    bool         in_use;
    fd_backend_t backend;
    uint32_t     flags;
    size_t       pipe_idx;
    char         path[RAMFS_MAX_PATH];
    uint8_t      buf[FD_BUF_CAP];
    size_t       len;
    size_t       pos;
    bool         dirty;
} fd_entry_t;

typedef struct {
    bool       in_use;
    uint32_t   pid;
    fd_entry_t fds[FD_MAX];
    char       stdin_buf[RAMFS_MAX_CONTENT];
    size_t     stdin_len;
    size_t     stdin_pos;
    bool       stdin_active;
} fd_proc_table_t;

static fd_proc_table_t g_proc_fds[FD_PROC_SLOTS];
static kpipe_t         g_pipes[PIPE_MAX];

#ifdef NCOS_HOST_TEST
static uint32_t g_host_test_pid = 0U;
static char     g_host_stdout[512];
static size_t   g_host_stdout_len = 0U;

const char *fd_host_stdout_buf(void) {
    return g_host_stdout;
}

void fd_set_test_pid(uint32_t pid) {
    g_host_test_pid = pid;
}
#endif

static uint32_t current_fd_pid(void) {
#ifdef NCOS_HOST_TEST
    return g_host_test_pid;
#else
    return sched_current_pid();
#endif
}

static bool fd_flush_entry(fd_entry_t *e) {
    if (!e || !e->in_use || !e->dirty) {
        return true;
    }
    if (e->backend == FD_BACKEND_RAMFS) {
        if (!ramfs_write(e->path, (const char *)e->buf, e->len, false)) {
            return false;
        }
        e->dirty = false;
        return true;
    }
    if (e->backend == FD_BACKEND_NCFS) {
        if (!ncfs_is_mounted() || !ncfs_write(e->path, e->buf, e->len)) {
            return false;
        }
        e->dirty = false;
        return true;
    }
    return false;
}

static bool fd_close_entry(fd_entry_t *e) {
    bool ok = true;
    if (!e || !e->in_use) {
        return false;
    }
    if (e->backend == FD_BACKEND_PIPE_R || e->backend == FD_BACKEND_PIPE_W) {
        kpipe_t *p = &g_pipes[e->pipe_idx];
        if (p->in_use) {
            if (e->backend == FD_BACKEND_PIPE_R && p->readers > 0U) {
                p->readers--;
            } else if (e->backend == FD_BACKEND_PIPE_W && p->writers > 0U) {
                p->writers--;
            }
            if (p->readers == 0U && p->writers == 0U) {
                kmemset(p, 0, sizeof(kpipe_t));
            }
        }
    } else {
        ok = fd_flush_entry(e);
    }
    kmemset(e, 0, sizeof(*e));
    return ok;
}

static fd_proc_table_t *fd_get_table(uint32_t pid, bool create) {
    size_t i;
    int free_slot = -1;
    for (i = 0U; i < FD_PROC_SLOTS; i++) {
        if (g_proc_fds[i].in_use && g_proc_fds[i].pid == pid) {
            return &g_proc_fds[i];
        }
        if (!g_proc_fds[i].in_use && free_slot < 0) {
            free_slot = (int)i;
        }
    }
    if (!create) {
        return NULL;
    }
#ifndef NCOS_HOST_TEST
    if (free_slot < 0) {
        for (i = 0U; i < FD_PROC_SLOTS; i++) {
            if (g_proc_fds[i].in_use && g_proc_fds[i].pid != 0U &&
                !sched_is_alive(g_proc_fds[i].pid)) {
                fd_cleanup_pid(g_proc_fds[i].pid);
                free_slot = (int)i;
                break;
            }
        }
    }
#endif
    if (free_slot < 0) {
        return NULL;
    }
    kmemset(&g_proc_fds[free_slot], 0, sizeof(fd_proc_table_t));
    g_proc_fds[free_slot].in_use = true;
    g_proc_fds[free_slot].pid = pid;
    return &g_proc_fds[free_slot];
}

void fd_cleanup_pid(uint32_t pid) {
    fd_proc_table_t *tbl = fd_get_table(pid, false);
    size_t i;
    if (!tbl) {
        return;
    }
    for (i = 0U; i < FD_MAX; i++) {
        if (tbl->fds[i].in_use) {
            (void)fd_close_entry(&tbl->fds[i]);
        }
    }
    kmemset(tbl, 0, sizeof(*tbl));
}

void fd_set_stdin_buf(const char *data, size_t len) {
    fd_proc_table_t *tbl = fd_get_table(current_fd_pid(), true);
    if (!tbl) {
        return;
    }
    if (!data || len == 0U) {
        tbl->stdin_len = 0U;
        tbl->stdin_pos = 0U;
        tbl->stdin_active = true;
        return;
    }
    if (len > sizeof(tbl->stdin_buf)) {
        len = sizeof(tbl->stdin_buf);
    }
    kmemcpy(tbl->stdin_buf, data, len);
    tbl->stdin_len = len;
    tbl->stdin_pos = 0U;
    tbl->stdin_active = true;
}

void fd_clear_stdin(void) {
    fd_proc_table_t *tbl = fd_get_table(current_fd_pid(), false);
    if (!tbl) {
        return;
    }
    tbl->stdin_len = 0U;
    tbl->stdin_pos = 0U;
    tbl->stdin_active = false;
}

void fd_reset_table(void) {
    fd_cleanup_pid(current_fd_pid());
#ifdef NCOS_HOST_TEST
    kmemset(g_host_stdout, 0, sizeof(g_host_stdout));
    g_host_stdout_len = 0U;
#endif
}

size_t fd_open_count(void) {
    fd_proc_table_t *tbl = fd_get_table(current_fd_pid(), false);
    size_t i;
    size_t cnt = 0U;
    if (!tbl) {
        return 0U;
    }
    for (i = 3U; i < FD_MAX; i++) {
        if (tbl->fds[i].in_use) {
            cnt++;
        }
    }
    return cnt;
}

size_t fd_pipe_active_count(void) {
    size_t i;
    size_t cnt = 0U;
    for (i = 0U; i < PIPE_MAX; i++) {
        if (g_pipes[i].in_use) {
            cnt++;
        }
    }
    return cnt;
}

static int alloc_fd_slot(fd_proc_table_t *tbl) {
    size_t i;
    for (i = 3U; i < FD_MAX; i++) {
        if (!tbl->fds[i].in_use) {
            return (int)i;
        }
    }
    return -1;
}

int64_t fd_pipe(int32_t out_fds[2]) {
    fd_proc_table_t *tbl = fd_get_table(current_fd_pid(), true);
    int pslot = -1;
    int rfd;
    int wfd;
    size_t i;

    if (!out_fds || !tbl) {
        return -1;
    }
    for (i = 0U; i < PIPE_MAX; i++) {
        if (!g_pipes[i].in_use) {
            pslot = (int)i;
            break;
        }
    }
    if (pslot < 0) {
        return -1;
    }

    rfd = alloc_fd_slot(tbl);
    if (rfd < 0) {
        return -1;
    }
    tbl->fds[rfd].in_use = true;
    wfd = alloc_fd_slot(tbl);
    if (wfd < 0) {
        tbl->fds[rfd].in_use = false;
        return -1;
    }

    kmemset(&g_pipes[pslot], 0, sizeof(kpipe_t));
    g_pipes[pslot].in_use  = true;
    g_pipes[pslot].readers = 1U;
    g_pipes[pslot].writers = 1U;

    kmemset(&tbl->fds[rfd], 0, sizeof(fd_entry_t));
    tbl->fds[rfd].in_use   = true;
    tbl->fds[rfd].backend  = FD_BACKEND_PIPE_R;
    tbl->fds[rfd].flags    = FD_O_RDONLY;
    tbl->fds[rfd].pipe_idx = (size_t)pslot;

    kmemset(&tbl->fds[wfd], 0, sizeof(fd_entry_t));
    tbl->fds[wfd].in_use   = true;
    tbl->fds[wfd].backend  = FD_BACKEND_PIPE_W;
    tbl->fds[wfd].flags    = FD_O_WRONLY;
    tbl->fds[wfd].pipe_idx = (size_t)pslot;

    out_fds[0] = (int32_t)rfd;
    out_fds[1] = (int32_t)wfd;
    return 0;
}

int64_t fd_open(const char *path, uint32_t flags) {
    fd_proc_table_t *tbl = fd_get_table(current_fd_pid(), true);
    int slot;
    fd_entry_t *e;
    bool is_ncfs = false;
    const char *real_path = path;

    if (!tbl || !path || path[0] == '\0') {
        return -1;
    }

    if (system_disk_active() && !kstrncmp(path, "/mnt/ncfs/", 10U)) {
        real_path = path + 10U;
        if (!*real_path || kstrlen(real_path) >= NCFS_NAME_MAX) return -1;
        is_ncfs = true;
    } else if (kstrncmp(path, "ncfs:", 5U) == 0) {
        is_ncfs = true;
        real_path = path + 5U;
        if (real_path[0] == '\0' || kstrlen(real_path) >= NCFS_NAME_MAX) {
            return -1;
        }
    } else if (path[0] != '/' || kstrlen(path) >= RAMFS_MAX_PATH || ramfs_is_dir(path)) {
        return -1;
    }

    if ((flags & FD_O_WRONLY) && system_disk_readonly() && (is_ncfs || persistent_path(path))) return -1;
    slot = alloc_fd_slot(tbl);
    if (slot < 0) {
        return -1;
    }

    e = &tbl->fds[slot];
    kmemset(e, 0, sizeof(*e));
    e->backend = is_ncfs ? FD_BACKEND_NCFS : FD_BACKEND_RAMFS;
    e->flags = flags;
    kstrncpy(e->path, real_path, sizeof(e->path));

    if ((flags & FD_O_TRUNC) != 0U) {
        if ((flags & FD_O_WRONLY) == 0U) {
            return -1;
        }
        e->len = 0U;
        e->pos = 0U;
        e->dirty = true;
        e->in_use = true;
        if ((flags & FD_O_CREAT) != 0U) {
            if (!fd_flush_entry(e)) {
                e->in_use = false;
                return -1;
            }
        }
        return (int64_t)slot;
    }

    if (is_ncfs) {
        size_t got = 0U;
        if (!ncfs_is_mounted()) {
            return -1;
        }
        if (ncfs_read(real_path, e->buf, FD_BUF_CAP, &got)) {
            e->len = got;
            e->pos = 0U;
            e->in_use = true;
            return (int64_t)slot;
        }
        if ((flags & FD_O_CREAT) != 0U && (flags & FD_O_WRONLY) != 0U) {
            e->len = 0U;
            e->pos = 0U;
            e->dirty = true;
            e->in_use = true;
            if (!fd_flush_entry(e)) {
                e->in_use = false;
                return -1;
            }
            return (int64_t)slot;
        }
        return -1;
    } else {
        size_t got = 0U;
        if (ramfs_read(real_path, (char *)e->buf, FD_BUF_CAP, &got)) {
            e->len = got;
            e->pos = 0U;
            e->in_use = true;
            return (int64_t)slot;
        }
        if ((flags & FD_O_CREAT) != 0U && (flags & FD_O_WRONLY) != 0U) {
            e->len = 0U;
            e->pos = 0U;
            e->dirty = true;
            e->in_use = true;
            if (!fd_flush_entry(e)) {
                e->in_use = false;
                return -1;
            }
            return (int64_t)slot;
        }
        return -1;
    }
}

int64_t fd_read(int fd, void *buf, size_t len) {
    fd_proc_table_t *tbl = fd_get_table(current_fd_pid(), false);
    fd_entry_t *e;
    size_t avail;
    size_t to_copy;

    if (!buf || !tbl || fd < 0 || fd >= (int)FD_MAX) {
        return -1;
    }
    if (fd == 0 && !tbl->fds[0].in_use) {
        if (!tbl->stdin_active) {
            return -1;
        }
        if (tbl->stdin_pos >= tbl->stdin_len) {
            return 0;
        }
        avail = tbl->stdin_len - tbl->stdin_pos;
        to_copy = (len < avail) ? len : avail;
        if (to_copy > 0U) {
            kmemcpy(buf, &tbl->stdin_buf[tbl->stdin_pos], to_copy);
            tbl->stdin_pos += to_copy;
        }
        return (int64_t)to_copy;
    }
    if ((fd == 1 || fd == 2) && !tbl->fds[fd].in_use) {
        return -1;
    }
    e = &tbl->fds[fd];
    if (!e->in_use) {
        return -1;
    }
    if (e->backend == FD_BACKEND_PIPE_W) {
        return -1;
    }
    if (e->backend == FD_BACKEND_PIPE_R) {
        kpipe_t *p = &g_pipes[e->pipe_idx];
        uint8_t *dst = (uint8_t *)buf;
        size_t got = 0U;
        if (!p->in_use) {
            return -1;
        }
        while (got < len && p->count > 0U) {
            dst[got++] = p->buf[p->head];
            p->head = (p->head + 1U) % PIPE_BUF_CAP;
            p->count--;
        }
        return (int64_t)got;
    }
    if (e->pos >= e->len) {
        return 0;
    }
    avail = e->len - e->pos;
    to_copy = (len < avail) ? len : avail;
    if (to_copy > 0U) {
        kmemcpy(buf, &e->buf[e->pos], to_copy);
        e->pos += to_copy;
    }
    return (int64_t)to_copy;
}

int64_t fd_write(int fd, const void *buf, size_t len) {
    fd_proc_table_t *tbl = fd_get_table(current_fd_pid(), false);
    fd_entry_t *e;
    size_t space;
    size_t to_copy;
    size_t i;

    if (!buf || fd < 1 || fd >= (int)FD_MAX) {
        return -1;
    }
    if ((fd == 1 || fd == 2) && (!tbl || !tbl->fds[fd].in_use)) {
        const char *s = (const char *)buf;
        for (i = 0U; i < len; i++) {
#ifdef NCOS_HOST_TEST
            if (g_host_stdout_len + 1U < sizeof(g_host_stdout)) {
                g_host_stdout[g_host_stdout_len++] = s[i];
                g_host_stdout[g_host_stdout_len] = '\0';
            }
#else
            kputc(s[i]);
#endif
        }
        return (int64_t)len;
    }
    if (!tbl) {
        return -1;
    }
    e = &tbl->fds[fd];
    if (!e->in_use) {
        return -1;
    }
    if (e->backend == FD_BACKEND_PIPE_R) {
        return -1;
    }
    if (e->backend == FD_BACKEND_PIPE_W) {
        kpipe_t *p = &g_pipes[e->pipe_idx];
        const uint8_t *src = (const uint8_t *)buf;
        size_t put = 0U;
        if (!p->in_use) {
            return -1;
        }
        if (p->readers == 0U) {
            return -32; /* -EPIPE: broken pipe */
        }
        while (put < len && p->count < PIPE_BUF_CAP) {
            p->buf[p->tail] = src[put++];
            p->tail = (p->tail + 1U) % PIPE_BUF_CAP;
            p->count++;
        }
        return (int64_t)put;
    }
    if ((e->flags & FD_O_WRONLY) == 0U) {
        return -1;
    }
    if (e->pos >= FD_BUF_CAP) {
        return 0;
    }
    space = FD_BUF_CAP - e->pos;
    to_copy = (len < space) ? len : space;
    if (to_copy > 0U) {
        kmemcpy(&e->buf[e->pos], buf, to_copy);
        e->pos += to_copy;
        if (e->pos > e->len) {
            e->len = e->pos;
        }
        e->dirty = true;
    }
    if (!fd_flush_entry(e)) {
        return -1;
    }
    return (int64_t)to_copy;
}

int64_t fd_close(int fd) {
    fd_proc_table_t *tbl = fd_get_table(current_fd_pid(), false);
    if (!tbl || fd < 0 || fd >= (int)FD_MAX) {
        return -1;
    }
    if (!tbl->fds[fd].in_use) {
        return -1;
    }
    return fd_close_entry(&tbl->fds[fd]) ? 0 : -1;
}

int64_t fd_dup2(int oldfd, int newfd) {
    fd_proc_table_t *tbl = fd_get_table(current_fd_pid(), false);
    fd_entry_t *src;
    if (!tbl || oldfd < 0 || oldfd >= (int)FD_MAX || newfd < 0 || newfd >= (int)FD_MAX) {
        return -1;
    }
    src = &tbl->fds[oldfd];
    if (!src->in_use) {
        return -1;
    }
    if (oldfd == newfd) {
        return (int64_t)newfd;
    }
    if (tbl->fds[newfd].in_use) {
        (void)fd_close_entry(&tbl->fds[newfd]);
    }
    tbl->fds[newfd] = *src;
    if (src->backend == FD_BACKEND_PIPE_R) {
        g_pipes[src->pipe_idx].readers++;
    } else if (src->backend == FD_BACKEND_PIPE_W) {
        g_pipes[src->pipe_idx].writers++;
    }
    return (int64_t)newfd;
}
