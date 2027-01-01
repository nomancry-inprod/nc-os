#include "platform.h"
#include "io.h"
#include "system_disk.h"
#include "multiboot2.h"

static ncfs_blk_ops_t backend;
static uint64_t capacity;
bool block_init(void) {
    if (nvme_init()) {
        backend.read_sector = nvme_read;
        backend.write_sector = nvme_write;
        capacity = nvme_sectors();
    } else if (!nvme_present() && virtio_blk_init()) {
        backend.read_sector = virtio_blk_read_sector;
        backend.write_sector = virtio_blk_write_sector;
        capacity = virtio_blk_capacity_sectors();
    }
    return capacity != 0;
}

bool block_select_nvme(unsigned index) {
    if (system_disk_active() || !nvme_select(index)) return false;
    capacity = nvme_sectors();
    return true;
}

bool block_ready(void) { return capacity != 0; }
uint64_t block_capacity_sectors(void) { return capacity; }
static bool raw_read(uint64_t sector, uint8_t data[512]) {
    return sector < capacity && backend.read_sector(sector, data);
}
static bool raw_write(uint64_t sector, const uint8_t data[512]) {
    return sector < capacity && backend.write_sector(sector, data);
}

/* Keep legacy AI slots and shell sector access in the volume's reserved prefix.
 * Only the boot-time GPT reader and the installer see the physical disk. */
static bool legacy_disk;
bool block_read_sector(uint64_t sector, uint8_t out_buf[512]) {
    if (legacy_disk) return raw_read(sector, out_buf);
    return system_disk_active() && sector < NCFS2_BASE_SECTOR &&
           raw_read(ROOT_START + sector, out_buf);
}

bool block_write_sector(uint64_t sector, const uint8_t in_buf[512]) {
    if (legacy_disk) return raw_write(sector, in_buf);
    return system_disk_active() && !system_disk_readonly() && sector < NCFS2_BASE_SECTOR &&
           raw_write(ROOT_START + sector, in_buf);
}

bool disk_boot(uint32_t magic, uint64_t info) {
    const char *mode = "";
    const uint8_t *payload = NULL;
    size_t length = 0;
    ncfs_blk_ops_t disk = {raw_read, raw_write};
    if (magic == MULTIBOOT2_BOOTLOADER_MAGIC && info && info < (1ULL << 30)) {
        const uint8_t *base = (const void *)(uintptr_t)info;
        uint32_t size = *(const uint32_t *)(const void *)base;
        for (uint32_t off = 8; size <= 1048576U && off + 8U <= size;) {
            const uint32_t *tag = (const void *)(base + off);
            if (!tag[0] || tag[1] < 8U || tag[1] > size - off) break;
            if (tag[0] == 1 && tag[1] > 8 && !base[off + tag[1] - 1U])
                mode = (const char *)(tag + 2);
            if (tag[0] == 3 && tag[1] >= 16 && tag[3] > tag[2] && tag[3] < (1U << 30)) {
                payload = (const void *)(uintptr_t)tag[2];
                length = tag[3] - tag[2];
            }
            off += (tag[1] + 7U) & ~7U;
        }
    }
    if (!kstrcmp(mode, "usb-installer") || !kstrcmp(mode, "installer")) {
        if (!kstrcmp(mode, "usb-installer") && !nvme_sectors()) {
            kputs("[install] USB edition requires NVMe\n");
            arch_shutdown_qemu(1U);
        }
        bool ok = installer_run(payload, length, disk);
        kputs(ok ? "[install] verified; detach ISO or USB and boot disk\n" : "[install] stopped\n");
        if (nvme_sectors()) {
            if (ok) kputs("Remove the USB drive. ");
            kputs("Press Enter to power off.\n");
            for (;;) {
                char key = usb_key();
                if (!key && serial_has_char()) key = serial_getc_nonblock();
                if (!key && (inb(0x64) & 0x21U) == 1U) {
                    kbd_on_irq();
                    if (kbd_has_char()) key = kbd_getc_nonblock();
                }
                if (key == '\r' || key == '\n') break;
            }
        }
        arch_shutdown_qemu(ok ? 0U : 1U);
        for (;;) __asm__ volatile ("hlt");
    }
    /* GRUB passes the GPT root partition ID in raw on-disk byte order. */
    char action[16];
    const char *arg = mode;
    size_t n = 0;
    while (*arg && *arg != ' ' && n + 1 < sizeof(action)) action[n++] = *arg++;
    action[n] = 0;
    if (*arg != ' ' && nvme_sectors()) {
        kputs("[root] missing partition ID; refusing unbound NVMe mount\n");
        return true;
    }
    if (*arg == ' ') {
        const char digits[] = "0123456789abcdef";
        uint8_t id[16] = {0};
        if (kstrlen(++arg) != 32) return true;
        for (unsigned i = 0; i < 32; ++i) {
            unsigned v = 0;
            while (v < 16 && digits[v] != arg[i]) ++v;
            if (v == 16) return true;
            id[i/2] = (uint8_t)((id[i/2] << 4) | v);
        }
        system_disk_expect(id);
        /* PCI enumeration can change when the installer is removed. Bind
         * the root by its GRUB-provided GPT partition ID, never by ordinal. */
        if (nvme_count() > 1U) {
            unsigned match = NVME_LIMIT;
            uint8_t sector[512];
            for (unsigned i = 0; i < nvme_count(); ++i) {
                if (!block_select_nvme(i) || !raw_read(2, sector)) return true;
                if (kmemcmp(sector + 144, id, 16)) continue;
                if (match != NVME_LIMIT) {
                    kputs("[root] duplicate root GUID; writes disabled\n");
                    return true;
                }
                match = i;
            }
            if (!block_select_nvme(match)) return true;
        }
    }
    mode = action;
    bool recovery = !kstrcmp(mode, "recovery");
    if (!kstrcmp(mode, "previous")) kputs("[boot] previous kernel\n");
    if (system_disk_mount(disk, block_capacity_sectors(), recovery)) {
        kputs(system_disk_readonly() ? "[root] NCFS2 read-only\n" : "[root] NCFS2 mounted rw\n");
        return true;
    }
    /* Legacy test disks have no partition table. Never expose GPT to raw writes. */
    uint8_t mbr[512];
    legacy_disk = !nvme_sectors() && !*mode && block_capacity_sectors() <= 2048U && raw_read(0, mbr) &&
                  !(mbr[510] == 85 && mbr[511] == 170);
    if (!legacy_disk) kputs("[root] unsupported or damaged disk; writes disabled\n");
    return !legacy_disk;
}
