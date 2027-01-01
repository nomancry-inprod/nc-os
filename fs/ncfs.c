#include "system_disk.h"
#include "ncos.h"

/*
 * NCFS — Persistent Block Filesystem for NC-OS (on top of 512B block device)
 * Disk layout (starting at NCFS_BASE_SECTOR = 64):
 *   Sector 64:       Superblock (magic "NCFS", version, entry_count, crc32)
 *   Sectors 65..66:  16 directory entries (64 bytes each = 1024 bytes)
 *   Sectors 68..195: Data blocks (16 files x 8 sectors = 4 KiB max per file)
 */

#define NCFS_MAGIC          0x4E434653U /* "NCFS" */
#define NCFS_VERSION        1U
#define NCFS_BASE_SECTOR    64U
#define NCFS_DIR_SECTORS    2U
#define NCFS_DATA_START     68U
#define NCFS_SECTORS_PER_F  8U
#define NCFS_MAX_FILE_BYTES (NCFS_SECTORS_PER_F * 512U)

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint32_t version;
    uint32_t max_files;
    uint32_t crc32;
} ncfs_super_t;

typedef struct __attribute__((packed)) {
    uint8_t  used;
    uint8_t  reserved[3];
    uint32_t size;
    uint32_t data_crc32;
    char     name[NCFS_NAME_MAX]; /* 32 bytes */
    uint8_t  pad[20];             /* Total = 64 bytes per entry */
} ncfs_dirent_t;

static ncfs_blk_ops_t g_ops;
static ncfs_dirent_t  g_dir[NCFS_MAX_FILES];
static bool           g_mounted = false;

static bool ncfs_name_valid(const char *name) {
    size_t len;
    size_t i;
    if (!name || name[0] == '\0') {
        return false;
    }
    len = kstrlen(name);
    if (len == 0U || len >= NCFS_NAME_MAX) {
        return false;
    }
    for (i = 0; i < len; i++) {
        char c = name[i];
        if (c == '/' || c == '\\' || c == ' ' || (unsigned char)c < 0x20U) {
            return false;
        }
        if (c == '.' && i + 1U < len && name[i + 1U] == '.') {
            return false;
        }
    }
    return true;
}

static bool ncfs_flush_metadata(void) {
    uint8_t sec[512];
    ncfs_super_t sb;
    uint8_t dir_raw[1024];

    if (!g_ops.write_sector) {
        return false;
    }
    kmemset(dir_raw, 0, sizeof(dir_raw));
    kmemcpy(dir_raw, g_dir, sizeof(g_dir));

    if (!g_ops.write_sector(NCFS_BASE_SECTOR + 1U, dir_raw)) {
        return false;
    }
    if (!g_ops.write_sector(NCFS_BASE_SECTOR + 2U, dir_raw + 512U)) {
        return false;
    }

    sb.magic     = NCFS_MAGIC;
    sb.version   = NCFS_VERSION;
    sb.max_files = NCFS_MAX_FILES;
    sb.crc32     = kcrc32(dir_raw, sizeof(dir_raw));

    kmemset(sec, 0, sizeof(sec));
    kmemcpy(sec, &sb, sizeof(sb));
    return g_ops.write_sector(NCFS_BASE_SECTOR, sec);
}

void ncfs_bind_ops(ncfs_blk_ops_t ops) {
    g_ops     = ops;
    g_mounted = false;
    kmemset(g_dir, 0, sizeof(g_dir));
}

bool ncfs_mount(void) {
    uint8_t sec[512];
    uint8_t dir_raw[1024];
    ncfs_super_t sb;

    g_mounted = false;
    if (!g_ops.read_sector) {
        return false;
    }
    if (!g_ops.read_sector(NCFS_BASE_SECTOR, sec)) {
        return false;
    }
    kmemcpy(&sb, sec, sizeof(sb));
    if (sb.magic != NCFS_MAGIC || sb.version != NCFS_VERSION || sb.max_files != NCFS_MAX_FILES) {
        return false;
    }
    if (!g_ops.read_sector(NCFS_BASE_SECTOR + 1U, dir_raw) ||
        !g_ops.read_sector(NCFS_BASE_SECTOR + 2U, dir_raw + 512U)) {
        return false;
    }
    if (kcrc32(dir_raw, sizeof(dir_raw)) != sb.crc32) {
        return false;
    }
    kmemcpy(g_dir, dir_raw, sizeof(g_dir));
    g_mounted = true;
    return true;
}

bool ncfs_format(void) {
    if (system_disk_active()) return false;
    if (!g_ops.write_sector) {
        return false;
    }
    kmemset(g_dir, 0, sizeof(g_dir));
    if (!ncfs_flush_metadata()) {
        return false;
    }
    g_mounted = true;
    return true;
}

bool ncfs_is_mounted(void) {
    if (system_disk_active()) return true;
    return g_mounted;
}

static bool volume_path(const char *name, char *path) {
    if (!ncfs_name_valid(name)) return false;
    kstrncpy(path, "/mnt/ncfs/", RAMFS_MAX_PATH);
    kstrncpy(path + 10, name, RAMFS_MAX_PATH - 10U);
    return true;
}

