#include "ncfs2.h"

/* Compile-time layout assertions (strict ISO C99) */
typedef char ncfs2_assert_sb_size[(sizeof(ncfs2_super_t) == NCFS2_BLOCK_SIZE) ? 1 : -1];
typedef char ncfs2_assert_ino_size[(sizeof(ncfs2_inode_t) == NCFS2_INODE_SIZE) ? 1 : -1];
typedef char ncfs2_assert_de_size[(sizeof(ncfs2_dirent_t) == 64U) ? 1 : -1];

#define NCFS2_DIRENTS_PER_BLK (NCFS2_BLOCK_SIZE / sizeof(ncfs2_dirent_t))
#define NCFS2_INODES_PER_BLK  (NCFS2_BLOCK_SIZE / sizeof(ncfs2_inode_t))
#define NCFS2_SB_CRC_OFFSET   (15U * sizeof(uint32_t))

static ncfs2_blk_ops_t g_ops;
static bool            g_ops_bound = false;
static bool            g_mounted   = false;
static ncfs2_super_t   g_sb;
static uint8_t         g_blk_buf[NCFS2_BLOCK_SIZE];
static uint8_t         g_blk_buf2[NCFS2_BLOCK_SIZE];

static bool read_blk(uint32_t blk, void *buf) {
    uint32_t i;
    uint8_t *p = (uint8_t *)buf;
    uint32_t lba_base;
    if (!g_ops_bound || !g_ops.read_sector || !buf) {
        return false;
    }
    lba_base = NCFS2_BASE_SECTOR + blk * NCFS2_SECTORS_PER_BLK;
    for (i = 0U; i < NCFS2_SECTORS_PER_BLK; i++) {
        if (!g_ops.read_sector(lba_base + i, p + i * 512U)) {
            return false;
        }
    }
    return true;
}

static bool write_blk(uint32_t blk, const void *buf) {
    uint32_t i;
    const uint8_t *p = (const uint8_t *)buf;
    uint32_t lba_base;
    if (!g_ops_bound || !g_ops.write_sector || !buf) {
        return false;
    }
    lba_base = NCFS2_BASE_SECTOR + blk * NCFS2_SECTORS_PER_BLK;
    for (i = 0U; i < NCFS2_SECTORS_PER_BLK; i++) {
        if (!g_ops.write_sector(lba_base + i, p + i * 512U)) {
            return false;
        }
    }
    return true;
}

static uint32_t ncfs2_crc32(const uint8_t *data, size_t len) {
    uint32_t crc = 0xFFFFFFFFU;
    size_t i;
    int b;
    for (i = 0U; i < len; i++) {
        crc ^= (uint32_t)data[i];
        for (b = 0; b < 8; b++) {
            uint32_t mask = (uint32_t)-(int32_t)(crc & 1U);
            crc = (crc >> 1) ^ (0xEDB88320U & mask);
        }
    }
    return ~crc;
}

static uint32_t sb_calc_crc(const ncfs2_super_t *sb) {
    return ncfs2_crc32((const uint8_t *)sb, NCFS2_SB_CRC_OFFSET);
}

static bool sb_valid(const ncfs2_super_t *sb) {
    if (sb->magic != NCFS2_MAGIC || sb->version != NCFS2_VERSION) {
        return false;
    }
    if (sb->block_size != NCFS2_BLOCK_SIZE || sb->total_blocks <= NCFS2_DATA_START_BLK + 2U) {
        return false;
    }
    if (sb->root_ino != NCFS2_ROOT_INO) {
        return false;
    }
    return sb_calc_crc(sb) == sb->sb_crc32;
}

static bool flush_sb(void) {
    g_sb.sb_crc32 = sb_calc_crc(&g_sb);
    if (!write_blk(0U, &g_sb)) {
        return false;
    }
    return write_blk(g_sb.backup_sb_blk, &g_sb);
}

static bool bitmap_get(const uint8_t *bm, uint32_t idx) {
    return (bm[idx >> 3] & (uint8_t)(1U << (idx & 7U))) != 0U;
}

