#include "ncos.h"

/*
 * NC-OS Per-Process File Descriptor Table (POSIX-like VFS + Anonymous Pipes)
 * fd 0 = stdin, fd 1 = stdout, fd 2 = stderr, fd 3..FD_MAX-1 = files & pipes
 * Supports RamFS ("/tmp/..."), NCFS ("ncfs:<name>"), and kernel pipe ring buffers.
 */

#define FD_BUF_CAP   1024U
#define PIPE_MAX     8U
#define PIPE_BUF_CAP 512U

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

static fd_entry_t g_fds[FD_MAX];
static kpipe_t    g_pipes[PIPE_MAX];
static char       g_stdin_pipe_buf[RAMFS_MAX_CONTENT];
static size_t     g_stdin_pipe_len = 0U;
static size_t     g_stdin_pipe_pos = 0U;
static bool       g_stdin_pipe_active = false;

#ifdef NCOS_HOST_TEST
static char   g_host_stdout[512];
static size_t g_host_stdout_len = 0U;

const char *fd_host_stdout_buf(void) {
    return g_host_stdout;
}
#endif

void fd_set_stdin_buf(const char *data, size_t len) {
    if (!data || len == 0U) {
        g_stdin_pipe_len = 0U;
        g_stdin_pipe_pos = 0U;
        g_stdin_pipe_active = true;
        return;
    }
    if (len > sizeof(g_stdin_pipe_buf)) {
        len = sizeof(g_stdin_pipe_buf);
    }
    kmemcpy(g_stdin_pipe_buf, data, len);
    g_stdin_pipe_len = len;
    g_stdin_pipe_pos = 0U;
    g_stdin_pipe_active = true;
}

void fd_clear_stdin(void) {
    g_stdin_pipe_len = 0U;
    g_stdin_pipe_pos = 0U;
    g_stdin_pipe_active = false;
}

void fd_reset_table(void) {
    kmemset(g_fds, 0, sizeof(g_fds));
    kmemset(g_pipes, 0, sizeof(g_pipes));
    fd_clear_stdin();
#ifdef NCOS_HOST_TEST
    kmemset(g_host_stdout, 0, sizeof(g_host_stdout));
    g_host_stdout_len = 0U;
#endif
}

size_t fd_open_count(void) {
    size_t i;
    size_t cnt = 0U;
    for (i = 3U; i < FD_MAX; i++) {
        if (g_fds[i].in_use) {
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

static int alloc_fd_slot(void) {
    size_t i;
    for (i = 3U; i < FD_MAX; i++) {
        if (!g_fds[i].in_use) {
            return (int)i;
        }
    }
    return -1;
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

int64_t fd_pipe(int32_t out_fds[2]) {
    int pslot = -1;
    int rfd;
    int wfd;
    size_t i;

    if (!out_fds) {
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

    rfd = alloc_fd_slot();
    if (rfd < 0) {
        return -1;
    }
    g_fds[rfd].in_use = true;
    wfd = alloc_fd_slot();
    if (wfd < 0) {
        g_fds[rfd].in_use = false;
        return -1;
    }

    kmemset(&g_pipes[pslot], 0, sizeof(kpipe_t));
    g_pipes[pslot].in_use  = true;
    g_pipes[pslot].readers = 1U;
    g_pipes[pslot].writers = 1U;

    kmemset(&g_fds[rfd], 0, sizeof(fd_entry_t));
    g_fds[rfd].in_use   = true;
    g_fds[rfd].backend  = FD_BACKEND_PIPE_R;
    g_fds[rfd].flags    = FD_O_RDONLY;
    g_fds[rfd].pipe_idx = (size_t)pslot;

    kmemset(&g_fds[wfd], 0, sizeof(fd_entry_t));
    g_fds[wfd].in_use   = true;
    g_fds[wfd].backend  = FD_BACKEND_PIPE_W;
    g_fds[wfd].flags    = FD_O_WRONLY;
    g_fds[wfd].pipe_idx = (size_t)pslot;

    out_fds[0] = (int32_t)rfd;
    out_fds[1] = (int32_t)wfd;
    return 0;
}

int64_t fd_open(const char *path, uint32_t flags) {
    int slot;
    fd_entry_t *e;
    bool is_ncfs = false;
    const char *real_path = path;

    if (!path || path[0] == '\0') {
        return -1;
    }

    if (kstrncmp(path, "ncfs:", 5U) == 0) {
        is_ncfs = true;
        real_path = path + 5U;
        if (real_path[0] == '\0' || kstrlen(real_path) >= NCFS_NAME_MAX) {
            return -1;
        }
    } else if (path[0] != '/' || kstrlen(path) >= RAMFS_MAX_PATH || ramfs_is_dir(path)) {
        return -1;
    }

    slot = alloc_fd_slot();
    if (slot < 0) {
        return -1;
    }

    e = &g_fds[slot];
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
    fd_entry_t *e;
    size_t avail;
    size_t to_copy;

    if (!buf || fd < 0 || fd >= (int)FD_MAX) {
        return -1;
    }
    if (fd == 0 && !g_fds[0].in_use) {
        if (!g_stdin_pipe_active) {
            return -1;
        }
        if (g_stdin_pipe_pos >= g_stdin_pipe_len) {
            return 0;
        }
        avail = g_stdin_pipe_len - g_stdin_pipe_pos;
        to_copy = (len < avail) ? len : avail;
        if (to_copy > 0U) {
            kmemcpy(buf, &g_stdin_pipe_buf[g_stdin_pipe_pos], to_copy);
            g_stdin_pipe_pos += to_copy;
        }
        return (int64_t)to_copy;
    }
    if ((fd == 1 || fd == 2) && !g_fds[fd].in_use) {
        return -1;
    }
    e = &g_fds[fd];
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
    fd_entry_t *e;
    size_t space;
    size_t to_copy;
    size_t i;

    if (!buf || fd < 1 || fd >= (int)FD_MAX) {
        return -1;
    }
    if ((fd == 1 || fd == 2) && !g_fds[fd].in_use) {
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

    e = &g_fds[fd];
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
    fd_entry_t *e;
    bool ok = true;

    if (fd < 0 || fd >= (int)FD_MAX) {
        return -1;
    }
    e = &g_fds[fd];
    if (!e->in_use) {
        return -1;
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
    return ok ? 0 : -1;
}

int64_t fd_dup2(int oldfd, int newfd) {
    fd_entry_t *src;
    if (oldfd < 0 || oldfd >= (int)FD_MAX || newfd < 0 || newfd >= (int)FD_MAX) {
        return -1;
    }
    src = &g_fds[oldfd];
    if (!src->in_use) {
        return -1;
    }
    if (oldfd == newfd) {
        return (int64_t)newfd;
    }
    if (g_fds[newfd].in_use) {
        (void)fd_close(newfd);
    }
    g_fds[newfd] = *src;
    if (src->backend == FD_BACKEND_PIPE_R) {
        g_pipes[src->pipe_idx].readers++;
    } else if (src->backend == FD_BACKEND_PIPE_W) {
        g_pipes[src->pipe_idx].writers++;
    }
    return (int64_t)newfd;
}