bool ncfs_write(const char *name, const uint8_t *data, size_t len) {
    if (system_disk_active()) {
        char path[RAMFS_MAX_PATH];
        return !system_disk_readonly() && volume_path(name, path) &&
               len <= NCFS_MAX_FILE_BYTES && ncfs2_write_file(path, data, (uint32_t)len);
    }
    size_t i;
    int slot = -1;
    uint64_t base_sec;
    size_t s;

    if (!g_mounted || !ncfs_name_valid(name) || (!data && len > 0U) || len > NCFS_MAX_FILE_BYTES) {
        return false;
    }

    for (i = 0; i < NCFS_MAX_FILES; i++) {
        if (g_dir[i].used && kstrcmp(g_dir[i].name, name) == 0) {
            slot = (int)i;
            break;
        }
        if (!g_dir[i].used && slot < 0) {
            slot = (int)i;
        }
    }
    if (slot < 0) {
        return false;
    }

    base_sec = NCFS_DATA_START + (uint64_t)slot * NCFS_SECTORS_PER_F;
    for (s = 0; s < NCFS_SECTORS_PER_F; s++) {
        uint8_t buf[512];
        size_t off = s * 512U;
        if (off >= len && s > 0U) {
            break;
        }
        kmemset(buf, 0, sizeof(buf));
        if (off < len) {
            size_t chunk = len - off;
            if (chunk > 512U) {
                chunk = 512U;
            }
            kmemcpy(buf, data + off, chunk);
        }
        if (!g_ops.write_sector(base_sec + (uint64_t)s, buf)) {
            return false;
        }
    }

    g_dir[slot].used       = 1U;
    g_dir[slot].size       = (uint32_t)len;
    g_dir[slot].data_crc32 = (len > 0U) ? kcrc32(data, len) : 0U;
    kstrncpy(g_dir[slot].name, name, NCFS_NAME_MAX);
    return ncfs_flush_metadata();
}

bool ncfs_read(const char *name, uint8_t *out_buf, size_t out_cap, size_t *out_len) {
    if (system_disk_active()) {
        char path[RAMFS_MAX_PATH];
        uint32_t length;
        if (!volume_path(name, path) || !ncfs2_read_file(path, out_buf, (uint32_t)out_cap, &length))
            return false;
        if (out_len) *out_len = length;
        return true;
    }
    size_t i;
    int slot = -1;
    uint64_t base_sec;
    size_t sz;
    size_t copied = 0U;
    size_t s;

    if (!g_mounted || !ncfs_name_valid(name) || !out_buf || out_cap == 0U) {
        return false;
    }
    for (i = 0; i < NCFS_MAX_FILES; i++) {
        if (g_dir[i].used && kstrcmp(g_dir[i].name, name) == 0) {
            slot = (int)i;
            break;
        }
    }
    if (slot < 0) {
        return false;
    }

    sz = g_dir[slot].size;
    if (sz > out_cap || sz > NCFS_MAX_FILE_BYTES) {
        return false;
    }

    base_sec = NCFS_DATA_START + (uint64_t)slot * NCFS_SECTORS_PER_F;
    for (s = 0; s < NCFS_SECTORS_PER_F && copied < sz; s++) {
        uint8_t buf[512];
        size_t chunk = sz - copied;
        if (chunk > 512U) {
            chunk = 512U;
        }
        if (!g_ops.read_sector(base_sec + (uint64_t)s, buf)) {
            return false;
        }
        kmemcpy(out_buf + copied, buf, chunk);
        copied += chunk;
    }

    if (sz > 0U && kcrc32(out_buf, sz) != g_dir[slot].data_crc32) {
        return false; /* Bit-rot / corruption detected */
    }
    if (out_len) {
        *out_len = sz;
    }
    return true;
}

bool ncfs_delete(const char *name) {
    if (system_disk_active()) {
        char path[RAMFS_MAX_PATH];
        return !system_disk_readonly() && volume_path(name, path) && ncfs2_unlink(path);
    }
    size_t i;
    if (!g_mounted || !ncfs_name_valid(name)) {
        return false;
    }
    for (i = 0; i < NCFS_MAX_FILES; i++) {
        if (g_dir[i].used && kstrcmp(g_dir[i].name, name) == 0) {
            kmemset(&g_dir[i], 0, sizeof(ncfs_dirent_t));
            return ncfs_flush_metadata();
        }
    }
    return false;
}

size_t ncfs_list(ncfs_stat_t *out, size_t max_items) {
    if (system_disk_active()) {
        ramfs_stat_t items[NCFS_MAX_FILES];
        if (!out) return 0;
        size_t n = ncfs2_list("/mnt/ncfs", items, max_items < NCFS_MAX_FILES ? max_items : NCFS_MAX_FILES);
        for (size_t j = 0; j < n; ++j) {
            kstrncpy(out[j].name, items[j].path + 10, NCFS_NAME_MAX);
            out[j].size = items[j].size;
        }
        return n;
    }
    size_t count = 0U;
    size_t i;
    if (!g_mounted || !out || max_items == 0U) {
        return 0U;
    }
    for (i = 0; i < NCFS_MAX_FILES && count < max_items; i++) {
        if (g_dir[i].used) {
            kstrncpy(out[count].name, g_dir[i].name, NCFS_NAME_MAX);
            out[count].size = g_dir[i].size;
            count++;
        }
    }
    return count;
}