static void bitmap_set(uint8_t *bm, uint32_t idx) {
    bm[idx >> 3] |= (uint8_t)(1U << (idx & 7U));
}

static void bitmap_clear(uint8_t *bm, uint32_t idx) {
    bm[idx >> 3] &= (uint8_t)~(1U << (idx & 7U));
}

static uint32_t alloc_block(void) {
    uint32_t blk;
    if (g_sb.free_blocks == 0U || !read_blk(g_sb.block_bitmap_blk, g_blk_buf)) {
        return 0U;
    }
    for (blk = g_sb.data_start_blk; blk < g_sb.backup_sb_blk; blk++) {
        if (!bitmap_get(g_blk_buf, blk)) {
            bitmap_set(g_blk_buf, blk);
            if (!write_blk(g_sb.block_bitmap_blk, g_blk_buf)) {
                return 0U;
            }
            g_sb.free_blocks--;
            (void)flush_sb();
            kmemset(g_blk_buf, 0, NCFS2_BLOCK_SIZE);
            (void)write_blk(blk, g_blk_buf);
            return blk;
        }
    }
    return 0U;
}

static void free_block(uint32_t blk) {
    if (blk < g_sb.data_start_blk || blk >= g_sb.backup_sb_blk) {
        return;
    }
    if (!read_blk(g_sb.block_bitmap_blk, g_blk_buf)) {
        return;
    }
    if (bitmap_get(g_blk_buf, blk)) {
        bitmap_clear(g_blk_buf, blk);
        (void)write_blk(g_sb.block_bitmap_blk, g_blk_buf);
        g_sb.free_blocks++;
        (void)flush_sb();
    }
}

static uint32_t alloc_inode(void) {
    uint32_t ino;
    if (g_sb.free_inodes == 0U || !read_blk(g_sb.inode_bitmap_blk, g_blk_buf)) {
        return 0U;
    }
    for (ino = 1U; ino < g_sb.total_inodes; ino++) {
        if (!bitmap_get(g_blk_buf, ino)) {
            bitmap_set(g_blk_buf, ino);
            if (!write_blk(g_sb.inode_bitmap_blk, g_blk_buf)) {
                return 0U;
            }
            g_sb.free_inodes--;
            (void)flush_sb();
            return ino;
        }
    }
    return 0U;
}

static void free_inode(uint32_t ino) {
    if (ino == 0U || ino >= g_sb.total_inodes) {
        return;
    }
    if (!read_blk(g_sb.inode_bitmap_blk, g_blk_buf)) {
        return;
    }
    if (bitmap_get(g_blk_buf, ino)) {
        bitmap_clear(g_blk_buf, ino);
        (void)write_blk(g_sb.inode_bitmap_blk, g_blk_buf);
        g_sb.free_inodes++;
        (void)flush_sb();
    }
}

static bool read_inode(uint32_t ino, ncfs2_inode_t *out) {
    uint32_t blk;
    uint32_t off;
    if (ino == 0U || ino >= g_sb.total_inodes || !out) {
        return false;
    }
    blk = g_sb.inode_table_blk + (ino / NCFS2_INODES_PER_BLK);
    off = (ino % NCFS2_INODES_PER_BLK) * NCFS2_INODE_SIZE;
    if (!read_blk(blk, g_blk_buf)) {
        return false;
    }
    kmemcpy(out, g_blk_buf + off, sizeof(*out));
    return true;
}

static bool write_inode(uint32_t ino, const ncfs2_inode_t *in) {
    uint32_t blk;
    uint32_t off;
    ncfs2_inode_t tmp;
    if (ino == 0U || ino >= g_sb.total_inodes || !in) {
        return false;
    }
    tmp = *in;
    tmp.inode_crc32 = ncfs2_crc32((const uint8_t *)&tmp, 84U);
    blk = g_sb.inode_table_blk + (ino / NCFS2_INODES_PER_BLK);
    off = (ino % NCFS2_INODES_PER_BLK) * NCFS2_INODE_SIZE;
    if (!read_blk(blk, g_blk_buf)) {
        return false;
    }
    kmemcpy(g_blk_buf + off, &tmp, sizeof(tmp));
    return write_blk(blk, g_blk_buf);
}

