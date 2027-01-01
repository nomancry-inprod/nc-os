#include "platform.h"
#include "io.h"
#include "system_disk.h"

static bool read_line(char *input, size_t capacity) {
    size_t used = 0;
    bool overflow = false;
    for (;;) {
        char c = serial_has_char() ? serial_getc_nonblock() : usb_key();
        if (!c && (inb(0x64) & 0x21U) == 1U) {
            kbd_on_irq(); /* installer runs before STI */
            if (kbd_has_char()) c = kbd_getc_nonblock();
        }
        if (!c) continue;
        if (c == 27) return false;
        if (c == '\b' || c == 127) {
            if (used) { --used; kputc('\b'); }
            continue;
        }
        if (c == '\r' || c == '\n') {
            kputs("\n");
            input[used] = 0;
            return !overflow && used;
        }
        if (c < 32 || c > 126 || used + 1U >= capacity) {
            overflow = true;
            continue;
        }
        input[used++] = c;
        kputc(c);
    }
}

static bool confirm(const char *expected) {
    char line[64];
    return read_line(line, sizeof(line)) && !kstrcmp(line, expected);
}

static bool eligible(unsigned i) {
    uint64_t size = nvme_capacity(i);
    if (size < DISK_SECTORS || size > (1ULL << 32)) return false;
    for (unsigned j = 0; j < nvme_count(); ++j) {
        if (j != i && !kstrcmp(nvme_serial(i), nvme_serial(j))) return false;
    }
    return true;
}

static void describe(unsigned i) {
    kputs("  nvme"); kprint_u64(i);
    kputs("  "); kprint_u64(nvme_capacity(i) / 2048U); kputs(" MiB");
    kputs("  sectors="); kprint_u64(nvme_capacity(i)); kputs("\n");
    kputs("    Model: "); kputs(nvme_model(i)); kputs("\n");
    kputs("    Serial: "); kputs(nvme_serial(i)); kputs("\n");
}

static bool choose_and_erase(void) {
    char name[] = "nvme0";
    char instruction[] = "ERASE nvme0";
    unsigned selected = NVME_LIMIT;
    kputs("\nNC-OS USB installer | NVMe targets only. USB source excluded.\n");
    for (unsigned i = 0; i < nvme_count(); ++i) {
        describe(i);
        if (!eligible(i)) kputs("    Unavailable: duplicate serial or size outside 128 MiB - 2 TiB\n");
    }
    kputs("This deletes ALL partitions and ALL data on ONE disk. No dual boot.\n");
    kputs("Enter the disk name or cancel: ");
    /* Read the full name once, with no default or numeric prefix matching. */
    char entered[64];
    if (!read_line(entered, sizeof(entered))) return false;
    for (unsigned i = 0; i < nvme_count(); ++i) {
        name[4] = (char)('0' + i);
        if (!kstrcmp(name, entered)) { selected = i; break; }
    }
    if (selected == NVME_LIMIT || !eligible(selected)) return false;
    kputs("\nSelected drive:\n");
    describe(selected);
    kputs("Retype the exact Model: ");
    if (!confirm(nvme_model(selected))) return false;
    kputs("Retype the exact Serial: ");
    if (!confirm(nvme_serial(selected))) return false;
    instruction[10] = (char)('0' + selected);
    kputs("WARNING: all data will be lost. Type "); kputs(instruction);
    kputs(" or cancel: ");
    if (!confirm(instruction)) return false;
    if (!block_select_nvme(selected) || !nvme_erase(selected)) {
        kputs("[install] erase failed; do not boot the target\n");
        return false;
    }
    return true;
}

static uint32_t word(const uint8_t *p) {
    uint32_t n;
    kmemcpy(&n, p, 4);
    return n;
}

static bool verify_sector(ncfs_blk_ops_t ops, const uint8_t *record) {
    uint8_t copy[512];
    uint32_t sector = word(record);
    return ops.write_sector(sector, record + 4) && ops.read_sector(sector, copy) &&
           !kmemcmp(copy, record + 4, sizeof(copy));
}

