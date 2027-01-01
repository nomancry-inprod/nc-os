#include "system_disk.h"
#include "ncos.h"
#include "user_bins_gen.h"

typedef struct {
    bool   used;
    bool   readonly;
    bool   is_dir;
    char   path[RAMFS_MAX_PATH];
    char   data[RAMFS_MAX_CONTENT];
    size_t size;
} ramfs_node_t;

static ramfs_node_t g_nodes[RAMFS_MAX_FILES];

static bool path_is_valid(const char *path) {
    size_t len;
    size_t i;
    if (!path || path[0] != '/') {
        return false;
    }
    len = kstrlen(path);
    if (len < 2 || len >= RAMFS_MAX_PATH) {
        return false;
    }
    for (i = 0; i < len; i++) {
        if (path[i] == '.' && i + 1 < len && path[i + 1] == '.') {
            return false; /* Block path traversal */
        }
        if ((unsigned char)path[i] < 0x20U || path[i] == ' ') {
            return false;
        }
    }
    return true;
}

void ramfs_init(void) {
    const char *motd =
        "NC-OS v" NCOS_VERSION " (" NCOS_ARCH " Bare-Metal AI Kernel)\n"
        "Built from scratch in Strict ISO C99 + GAS Assembly.\n"
        "Type 'help' for commands or 'ai ask <query>' for the neural core.\n";
    const char *model_info =
        "Model: NC-MLP-Q16 (64 -> 16 ReLU -> 6 Intents)\n"
        "Math: Pure integer Q16.16 fixed-point (zero FPU/SSE)\n"
        "Online Learning: Enabled ('ai train <intent> <phrase>')\n";

    kmemset(g_nodes, 0, sizeof(g_nodes));
    (void)ramfs_mkdir("/etc");
    (void)ramfs_mkdir("/tmp");
    (void)ramfs_mkdir("/bin");
    (void)ramfs_mkdir("/home");
    (void)ramfs_mkdir("/mnt");
    (void)ramfs_mkdir("/mnt/ncfs");
    ramfs_write("/etc/motd", motd, kstrlen(motd), true);
    ramfs_write("/etc/model.info", model_info, kstrlen(model_info), true);
    ramfs_write("/bin/sysinfo.elf", (const char *)g_user_bin_sysinfo, g_user_bin_sysinfo_len, true);
    ramfs_write("/bin/heapdemo.elf", (const char *)g_user_bin_heapdemo, g_user_bin_heapdemo_len, true);
    ramfs_write("/bin/aiclient.elf", (const char *)g_user_bin_aiclient, g_user_bin_aiclient_len, true);
    ramfs_write("/bin/worker.elf", (const char *)g_user_bin_worker, g_user_bin_worker_len, true);
    ramfs_write("/bin/spawndemo.elf", (const char *)g_user_bin_spawndemo, g_user_bin_spawndemo_len, true);
    ramfs_write("/bin/ugrep.elf", (const char *)g_user_bin_ugrep, g_user_bin_ugrep_len, true);
    ramfs_write("/bin/uwc.elf", (const char *)g_user_bin_uwc, g_user_bin_uwc_len, true);
    ramfs_write("/bin/uls.elf", (const char *)g_user_bin_uls, g_user_bin_uls_len, true);
    ramfs_write("/bin/ucat.elf", (const char *)g_user_bin_ucat, g_user_bin_ucat_len, true);
    ramfs_write("/bin/shmdemo.elf", (const char *)g_user_bin_shmdemo, g_user_bin_shmdemo_len, true);
    ramfs_write("/bin/usig.elf", (const char *)g_user_bin_usig, g_user_bin_usig_len, true);
    ramfs_write("/bin/ufsmgr.elf", (const char *)g_user_bin_ufsmgr, g_user_bin_ufsmgr_len, true);
    ramfs_write("/bin/ummap.elf", (const char *)g_user_bin_ummap, g_user_bin_ummap_len, true);
    ramfs_write("/bin/udate.elf", (const char *)g_user_bin_udate, g_user_bin_udate_len, true);
    ramfs_write("/bin/umv.elf", (const char *)g_user_bin_umv, g_user_bin_umv_len, true);
    ramfs_write("/bin/ups.elf", (const char *)g_user_bin_ups, g_user_bin_ups_len, true);
    ramfs_write("/bin/uhead.elf", (const char *)g_user_bin_uhead, g_user_bin_uhead_len, true);
    ramfs_write("/bin/ucp.elf", (const char *)g_user_bin_ucp, g_user_bin_ucp_len, true);
    ramfs_write("/bin/utail.elf", (const char *)g_user_bin_utail, g_user_bin_utail_len, true);
    ramfs_write("/bin/usort.elf", (const char *)g_user_bin_usort, g_user_bin_usort_len, true);
    ramfs_write("/bin/uuniq.elf", (const char *)g_user_bin_uuniq, g_user_bin_uuniq_len, true);
}