static uint32_t dir_lookup(uint32_t dir_ino, const char *name, uint8_t *out_type) {
    ncfs2_inode_t dino;
    uint32_t b;
    uint32_t e;
    if (!read_inode(dir_ino, &dino) || dino.mode != NCFS2_TYPE_DIR) {
        return 0U;
    }
    for (b = 0U; b < NCFS2_DIRECT_BLKS; b++) {
        if (dino.direct[b] == 0U) {
            continue;
        }
        if (!read_blk(dino.direct[b], g_blk_buf2)) {
            return 0U;
        }
        for (e = 0U; e < NCFS2_DIRENTS_PER_BLK; e++) {
            const ncfs2_dirent_t *de = (const ncfs2_dirent_t *)(const void *)(g_blk_buf2 + e * sizeof(ncfs2_dirent_t));
            if (de->inode != 0U && kstrcmp(de->name, name) == 0) {
                if (out_type) {
                    *out_type = de->file_type;
                }
                return de->inode;
            }
        }
    }
    return 0U;
}

static bool dir_add(uint32_t dir_ino, const char *name, uint32_t child_ino, uint8_t ftype) {
    ncfs2_inode_t dino;
    size_t nlen = kstrlen(name);
    uint32_t b;
    uint32_t e;
    if (nlen == 0U || nlen >= NCFS2_NAME_MAX) {
        return false;
    }
    if (!read_inode(dir_ino, &dino) || dino.mode != NCFS2_TYPE_DIR) {
        return false;
    }
    for (b = 0U; b < NCFS2_DIRECT_BLKS; b++) {
        if (dino.direct[b] == 0U) {
            uint32_t nblk = alloc_block();
            if (nblk == 0U) {
                return false;
            }
            dino.direct[b] = nblk;
            dino.blocks_used++;
            dino.size += NCFS2_BLOCK_SIZE;
            if (!write_inode(dir_ino, &dino)) {
                return false;
            }
        }
        if (!read_blk(dino.direct[b], g_blk_buf2)) {
            return false;
        }
        for (e = 0U; e < NCFS2_DIRENTS_PER_BLK; e++) {
            ncfs2_dirent_t *de = (ncfs2_dirent_t *)(void *)(g_blk_buf2 + e * sizeof(ncfs2_dirent_t));
            if (de->inode == 0U) {
                kmemset(de, 0, sizeof(*de));
                de->inode = child_ino;
                de->rec_len = (uint16_t)sizeof(ncfs2_dirent_t);
                de->file_type = ftype;
                de->name_len = (uint8_t)nlen;
                kmemcpy(de->name, name, nlen);
                de->name[nlen] = '\0';
                return write_blk(dino.direct[b], g_blk_buf2);
            }
        }
    }
    return false;
}

static bool dir_remove(uint32_t dir_ino, const char *name) {
    ncfs2_inode_t dino;
    uint32_t b;
    uint32_t e;
    if (!read_inode(dir_ino, &dino) || dino.mode != NCFS2_TYPE_DIR) {
        return false;
    }
    for (b = 0U; b < NCFS2_DIRECT_BLKS; b++) {
        if (dino.direct[b] == 0U) {
            continue;
        }
        if (!read_blk(dino.direct[b], g_blk_buf2)) {
            return false;
        }
        for (e = 0U; e < NCFS2_DIRENTS_PER_BLK; e++) {
            ncfs2_dirent_t *de = (ncfs2_dirent_t *)(void *)(g_blk_buf2 + e * sizeof(ncfs2_dirent_t));
            if (de->inode != 0U && kstrcmp(de->name, name) == 0) {
                de->inode = 0U;
                return write_blk(dino.direct[b], g_blk_buf2);
            }
        }
    }
    return false;
}

