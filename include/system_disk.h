#ifndef SYSTEM_DISK_H
#define SYSTEM_DISK_H
#include "ncfs2.h"

#define DISK_SECTORS 262144U
#define ROOT_START 133120U
#define ROOT_LENGTH (DISK_SECTORS - 33U - ROOT_START)
void system_disk_expect(const uint8_t *id);
bool system_disk_active(void);
bool system_disk_readonly(void);
bool system_disk_mount(ncfs_blk_ops_t disk, uint64_t sectors, bool recovery);
bool system_disk_seed(ncfs_blk_ops_t disk, uint64_t sectors);
bool system_disk_check(void);
bool persistent_path(const char *path);
#ifndef NCOS_HOST_TEST
bool installer_run(const uint8_t *image, size_t length, ncfs_blk_ops_t ops);
bool disk_boot(uint32_t magic, uint64_t info);
#endif
#endif
