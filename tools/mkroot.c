/* Seed the exact same filesystem implementation used by the kernel. */
#include <stdio.h>
#include <string.h>
#include "system_disk.h"

static FILE *disk;
static uint64_t capacity;
static bool read_sector(uint64_t sector, uint8_t out[512]) {
    return sector < capacity && !fseek(disk, (long)sector * 512, SEEK_SET) &&
           fread(out, 1, 512, disk) == 512;
}
static bool write_sector(uint64_t sector, const uint8_t in[512]) {
    return sector >= ROOT_START && sector < ROOT_START + ROOT_LENGTH &&
           !fseek(disk, (long)sector * 512, SEEK_SET) && fwrite(in, 1, 512, disk) == 512;
}
int main(int argc, char **argv) {
    ncfs_blk_ops_t ops = {read_sector, write_sector};
    bool check = argc == 3 && !strcmp(argv[2], "--check");
    if ((argc != 2 && !check) || !(disk = fopen(argv[1], check ? "rb" : "rb+"))) return 1;
    if (fseek(disk, 0, SEEK_END)) return 1;
    long bytes = ftell(disk);
    if (bytes <= 0 || bytes % 512L) return 1;
    capacity = (uint64_t)bytes / 512U;
    if (!check && capacity != DISK_SECTORS) return 1;
    bool ok = (check || system_disk_seed(ops, capacity)) && system_disk_mount(ops, capacity, check)
              && system_disk_check();
    return fclose(disk) || !ok;
}