static bool split_parent(const char *path, uint32_t *out_parent, char leaf[NCFS2_NAME_MAX]) {
    const char *p = path;
    uint32_t cur = NCFS2_ROOT_INO;
    char seg[NCFS2_NAME_MAX];
    if (!path || path[0] != '/') {
        return false;
    }
    while (*p == '/') {
        p++;
    }
    if (*p == '\0') {
        return false;
    }
    for (;;) {
        size_t len = 0U;
        while (*p != '\0' && *p != '/') {
            if (len + 1U >= NCFS2_NAME_MAX) {
                return false;
            }
            seg[len++] = *p++;
        }
        seg[len] = '\0';
        while (*p == '/') {
            p++;
        }
        if (kstrcmp(seg, "..") == 0) {
            return false;
        }
        if (*p == '\0') {
            *out_parent = cur;
            kstrncpy(leaf, seg, NCFS2_NAME_MAX);
            return true;
        }
        if (kstrcmp(seg, ".") != 0) {
            uint8_t ftype = 0U;
            uint32_t next = dir_lookup(cur, seg, &ftype);
            if (next == 0U || ftype != NCFS2_TYPE_DIR) {
                return false;
            }
            cur = next;
        }
    }
}

void ncfs2_bind_ops(ncfs2_blk_ops_t ops) {
    g_ops = ops;
    g_ops_bound = (ops.read_sector != NULL && ops.write_sector != NULL);
    g_mounted = false;
}

bool ncfs2_format(uint32_t total_sectors) {
    uint32_t total_blks;
    uint32_t i;
    ncfs2_inode_t root;

    if (!g_ops_bound || total_sectors <= NCFS2_BASE_SECTOR + (NCFS2_DATA_START_BLK + 4U) * NCFS2_SECTORS_PER_BLK) {
        return false;
    }
    total_blks = (total_sectors - NCFS2_BASE_SECTOR) / NCFS2_SECTORS_PER_BLK;
    if (total_blks > 32768U) {
        total_blks = 32768U;
    }

    kmemset(&g_sb, 0, sizeof(g_sb));
    g_sb.magic            = NCFS2_MAGIC;
    g_sb.version          = NCFS2_VERSION;
    g_sb.block_size       = NCFS2_BLOCK_SIZE;
    g_sb.total_blocks     = total_blks;
    g_sb.total_inodes     = NCFS2_TOTAL_INODES;
    g_sb.block_bitmap_blk = 1U;
    g_sb.inode_bitmap_blk = 2U;
    g_sb.inode_table_blk  = 3U;
    g_sb.inode_table_blks = NCFS2_INODE_TABLE_BLKS;
    g_sb.data_start_blk   = NCFS2_DATA_START_BLK;
    g_sb.backup_sb_blk    = total_blks - 1U;
    g_sb.root_ino         = NCFS2_ROOT_INO;
    g_sb.flags            = 1U;
    g_sb.free_blocks      = total_blks - NCFS2_DATA_START_BLK - 1U;
    g_sb.free_inodes      = NCFS2_TOTAL_INODES - 1U;

    /* Clear bitmaps & inode table */
    kmemset(g_blk_buf, 0, NCFS2_BLOCK_SIZE);
    for (i = 0U; i < NCFS2_DATA_START_BLK; i++) {
        bitmap_set(g_blk_buf, i);
    }
    bitmap_set(g_blk_buf, g_sb.backup_sb_blk);
    if (!write_blk(g_sb.block_bitmap_blk, g_blk_buf)) {
        return false;
    }

    kmemset(g_blk_buf, 0, NCFS2_BLOCK_SIZE);
    bitmap_set(g_blk_buf, 0U);
    bitmap_set(g_blk_buf, NCFS2_ROOT_INO);
    g_sb.free_inodes--;
    if (!write_blk(g_sb.inode_bitmap_blk, g_blk_buf)) {
        return false;
    }

    kmemset(g_blk_buf, 0, NCFS2_BLOCK_SIZE);
    for (i = 0U; i < g_sb.inode_table_blks; i++) {
        if (!write_blk(g_sb.inode_table_blk + i, g_blk_buf)) {
            return false;
        }
    }

    if (!flush_sb()) {
        return false;
    }

    kmemset(&root, 0, sizeof(root));
    root.mode = NCFS2_TYPE_DIR;
    root.link_count = 2U;
    if (!write_inode(NCFS2_ROOT_INO, &root)) {
        return false;
    }
    if (!dir_add(NCFS2_ROOT_INO, ".", NCFS2_ROOT_INO, NCFS2_TYPE_DIR) ||
        !dir_add(NCFS2_ROOT_INO, "..", NCFS2_ROOT_INO, NCFS2_TYPE_DIR)) {
        return false;
    }
    g_mounted = true;
    return true;
}

