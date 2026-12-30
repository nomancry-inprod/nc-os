#include "ncos.h"

/*
 * NC-OS Per-Process File Descriptor Table (POSIX-like VFS Layer)
 * fd 0 = stdin, fd 1 = stdout, fd 2 = stderr, fd 3..FD_MAX-1 = regular files
 * Supports RamFS paths ("/tmp/...", "/etc/...") and NCFS paths ("ncfs:<name>").
 */

#define FD_BUF_CAP 1024U

typedef enum {
    FD_BACKEND_NONE = 0,
    FD_BACKEND_RAMFS,
    FD_BACKEND_NCFS
} fd_backend_t;

typedef struct {
    bool         in_use;
    fd_backend_t backend;
    uint32_t     flags;
    char         path[RAMFS_MAX_PATH];
    uint8_t      buf[FD_BUF_CAP];
    size_t       len;
    size_t       pos;
    bool         dirty;
} fd_entry_t;

static fd_entry_t g_fds[FD_MAX];

#ifdef NCOS_HOST_TEST
static char   g_host_stdout[512];
static size_t g_host_stdout_len = 0U;

const char *fd_host_stdout_buf(void) {
    return g_host_stdout;
}
#endif

void fd_reset_table(void) {
    kmemset(g_fds, 0, sizeof(g_fds));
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

int64_t fd_open(const char *path, uint32_t flags) {
    int slot = -1;
    size_t i;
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
    } else if (path[0] != '/' || kstrlen(path) >= RAMFS_MAX_PATH) {
        return -1;
    }

    for (i = 3U; i < FD_MAX; i++) {
        if (!g_fds[i].in_use) {
            slot = (int)i;
            break;
        }
    }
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

    if (!buf || fd < 3 || fd >= (int)FD_MAX) {
        return -1;
    }
    e = &g_fds[fd];
    if (!e->in_use) {
        return -1;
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
    if (fd == 1 || fd == 2) {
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
    if (!e->in_use || (e->flags & FD_O_WRONLY) == 0U) {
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
    bool ok;

    if (fd < 3 || fd >= (int)FD_MAX) {
        return -1;
    }
    e = &g_fds[fd];
    if (!e->in_use) {
        return -1;
    }
    ok = fd_flush_entry(e);
    kmemset(e, 0, sizeof(*e));
    return ok ? 0 : -1;
}
