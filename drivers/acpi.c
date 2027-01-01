#include "platform.h"
#include "multiboot2.h"
#include "io.h"

/* ACPI fixed hardware profile. Only SystemIO PM1 and byte-wide reset
 * registers are supported. Never execute AML methods from the boot path. */
static uint16_t pm_a, pm_b, reset_port;
static uint8_t sleep_a, sleep_b, reset_value;
static uint32_t read32(const uint8_t *p) {
    uint32_t v;
    kmemcpy(&v,p,sizeof(v));
    return v;
}
static uint64_t read64(const uint8_t *p) {
    uint64_t v;
    kmemcpy(&v,p,sizeof(v));
    return v;
}
static bool checksum(const uint8_t *p, unsigned n) {
    uint8_t sum = 0;
    while (n--) sum += *p++;
    return !sum;
}
static const uint8_t *table(uint64_t addr, const char *signature) {
    if (!addr || addr > (1ULL << 48) - (1U << 20)) return NULL;
    const uint8_t *p = addr < (1U << 30) - (1U << 20) ?
                       (const void *)(uintptr_t)addr : map_device(addr,1U << 20);
    if (!p || kmemcmp(p,signature,4)) return NULL;
    unsigned len = read32(p + 4);
    return len >= 36 && len <= (1U << 20) && checksum(p,len) ? p : NULL;
}

static bool aml_value(const uint8_t **value, const uint8_t *limit, uint8_t *number) {
    if (*value >= limit) return false;
    uint8_t op = *(*value)++;
    if (op == 0x0a && *value < limit) op = *(*value)++;
    else if (op > 1U) return false;
    if (op > 7) return false;
    *number = op;
    return true;
}

static bool s5_package(const uint8_t *aml) {
    const uint8_t *end = aml + read32(aml + 4);
    for (const uint8_t *p = aml + 37; p + 9 <= end; ++p) {
        if (kmemcmp(p,"_S5_",4) || p[4] != 0x12 ||
            !(p[-1] == 8 || (p[-2] == 8 && p[-1] == 92))) continue;
        const uint8_t *pkg = p + 5;
        unsigned extra = pkg[0] >> 6;
        unsigned len = pkg[0] & (extra ? 15U : 63U);
        for (unsigned i = 0; i < extra; ++i) len |= (unsigned)pkg[1+i] << (4+8*i);
        if (len < 4 + extra || len > (size_t)(end - pkg) || pkg[1+extra] < 2) continue;
        const uint8_t *v = pkg + 2 + extra;
        if (aml_value(&v,pkg+len,&sleep_a) && aml_value(&v,pkg+len,&sleep_b)) return true;
    }
    return false;
}

static void fixed_table(const uint8_t *fadt) {
    unsigned size = read32(fadt + 4);
    if (size < 116) return;
    if (size >= 129 && (read32(fadt + 112) & 1024U) && fadt[116] == 1 &&
        fadt[117] == 8 && !fadt[118] && read64(fadt + 120) <= 65535U) {
        reset_port = (uint16_t)read64(fadt + 120);
        reset_value = fadt[128];
    }
    uint64_t dsdt = size >= 148 ? read64(fadt + 140) : 0;
    const uint8_t *aml = table(dsdt ? dsdt : read32(fadt + 40),"DSDT");
    uint32_t a = read32(fadt + 64), b = read32(fadt + 68);
    if (!aml || !a || a > 65534U || b > 65534U || fadt[89] != 2 || !s5_package(aml)) return;
    /* Firmware must already have transferred ACPI control to the OS. */
    if (!(inw((uint16_t)a) & 1U)) return;
    pm_a = (uint16_t)a;
    pm_b = (uint16_t)b;
    kputs("[ACPI] FADT + S5 ready\n");
}

void platform_acpi(uint32_t magic, uint64_t address) {
    if (magic != MULTIBOOT2_BOOTLOADER_MAGIC || !address || address >= (1ULL<<30)) return;
    const uint8_t *base = (const void *)(uintptr_t)address;
    uint32_t size = read32(base);
    const uint8_t *rsdp = NULL;
    bool extended = false;
    for (unsigned off = 8; size <= 1048576 && off + 8 <= size;) {
        const uint8_t *tag = base + off;
        uint32_t type = read32(tag), len = read32(tag+4);
        if (!type || len < 8 || len > size-off) break;
        const uint8_t *p = tag+8;
        if ((type == 14 || type == 15) && len >= 28 && !kmemcmp(p,"RSD PTR ",8) && checksum(p,20)) {
            rsdp = p;
            extended = type == 15 && len >= 44 && read32(p+20) == 36 && checksum(p,36) && read64(p+24);
            if (extended) break;
        }
        off += (len+7U) & ~7U;
    }
    if (!rsdp) return;
    const uint8_t *root = extended ? table(read64(rsdp+24),"XSDT") : table(read32(rsdp+16),"RSDT");
    if (!root) return;
    unsigned step = extended ? 8 : 4;
    for (unsigned off = 36; off + step <= read32(root + 4); off += step) {
        uint64_t addr = extended ? read64(root+off) : read32(root+off);
        const uint8_t *facp = table(addr,"FACP");
        if (facp) { fixed_table(facp); return; }
    }
}

static void poweroff(uint16_t port, unsigned type) {
    uint16_t value = (uint16_t)((inw(port) & ~0x3c00U) | (type << 10) | 0x2000U);
    __asm__ volatile ("outw %0,%1" :: "a"(value), "Nd"(port));
}

void platform_shutdown(void) {
    if (pm_a) {
        kputs("[ACPI] S5 request\n");
        if (pm_b) poweroff(pm_b,sleep_b);
        poweroff(pm_a,sleep_a);
    }
}
void platform_reset(void) {
    if (reset_port) {
        kputs("[ACPI] reset\n");
        outb(reset_port,reset_value);
    }
}