bool ncfs2_mount(void) {
    ncfs2_super_t tmp;
    if (!g_ops_bound) {
        return false;
    }
    if (read_blk(0U, &tmp) && sb_valid(&tmp)) {
        g_sb = tmp;
        g_mounted = true;
        return true;
    }
    if (tmp.backup_sb_blk > NCFS2_DATA_START_BLK && tmp.backup_sb_blk < 32768U) {
        if (read_blk(tmp.backup_sb_blk, &tmp) && sb_valid(&tmp)) {
            g_sb = tmp;
            g_mounted = true;
            return true;
        }
    }
    g_mounted = false;
    return false;
}

bool ncfs2_is_mounted(void) {
    return g_mounted;
}

bool ncfs2_mkdir(const char *path) {
    uint32_t parent = 0U;
    char leaf[NCFS2_NAME_MAX];
    uint32_t ino;
    ncfs2_inode_t dino;
    if (!g_mounted || !split_parent(path, &parent, leaf)) {
        return false;
    }
    if (dir_lookup(parent, leaf, NULL) != 0U) {
        return false;
    }
    ino = alloc_inode();
    if (ino == 0U) {
        return false;
    }
    kmemset(&dino, 0, sizeof(dino));
    dino.mode = NCFS2_TYPE_DIR;
    dino.link_count = 2U;
    if (!write_inode(ino, &dino)) {
        free_inode(ino);
        return false;
    }
    if (!dir_add(ino, ".", ino, NCFS2_TYPE_DIR) ||
        !dir_add(ino, "..", parent, NCFS2_TYPE_DIR) ||
        !dir_add(parent, leaf, ino, NCFS2_TYPE_DIR)) {
        free_inode(ino);
        return false;
    }
    return true;
}

bool ncfs2_write_file(const char *path, const void *data, uint32_t len) {
    uint32_t parent = 0U;
    char leaf[NCFS2_NAME_MAX];
    uint32_t ino;
    uint8_t existing_type = 0U;
    ncfs2_inode_t fino;
    uint32_t needed;
    uint32_t b;
    const uint8_t *src = (const uint8_t *)data;

    if (!g_mounted || (!data && len > 0U) || len > NCFS2_DIRECT_BLKS * NCFS2_BLOCK_SIZE) {
        return false;
    }
    if (!split_parent(path, &parent, leaf)) {
        return false;
    }
    ino = dir_lookup(parent, leaf, &existing_type);
    if (ino != 0U) {
        if (existing_type != NCFS2_TYPE_FILE || !read_inode(ino, &fino)) {
            return false;
        }
        for (b = 0U; b < NCFS2_DIRECT_BLKS; b++) {
            if (fino.direct[b] != 0U) {
                free_block(fino.direct[b]);
                fino.direct[b] = 0U;
            }
        }
        fino.blocks_used = 0U;
    } else {
        ino = alloc_inode();
        if (ino == 0U) {
            return false;
        }
        kmemset(&fino, 0, sizeof(fino));
        fino.mode = NCFS2_TYPE_FILE;
        fino.link_count = 1U;
        if (!dir_add(parent, leaf, ino, NCFS2_TYPE_FILE)) {
            free_inode(ino);
            return false;
        }
    }

    needed = (len + NCFS2_BLOCK_SIZE - 1U) / NCFS2_BLOCK_SIZE;
    for (b = 0U; b < needed; b++) {
        uint32_t blk = alloc_block();
        uint32_t off = b * NCFS2_BLOCK_SIZE;
        uint32_t chunk = len - off;
        if (blk == 0U) {
            return false;
        }
        if (chunk > NCFS2_BLOCK_SIZE) {
            chunk = NCFS2_BLOCK_SIZE;
        }
        kmemset(g_blk_buf, 0, NCFS2_BLOCK_SIZE);
        if (chunk > 0U) {
            kmemcpy(g_blk_buf, src + off, chunk);
        }
        if (!write_blk(blk, g_blk_buf)) {
            free_block(blk);
            return false;
        }
        fino.direct[b] = blk;
        fino.blocks_used++;
    }

    fino.size = len;
    fino.data_crc32 = (len > 0U) ? ncfs2_crc32(src, len) : 0U;
    return write_inode(ino, &fino);
}