bool ramfs_mkdir(const char *path) {
    if (persistent_path(path)) return !system_disk_readonly() && path_is_valid(path) && ncfs2_mkdir(path);
    size_t i;
    int free_slot = -1;

    if (!path_is_valid(path)) {
        return false;
    }
    for (i = 0; i < RAMFS_MAX_FILES; i++) {
        if (g_nodes[i].used) {
            if (kstrcmp(g_nodes[i].path, path) == 0) {
                return false; /* Already exists */
            }
        } else if (free_slot < 0) {
            free_slot = (int)i;
        }
    }
    if (free_slot < 0) {
        return false;
    }

    g_nodes[free_slot].used     = true;
    g_nodes[free_slot].readonly = false;
    g_nodes[free_slot].is_dir   = true;
    g_nodes[free_slot].size     = 0U;
    kstrncpy(g_nodes[free_slot].path, path, RAMFS_MAX_PATH);
    return true;
}

bool ramfs_is_dir(const char *path) {
    if (persistent_path(path)) {
        ramfs_stat_t item;
        return path_is_valid(path) && ncfs2_stat(path, &item) && item.is_dir;
    }
    size_t i;
    if (!path) {
        return false;
    }
    if (kstrcmp(path, "/") == 0) {
        return true;
    }
    if (!path_is_valid(path)) {
        return false;
    }
    for (i = 0; i < RAMFS_MAX_FILES; i++) {
        if (g_nodes[i].used && g_nodes[i].is_dir && kstrcmp(g_nodes[i].path, path) == 0) {
            return true;
        }
    }
    return false;
}

bool ramfs_write(const char *path, const char *data, size_t len, bool readonly) {
    if (persistent_path(path)) {
        return !system_disk_readonly() && path_is_valid(path) && len < RAMFS_MAX_CONTENT &&
               ncfs2_write_file(path, data, (uint32_t)len);
    }
    size_t i;
    int free_slot = -1;

    if (!path_is_valid(path) || (!data && len > 0) || len >= RAMFS_MAX_CONTENT) {
        return false;
    }

    for (i = 0; i < RAMFS_MAX_FILES; i++) {
        if (g_nodes[i].used) {
            if (kstrcmp(g_nodes[i].path, path) == 0) {
                if (g_nodes[i].readonly || g_nodes[i].is_dir) {
                    return false;
                }
                if (len > 0) {
                    kmemcpy(g_nodes[i].data, data, len);
                }
                g_nodes[i].data[len] = '\0';
                g_nodes[i].size = len;
                g_nodes[i].readonly = readonly;
                return true;
            }
        } else if (free_slot < 0) {
            free_slot = (int)i;
        }
    }

    if (free_slot < 0) {
        return false;
    }

    g_nodes[free_slot].used     = true;
    g_nodes[free_slot].readonly = readonly;
    g_nodes[free_slot].is_dir   = false;
    kstrncpy(g_nodes[free_slot].path, path, RAMFS_MAX_PATH);
    if (len > 0) {
        kmemcpy(g_nodes[free_slot].data, data, len);
    }
    g_nodes[free_slot].data[len] = '\0';
    g_nodes[free_slot].size = len;
    return true;
}