bool installer_run(const uint8_t *image, size_t length, ncfs_blk_ops_t ops) {
    uint8_t sector[512];
    bool nvme = nvme_count() > 0;
    if (!image || length < 16 || kmemcmp(image, "NCIM", 4) ||
        word(image + 4) != DISK_SECTORS || word(image + 8) > DISK_SECTORS ||
        length != 16U + word(image + 8) * 516U ||
        word(image + 12) != kcrc32(image + 16, length - 16U)) {
        kputs("[install] invalid installation payload\n");
        return false;
    }
    const uint8_t *records = image + 16;
    uint32_t count = word(image + 8);
    if (!count || word(records) != 0) return false;
    for (unsigned i = 1; i < count; ++i) {
        uint32_t number = word(records + 516U * i);
        if (number >= DISK_SECTORS || number <= word(records + 516U * (i - 1U))) return false;
    }
    if (nvme) {
        if (!choose_and_erase()) return false;
    } else {
        if (block_capacity_sectors() != DISK_SECTORS) return false;
        kputs("[install] vda VirtIO-Blk sectors="); kprint_u64(block_capacity_sectors());
        kputs(" (512 bytes/sector)\n");
        kputs("Target (vda or cancel): ");
        if (!confirm("vda")) return false;
        kputs("Create GPT, EFI and NCFS2. Type INSTALL vda to erase and install: ");
        if (!confirm("INSTALL vda")) return false;
        kputs("[install] checking blank media\n");
    }
    uint64_t capacity = block_capacity_sectors();
    for (uint32_t s = 0; !nvme && s < DISK_SECTORS; ++s) {
        if (!ops.read_sector(s, sector)) return false;
        for (unsigned b = 0; b < 512; ++b) {
            if (sector[b]) {
                kputs("[install] refusing nonempty target\n");
                return false;
            }
        }
    }
    kputs("[install] writing and verifying\n");
    /* Relocate the secondary GPT and extend the NCFS2 partition. The
     * payload supplies the FAT32 ESP, boot files, GUIDs and GPT template. */
    static uint8_t table[16384], header[512], mbr[512], verify[512];
    kmemset(table, 0, sizeof(table));
    kmemset(header, 0, sizeof(header));
    kmemcpy(mbr, records + 4, 512);
    for (unsigned i = 1; i < count; ++i) {
        const uint8_t *record = records + 516U * i;
        uint32_t lba = word(record);
        if (lba == 1) kmemcpy(header, record + 4, 512);
        if (lba >= 2 && lba < 34) kmemcpy(table + (lba - 2U) * 512U, record + 4, 512);
        if (lba >= 2048 && lba < ROOT_START && !verify_sector(ops, record)) {
            kputs("[install] ESP verification failed at "); kprint_u64(lba); kputs("\n");
            return false;
        }
    }
    uint64_t last = capacity - 1U, end = last - 33U;
    uint32_t protective = (uint32_t)last;
    kmemcpy(mbr + 458, &protective, 4);
    kmemcpy(table + 168, &end, 8);
    uint32_t table_crc = kcrc32(table, sizeof(table));
    kmemcpy(header + 48, &end, 8);
    kmemcpy(header + 88, &table_crc, 4);
    for (unsigned copy = 0; copy < 2; ++copy) {
        uint64_t self = copy ? 1 : last, other = copy ? last : 1, start = copy ? 2 : last - 32U;
        kmemcpy(header + 24, &self, 8);
        kmemcpy(header + 32, &other, 8);
        kmemcpy(header + 72, &start, 8);
        kmemset(header + 16, 0, 4);
        uint32_t crc = kcrc32(header, 92);
        kmemcpy(header + 16, &crc, 4);
        for (unsigned i = 0; i < 32; ++i)
            if (!ops.write_sector(start + i, table + i * 512U)) return false;
        if (!ops.write_sector(self, header)) return false;
    }
    if (!ops.write_sector(0, mbr) || !nvme_flush() || !ops.read_sector(0, verify) ||
        kmemcmp(mbr, verify, 512) || !system_disk_seed(ops, capacity) || !nvme_flush() ||
        !system_disk_mount(ops, capacity, true)) {
        kputs("[install] GPT or mount verification failed\n");
        return false;
    }
    if (!system_disk_check()) {
        kputs("[install] filesystem verification failed\n");
        return false;
    }
    return true;
}