bool ncfs2_read_file(const char *path, void *out, uint32_t out_cap, uint32_t *out_len) {
    uint32_t parent = 0U;
    char leaf[NCFS2_NAME_MAX];
    uint32_t ino;
    uint8_t ftype = 0U;
    ncfs2_inode_t fino;
    uint32_t rem;
    uint32_t pos = 0U;
    uint32_t b;
    uint8_t *dst = (uint8_t *)out;

    if (!g_mounted || !out || !split_parent(path, &parent, leaf)) {
        return false;
    }
    ino = dir_lookup(parent, leaf, &ftype);
    if (ino == 0U || ftype != NCFS2_TYPE_FILE || !read_inode(ino, &fino)) {
        return false;
    }
    if (fino.size > out_cap) {
        return false;
    }
    rem = fino.size;
    for (b = 0U; b < NCFS2_DIRECT_BLKS && rem > 0U; b++) {
        uint32_t chunk = (rem > NCFS2_BLOCK_SIZE) ? NCFS2_BLOCK_SIZE : rem;
        if (fino.direct[b] == 0U || !read_blk(fino.direct[b], g_blk_buf)) {
            return false;
        }
        kmemcpy(dst + pos, g_blk_buf, chunk);
        pos += chunk;
        rem -= chunk;
    }
    if (fino.size > 0U && ncfs2_crc32(dst, fino.size) != fino.data_crc32) {
        return false;
    }
    if (out_len) {
        *out_len = fino.size;
    }
    return true;
}

bool ncfs2_unlink(const char *path) {
    uint32_t parent = 0U;
    char leaf[NCFS2_NAME_MAX];
    uint32_t ino;
    uint8_t ftype = 0U;
    ncfs2_inode_t fino;
    uint32_t b;

    if (!g_mounted || !split_parent(path, &parent, leaf)) {
        return false;
    }
    ino = dir_lookup(parent, leaf, &ftype);
    if (ino == 0U || ftype != NCFS2_TYPE_FILE || !read_inode(ino, &fino)) {
        return false;
    }
    for (b = 0U; b < NCFS2_DIRECT_BLKS; b++) {
        if (fino.direct[b] != 0U) {
            free_block(fino.direct[b]);
        }
    }
    free_inode(ino);
    return dir_remove(parent, leaf);
}

void ncfs2_get_stats(ncfs2_stats_t *out) {
    if (!out) {
        return;
    }
    out->mounted      = g_mounted;
    out->total_blocks = g_mounted ? g_sb.total_blocks : 0U;
    out->free_blocks  = g_mounted ? g_sb.free_blocks : 0U;
    out->total_inodes = g_mounted ? g_sb.total_inodes : 0U;
    out->free_inodes  = g_mounted ? g_sb.free_inodes : 0U;
}