bool ramfs_read(const char *path, char *out_buf, size_t out_cap, size_t *out_len) {
    if (persistent_path(path)) {
        uint32_t size;
        if (!path_is_valid(path) || !out_buf || !out_cap ||
            !ncfs2_read_file(path, out_buf, (uint32_t)(out_cap - 1U), &size)) return false;
        out_buf[size] = '\0';
        if (out_len) *out_len = size;
        return true;
    }
    size_t i;
    if (!path_is_valid(path) || !out_buf || out_cap == 0) {
        return false;
    }
    for (i = 0; i < RAMFS_MAX_FILES; i++) {
        if (g_nodes[i].used && !g_nodes[i].is_dir && kstrcmp(g_nodes[i].path, path) == 0) {
            size_t to_copy = g_nodes[i].size;
            if (to_copy >= out_cap) {
                to_copy = out_cap - 1U;
            }
            if (to_copy > 0) {
                kmemcpy(out_buf, g_nodes[i].data, to_copy);
            }
            out_buf[to_copy] = '\0';
            if (out_len) {
                *out_len = to_copy;
            }
            return true;
        }
    }
    return false;
}

bool ramfs_delete(const char *path) {
    if (persistent_path(path)) return !system_disk_readonly() && path_is_valid(path) && ncfs2_unlink(path);
    size_t i;
    if (!path_is_valid(path)) {
        return false;
    }
    for (i = 0; i < RAMFS_MAX_FILES; i++) {
        if (g_nodes[i].used && kstrcmp(g_nodes[i].path, path) == 0) {
            if (g_nodes[i].readonly) {
                return false;
            }
            kmemset(&g_nodes[i], 0, sizeof(ramfs_node_t));
            return true;
        }
    }
    return false;
}

bool ramfs_stat(const char *path, ramfs_stat_t *out) {
    if (persistent_path(path)) {
        if (!path_is_valid(path) || !ncfs2_stat(path, out)) return false;
        out->readonly = system_disk_readonly();
        return true;
    }
    size_t i;
    if (!path_is_valid(path) || !out) {
        return false;
    }
    for (i = 0; i < RAMFS_MAX_FILES; i++) {
        if (g_nodes[i].used && kstrcmp(g_nodes[i].path, path) == 0) {
            kstrncpy(out->path, g_nodes[i].path, RAMFS_MAX_PATH);
            out->size     = g_nodes[i].size;
            out->readonly = g_nodes[i].readonly;
            out->is_dir   = g_nodes[i].is_dir;
            return true;
        }
    }
    return false;
}

size_t ramfs_list(ramfs_stat_t *out, size_t max_items) {
    size_t count = 0;
    size_t i;
    if (!out || max_items == 0) {
        return 0;
    }
    for (i = 0; i < RAMFS_MAX_FILES && count < max_items; i++) {
        if (g_nodes[i].used) {
            kstrncpy(out[count].path, g_nodes[i].path, RAMFS_MAX_PATH);
            out[count].size     = g_nodes[i].size;
            out[count].readonly = g_nodes[i].readonly;
            out[count].is_dir   = g_nodes[i].is_dir;
            count++;
        }
    }
    if (system_disk_active()) {
        for (size_t n = 0; n < count && count < max_items; ++n) {
            if (out[n].is_dir && (persistent_path(out[n].path) ||
                !kstrcmp(out[n].path, "/etc") || !kstrcmp(out[n].path, "/home"))) {
                size_t added = ncfs2_list(out[n].path, out + count, max_items - count);
                for (size_t j = 0; j < added; ++j) out[count + j].readonly = system_disk_readonly();
                count += added;
            }
        }
    }
    return count;
}
