#include "system_disk.h"

/* This installer supports exactly one layout. Refuse ambiguous or damaged
 * partition maps instead of inferring a writable volume from a magic byte. */
static ncfs_blk_ops_t device;
static bool active, readonly;
static uint64_t disk_size;
static uint32_t root_length;
static uint8_t disk_guid[16], partition_guid[16];

void system_disk_expect(const uint8_t *id) {
    if (id) kmemcpy(partition_guid, id, 16);
    else kmemset(partition_guid, 0, 16);
}

static uint8_t entries[16384];
static const uint8_t esp_type[16] = {
    0x28,0x73,0x2a,0xc1,0x1f,0xf8,0xd2,0x11,0xba,0x4b,0x00,0xa0,0xc9,0x3e,0xc9,0x3b
};
static const uint8_t root_type[16] = {
    0x32,0x46,0x43,0x4e,0x12,0x34,0x78,0x45,0x90,0xab,0x4e,0x43,0x4f,0x53,0x30,0x32
};

static uint32_t u32(const uint8_t *p) {
    uint32_t n;
    kmemcpy(&n, p, sizeof(n));
    return n;
}

static uint64_t u64(const uint8_t *p) {
    uint64_t n;
    kmemcpy(&n, p, sizeof(n));
    return n;
}

static bool header_ok(uint64_t sector, uint64_t other, uint64_t table) {
    uint8_t buf[512];
    if (!device.read_sector(sector, buf) || kmemcmp(buf, "EFI PART", 8) ||
        u32(buf + 8) != 0x10000U || u32(buf + 12) != 92U ||
        u64(buf + 24) != sector || u64(buf + 32) != other ||
        u64(buf + 40) > 2048U || u64(buf + 40) < 34U ||
        u64(buf + 48) != disk_size - 34U || u64(buf + 72) != table ||
        u32(buf + 80) != 128U || u32(buf + 84) != 128U ||
        u32(buf + 88) != kcrc32(entries, sizeof(entries))) return false;
    if (sector == 1) kmemcpy(disk_guid, buf + 56, 16);
    else if (kmemcmp(disk_guid, buf + 56, 16)) return false;
    uint32_t crc = u32(buf + 16);
    kmemset(buf + 16, 0, 4);
    return crc == kcrc32(buf, 92);
}

static bool layout_ok(void) {
    uint8_t buf[512];
    if (!device.read_sector(0, buf) || buf[450] != 0xee || buf[510] != 85 || buf[511] != 170)
        return false;
    for (unsigned i = 0; i < 32; ++i) {
        if (!device.read_sector(2U + i, entries + i * 512U) ||
            !device.read_sector(disk_size - 33U + i, buf) ||
            kmemcmp(buf, entries + i * 512U, 512U)) return false;
    }
    if (!header_ok(1, disk_size - 1U, 2) ||
        !header_ok(disk_size - 1U, 1, disk_size - 33U)) return false;
    for (unsigned i = 256; i < sizeof(entries); ++i) if (entries[i]) return false;
    const uint8_t none[16] = {0};
    if (!kmemcmp(entries + 144, none, 16) || !kmemcmp(entries + 16, entries + 144, 16) ||
        (kmemcmp(partition_guid, none, 16) && kmemcmp(partition_guid, entries + 144, 16))) return false;
    return !kmemcmp(entries, esp_type, 16) && u64(entries + 32) == 2048U &&
           u64(entries + 40) == ROOT_START - 1U && !kmemcmp(entries + 128, root_type, 16) &&
           u64(entries + 160) == ROOT_START && u64(entries + 168) == disk_size - 34U;
}

static bool root_read(uint32_t lba, void *buf) {
    return lba >= NCFS2_BASE_SECTOR && lba < root_length &&
           device.read_sector(ROOT_START + lba, buf);
}

static bool root_write(uint32_t lba, const void *buf) {
    return !readonly && lba >= NCFS2_BASE_SECTOR && lba < root_length &&
           device.write_sector(ROOT_START + lba, buf);
}

static bool bind_root(ncfs_blk_ops_t disk, uint64_t sectors, bool recovery) {
    ncfs2_blk_ops_t ops = {root_read, root_write};
    active = false;
    readonly = recovery;
    if (sectors < DISK_SECTORS || sectors > (1ULL << 32)) return false;
    disk_size = sectors;
    root_length = (uint32_t)(sectors - ROOT_START - 33U);
    device = disk;
    ncfs2_bind_ops(ops);
    return disk.read_sector && disk.write_sector && layout_ok();
}

bool system_disk_seed(ncfs_blk_ops_t disk, uint64_t sectors) {
    if (!bind_root(disk, sectors, false) || !ncfs2_format(root_length) ||
        !ncfs2_mkdir("/etc") || !ncfs2_mkdir("/home") || !ncfs2_mkdir("/mnt") ||
        !ncfs2_mkdir("/mnt/ncfs") ||
        !ncfs2_write_file("/etc/hostname", "nc-os\n", 6)) return false;
    return ncfs2_check();
}

bool system_disk_mount(ncfs_blk_ops_t disk, uint64_t sectors, bool recovery) {
    if (!bind_root(disk, sectors, recovery)) return false;
    uint32_t blocks = (root_length - NCFS2_BASE_SECTOR) / NCFS2_SECTORS_PER_BLK;
    if (!ncfs2_mount_sized(blocks)) return false;
    ncfs2_stats_t stats;
    ncfs2_get_stats(&stats);
    if (stats.total_blocks != blocks)
        return false;
    active = true;
    if (!ncfs2_check()) readonly = true;
    return true;
}

bool system_disk_check(void) {
    return active && layout_ok() && ncfs2_check();
}

bool system_disk_active(void) { return active; }
bool system_disk_readonly(void) { return readonly; }

bool persistent_path(const char *path) {
    return active && path && (!kstrncmp(path, "/home/", 6) || !kstrncmp(path, "/etc/", 5))
           && kstrcmp(path, "/etc/motd") && kstrcmp(path, "/etc/model.info");
}
