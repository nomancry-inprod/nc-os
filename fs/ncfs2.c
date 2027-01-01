#include "ncfs2.h"

#define MAP_BITS (NCFS2_BLOCK_SIZE * 8U)
#define MAX_BLOCKS (UINT32_MAX / NCFS2_SECTORS_PER_BLK)
static uint32_t maps(uint32_t blocks) { return (blocks + MAP_BITS - 1U) / MAP_BITS; }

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
    if (!g_ops_bound || !g_ops.read_sector || !buf || blk >= MAX_BLOCKS) {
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
    if (!g_ops_bound || !g_ops.write_sector || !buf || blk >= MAX_BLOCKS) {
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
    if (sb->root_ino != NCFS2_ROOT_INO || sb->total_blocks > MAX_BLOCKS ||
        sb->total_inodes != NCFS2_TOTAL_INODES || sb->block_bitmap_blk != 1U ||
        sb->inode_bitmap_blk != maps(sb->total_blocks) + 1U ||
        sb->inode_table_blk != sb->inode_bitmap_blk + 1U ||
        sb->inode_table_blks != NCFS2_INODE_TABLE_BLKS ||
        sb->data_start_blk != sb->inode_table_blk + NCFS2_INODE_TABLE_BLKS || sb->backup_sb_blk != sb->total_blocks - 1U) {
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
    if (!g_sb.free_blocks) return 0;
    for (uint32_t page = 0; page < maps(g_sb.total_blocks); ++page) {
        uint32_t map = g_sb.block_bitmap_blk + page;
        if (!read_blk(map, g_blk_buf)) return 0;
        for (uint32_t bit = 0; bit < MAP_BITS; ++bit) {
            uint32_t blk = page * MAP_BITS + bit;
            if (blk >= g_sb.backup_sb_blk) return 0;
            if (blk < g_sb.data_start_blk || bitmap_get(g_blk_buf, bit)) continue;
            bitmap_set(g_blk_buf, bit);
            if (!write_blk(map, g_blk_buf)) return 0;
            --g_sb.free_blocks;
            if (!flush_sb()) return 0;
            kmemset(g_blk_buf, 0, NCFS2_BLOCK_SIZE);
            return write_blk(blk, g_blk_buf) ? blk : 0;
        }
    }
    return 0;
}

static void free_block(uint32_t blk) {
    uint32_t map = g_sb.block_bitmap_blk + blk / MAP_BITS;
    uint32_t bit = blk % MAP_BITS;
    if (blk < g_sb.data_start_blk || blk >= g_sb.backup_sb_blk ||
        !read_blk(map, g_blk_buf) || !bitmap_get(g_blk_buf, bit)) return;
    bitmap_clear(g_blk_buf, bit);
    if (write_blk(map, g_blk_buf)) {
        ++g_sb.free_blocks;
        (void)flush_sb();
    }
}

static uint32_t alloc_inode(void) {
    uint32_t ino;
    if (g_sb.free_inodes == 0U || !read_blk(g_sb.inode_bitmap_blk, g_blk_buf)) {
        return 0U;
    }
    for (ino = NCFS2_ROOT_INO + 1U; ino < g_sb.total_inodes; ino++) {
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
    if (out->inode_crc32 != ncfs2_crc32((const uint8_t *)out, 84U) ||
        out->size > NCFS2_DIRECT_BLKS * NCFS2_BLOCK_SIZE ||
        out->blocks_used > NCFS2_DIRECT_BLKS) return false;
    for (uint32_t i = 0; i < NCFS2_DIRECT_BLKS; ++i) {
        uint32_t block = out->direct[i];
        if (block && (block < g_sb.data_start_blk || block >= g_sb.backup_sb_blk)) return false;
    }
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
            if (de->inode != 0U && de->name_len < NCFS2_NAME_MAX && de->name[de->name_len] == 0 && kstrcmp(de->name, name) == 0) {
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
            if (de->inode != 0U && de->name_len < NCFS2_NAME_MAX && de->name[de->name_len] == 0 && kstrcmp(de->name, name) == 0) {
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
        if (kstrcmp(seg, "..") == 0 || (kstrcmp(seg, ".") == 0 && !*p)) {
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
    uint32_t pages = maps(total_blks);

    kmemset(&g_sb, 0, sizeof(g_sb));
    g_sb.magic            = NCFS2_MAGIC;
    g_sb.version          = NCFS2_VERSION;
    g_sb.block_size       = NCFS2_BLOCK_SIZE;
    g_sb.total_blocks     = total_blks;
    g_sb.total_inodes     = NCFS2_TOTAL_INODES;
    g_sb.block_bitmap_blk = 1U;
    g_sb.inode_bitmap_blk = 1U + pages;
    g_sb.inode_table_blk  = 2U + pages;
    g_sb.inode_table_blks = NCFS2_INODE_TABLE_BLKS;
    g_sb.data_start_blk   = NCFS2_DATA_START_BLK + pages - 1U;
    g_sb.backup_sb_blk    = total_blks - 1U;
    g_sb.root_ino         = NCFS2_ROOT_INO;
    g_sb.flags            = 1U;
    g_sb.free_blocks      = total_blks - g_sb.data_start_blk - 1U;
    g_sb.free_inodes      = NCFS2_TOTAL_INODES - 1U; /* inode zero reserved */

    /* A one-page bitmap retains the original NCFS2 disk layout. */
    for (uint32_t page = 0; page < pages; ++page) {
        kmemset(g_blk_buf, 0, NCFS2_BLOCK_SIZE);
        if (!page) {
            for (i = 0; i < g_sb.data_start_blk; ++i) bitmap_set(g_blk_buf, i);
        }
        if (page + 1U == pages) bitmap_set(g_blk_buf, g_sb.backup_sb_blk % MAP_BITS);
        if (!write_blk(g_sb.block_bitmap_blk + page, g_blk_buf)) return false;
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
    return ncfs2_mount_sized(0);
}

bool ncfs2_mount_sized(uint32_t blocks) {
    ncfs2_super_t tmp = {0};
    g_mounted = false;
    if (!g_ops_bound) {
        return false;
    }
    if (read_blk(0U, &tmp) && sb_valid(&tmp) && (!blocks || tmp.total_blocks == blocks)) {
        g_sb = tmp;
        g_mounted = true;
        return true;
    }
    uint32_t backup = blocks ? blocks - 1U : tmp.backup_sb_blk;
    if (backup > NCFS2_DATA_START_BLK && backup < MAX_BLOCKS) {
        if (read_blk(backup, &tmp) && sb_valid(&tmp) && tmp.backup_sb_blk == backup) {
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
    ncfs2_inode_t prior = {0};
    if (ino && (existing_type != NCFS2_TYPE_FILE || !read_inode(ino, &prior))) return false;
    /* Do not recycle blocks still owned by the old inode. A failed write
     * must leave its previous contents reachable. Publish new names last. */
    kmemset(&fino, 0, sizeof(fino));
    fino.mode = NCFS2_TYPE_FILE;
    fino.link_count = 1U;
    needed = (len + NCFS2_BLOCK_SIZE - 1U) / NCFS2_BLOCK_SIZE;
    if (needed > g_sb.free_blocks) return false;
    for (b = 0U; b < needed; b++) {
        uint32_t blk = alloc_block();
        uint32_t off = b * NCFS2_BLOCK_SIZE;
        uint32_t chunk = len - off;
        if (blk == 0U) {
            goto discard;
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
            goto discard;
        }
        fino.direct[b] = blk;
        fino.blocks_used++;
    }

    fino.size = len;
    fino.data_crc32 = (len > 0U) ? ncfs2_crc32(src, len) : 0U;
    if (ino) {
        if (!write_inode(ino, &fino)) goto discard;
        for (b = 0; b < prior.blocks_used; ++b) free_block(prior.direct[b]);
    } else {
        ino = alloc_inode();
        if (!ino) goto discard;
        if (!write_inode(ino, &fino) || !dir_add(parent, leaf, ino, NCFS2_TYPE_FILE)) {
            free_inode(ino);
            goto discard;
        }
    }
    return true;

discard:
    for (b = 0; b < fino.blocks_used; ++b) free_block(fino.direct[b]);
    return false;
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
    if (fino.size > out_cap || fino.size > NCFS2_BLOCK_SIZE * NCFS2_DIRECT_BLKS) {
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
    if (rem != 0U) return false;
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
    if (!dir_remove(parent, leaf)) return false;
    for (b = 0U; b < NCFS2_DIRECT_BLKS; b++) {
        if (fino.direct[b] != 0U) {
            free_block(fino.direct[b]);
        }
    }
    free_inode(ino);
    return true;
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

static uint32_t find_inode(const char *path) {
    uint32_t parent;
    char leaf[NCFS2_NAME_MAX];
    if (!g_mounted || !path) return 0U;
    if (!kstrcmp(path, "/")) return NCFS2_ROOT_INO;
    if (!split_parent(path, &parent, leaf)) return 0U;
    return dir_lookup(parent, leaf, NULL);
}

bool ncfs2_stat(const char *path, ramfs_stat_t *out) {
    ncfs2_inode_t inode;
    if (!out || !read_inode(find_inode(path), &inode)) return false;
    kstrncpy(out->path, path, sizeof(out->path));
    out->size = inode.size;
    out->is_dir = inode.mode == NCFS2_TYPE_DIR;
    out->readonly = false;
    return true;
}

size_t ncfs2_list(const char *path, ramfs_stat_t *out, size_t cap) {
    ncfs2_inode_t dir;
    size_t count = 0, prefix = kstrlen(path);
    if (!out || !read_inode(find_inode(path), &dir) || dir.mode != NCFS2_TYPE_DIR) return 0;
    for (unsigned b = 0; b < NCFS2_DIRECT_BLKS && count < cap; ++b) {
        if (!dir.direct[b]) continue;
        if (!read_blk(dir.direct[b], g_blk_buf2)) return 0;
        for (unsigned i = 0; i < NCFS2_DIRENTS_PER_BLK && count < cap; ++i) {
            const ncfs2_dirent_t *de = (const void *)(g_blk_buf2 + i * sizeof(*de));
            ncfs2_inode_t child;
            if (!de->inode || !de->name_len || de->name_len >= NCFS2_NAME_MAX ||
                de->name[de->name_len] || !kstrcmp(de->name, ".") || !kstrcmp(de->name, "..")) continue;
            if (prefix + 1U + de->name_len >= RAMFS_MAX_PATH || !read_inode(de->inode, &child)) continue;
            ramfs_stat_t *item = &out[count++];
            kmemcpy(item->path, path, prefix);
            item->path[prefix] = '/';
            kmemcpy(item->path + prefix + 1U, de->name, de->name_len + 1U);
            item->size = child.size;
            item->is_dir = child.mode == NCFS2_TYPE_DIR;
            item->readonly = false;
        }
    }
    return count;
}

/* Check both superblocks, allocation counts, inode checksums and file data.
 * Never repair on read. Scratch space stays off the kernel stack. */
bool ncfs2_check(void) {
    static uint8_t inodes[NCFS2_BLOCK_SIZE], blocks[NCFS2_BLOCK_SIZE], seen[NCFS2_BLOCK_SIZE];
    static uint8_t data[NCFS2_DIRECT_BLKS * NCFS2_BLOCK_SIZE];
    static uint8_t referenced[NCFS2_TOTAL_INODES];
    static ncfs2_super_t copy;
    if (!g_mounted || !read_blk(0, &copy) || kmemcmp(&copy, &g_sb, sizeof(copy)) ||
        !read_blk(g_sb.backup_sb_blk, &copy) || kmemcmp(&copy, &g_sb, sizeof(copy)) ||
        !read_blk(g_sb.inode_bitmap_blk, inodes)) return false;
    /* Bucket referenced blocks by bitmap page, keeping scratch independent
     * of the number of bytes on the volume. Index zero terminates a chain. */
    static uint16_t heads[(MAX_BLOCKS + MAP_BITS - 1U) / MAP_BITS];
    static uint16_t next[NCFS2_TOTAL_INODES * NCFS2_DIRECT_BLKS];
    static uint16_t bits[NCFS2_TOTAL_INODES * NCFS2_DIRECT_BLKS];
    kmemset(heads, 0, sizeof(heads));
    kmemset(referenced, 0, sizeof(referenced));
    referenced[NCFS2_ROOT_INO] = 1;
    uint32_t free_ino = 0, free_blk = 0;
    for (uint32_t i = 0; i < g_sb.total_inodes; ++i) {
        ncfs2_inode_t node;
        if (!bitmap_get(inodes, i)) {
            if (i <= NCFS2_ROOT_INO) return false;
            ++free_ino;
            continue;
        }
        if (!i) continue;
        if (!read_inode(i, &node) || (node.mode != NCFS2_TYPE_FILE && node.mode != NCFS2_TYPE_DIR) ||
            (i == NCFS2_ROOT_INO && node.mode != NCFS2_TYPE_DIR) ||
            node.blocks_used != (node.size + 4095U) / 4096U) return false;
        for (unsigned j = 0; j < NCFS2_DIRECT_BLKS; ++j) {
            uint32_t block = node.direct[j];
            if (j >= node.blocks_used) {
                if (block) return false;
                continue;
            }
            if (!block || !read_blk(block, data + j * NCFS2_BLOCK_SIZE)) return false;
            unsigned ref = i * NCFS2_DIRECT_BLKS + j;
            bits[ref] = (uint16_t)(block % MAP_BITS);
            next[ref] = heads[block / MAP_BITS];
            heads[block / MAP_BITS] = (uint16_t)ref;
        }
        if (node.mode == NCFS2_TYPE_FILE && ncfs2_crc32(data, node.size) != node.data_crc32) return false;
        if (node.mode == NCFS2_TYPE_DIR) {
            if (!node.size || node.size % NCFS2_BLOCK_SIZE) return false;
            for (size_t off = 0; off < node.size; off += sizeof(ncfs2_dirent_t)) {
                const ncfs2_dirent_t *entry = (const void *)(data + off);
                if (!entry->inode) continue;
                if (entry->inode >= g_sb.total_inodes || !bitmap_get(inodes, entry->inode) ||
                    !entry->name_len || entry->name_len >= NCFS2_NAME_MAX ||
                    entry->name[entry->name_len] || entry->rec_len != sizeof(*entry)) return false;
                ncfs2_inode_t target;
                if (!read_inode(entry->inode, &target) || target.mode != entry->file_type) return false;
                for (size_t n = 0; n < entry->name_len; ++n)
                    if (!entry->name[n] || entry->name[n] == '/') return false;
                if (!kstrcmp(entry->name, ".")) {
                    if (entry->inode != i) return false;
                } else if (!kstrcmp(entry->name, "..")) {
                    if (target.mode != NCFS2_TYPE_DIR) return false;
                } else {
                    if (referenced[entry->inode]) return false;
                    referenced[entry->inode] = 1;
                }
            }
        }
    }
    for (uint32_t i = 1; i < g_sb.total_inodes; ++i)
        if (bitmap_get(inodes, i) != (referenced[i] != 0)) return false;
    for (uint32_t page = 0; page < maps(g_sb.total_blocks); ++page) {
        if (!read_blk(g_sb.block_bitmap_blk + page, blocks)) return false;
        kmemset(seen, 0, sizeof(seen));
        for (unsigned ref = heads[page]; ref; ref = next[ref]) {
            if (bitmap_get(seen, bits[ref])) return false;
            bitmap_set(seen, bits[ref]);
        }
        for (unsigned bit = 0; bit < MAP_BITS; ++bit) {
            uint32_t blk = page * MAP_BITS + bit;
            if (blk >= g_sb.total_blocks) break;
            bool used = blk < g_sb.data_start_blk || blk == g_sb.backup_sb_blk || bitmap_get(seen, bit);
            if (bitmap_get(blocks, bit) != used) return false;
            if (!used) ++free_blk;
        }
    }
    return free_blk == g_sb.free_blocks && free_ino == g_sb.free_inodes;
}
