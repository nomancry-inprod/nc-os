#ifndef NCOS_NCFS2_H
#define NCOS_NCFS2_H

#include "ncos.h"

#define NCFS2_MAGIC       0x4E434632U /* "NCF2" */
#define NCFS2_VERSION     2U
#define NCFS2_BLOCK_SIZE  4096U
#define NCFS2_SECTORS_PER_BLK (NCFS2_BLOCK_SIZE / 512U)
#define NCFS2_BASE_SECTOR 2048U       /* 1 MiB aligned */
#define NCFS2_ROOT_INO    1U
#define NCFS2_TOTAL_INODES 1024U
#define NCFS2_INODE_SIZE  128U
#define NCFS2_INODE_TABLE_BLKS ((NCFS2_TOTAL_INODES * NCFS2_INODE_SIZE) / NCFS2_BLOCK_SIZE)
#define NCFS2_DATA_START_BLK   (3U + NCFS2_INODE_TABLE_BLKS) /* 35 */

#define NCFS2_TYPE_FREE   0U
#define NCFS2_TYPE_FILE   1U
#define NCFS2_TYPE_DIR    2U
#define NCFS2_DIRECT_BLKS 12U
#define NCFS2_NAME_MAX    56U

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint32_t version;
    uint32_t block_size;
    uint32_t total_blocks;
    uint32_t total_inodes;
    uint32_t free_blocks;
    uint32_t free_inodes;
    uint32_t block_bitmap_blk;
    uint32_t inode_bitmap_blk;
    uint32_t inode_table_blk;
    uint32_t inode_table_blks;
    uint32_t data_start_blk;
    uint32_t backup_sb_blk;
    uint32_t root_ino;
    uint32_t flags;
    uint32_t sb_crc32;
    uint8_t  reserved[4032];
} ncfs2_super_t;

typedef struct __attribute__((packed)) {
    uint16_t mode;
    uint16_t link_count;
    uint32_t size;
    uint32_t blocks_used;
    uint32_t ctime_sec;
    uint32_t mtime_sec;
    uint32_t data_crc32;
    uint32_t direct[NCFS2_DIRECT_BLKS];
    uint32_t indirect1;
    uint32_t indirect2;
    uint32_t flags;
    uint32_t inode_crc32;
    uint8_t  pad[40];
} ncfs2_inode_t;

typedef struct __attribute__((packed)) {
    uint32_t inode;
    uint16_t rec_len;
    uint8_t  file_type;
    uint8_t  name_len;
    char     name[NCFS2_NAME_MAX];
} ncfs2_dirent_t;

typedef struct {
    bool (*read_sector)(uint32_t lba, void *buf);
    bool (*write_sector)(uint32_t lba, const void *buf);
} ncfs2_blk_ops_t;

typedef struct {
    bool     mounted;
    uint32_t total_blocks;
    uint32_t free_blocks;
    uint32_t total_inodes;
    uint32_t free_inodes;
} ncfs2_stats_t;

void ncfs2_bind_ops(ncfs2_blk_ops_t ops);
bool ncfs2_format(uint32_t total_sectors);
bool ncfs2_mount(void);
bool ncfs2_is_mounted(void);
bool ncfs2_mkdir(const char *path);
bool ncfs2_write_file(const char *path, const void *data, uint32_t len);
bool ncfs2_read_file(const char *path, void *out, uint32_t out_cap, uint32_t *out_len);
bool ncfs2_unlink(const char *path);
void ncfs2_get_stats(ncfs2_stats_t *out);

bool ncfs2_stat(const char *path, ramfs_stat_t *out);
size_t ncfs2_list(const char *dir, ramfs_stat_t *out, size_t cap);
bool ncfs2_check(void);
bool ncfs2_mount_sized(uint32_t blocks);
#endif /* NCOS_NCFS2_H */
