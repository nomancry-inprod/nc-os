#include "platform.h"
#include "io.h"

/* Reserve a supervisor-only aperture outside the Ring-3 1 GiB region. */
extern uint64_t pdpt_table[512];
static uint64_t device_pd[512] __attribute__((aligned(4096)));
static unsigned next_page;
void *map_device(uint64_t phys, size_t size) {
    uint64_t offset = phys & 0x1fffffU;
    if (!phys || !size || size > (1U << 28) || phys >= (1ULL << 48)) return NULL;
    size_t pages = (offset + size + 0x1fffffU) >> 21;
    if (pages > 512U - next_page) return NULL;
    pdpt_table[4] = (uintptr_t)device_pd | 3U;
    uintptr_t base = (1ULL << 32) + ((uint64_t)next_page << 21);
    for (unsigned i = 0; i < pages; ++i) {
        device_pd[next_page++] = ((phys - offset) + ((uint64_t)i << 21)) | 0x800000000000009bULL;
        __asm__ volatile ("invlpg (%0)" :: "r"(base + ((uintptr_t)i << 21)) : "memory");
    }
    return (void *)(base + offset);
}

/* Firmware-assigned BARs on PCI segment zero, including downstream buses. */
void *pci_controller(uint32_t class_code, unsigned index, size_t bytes) {
    unsigned last = 0;
    for (unsigned b = 0; b <= last; ++b) {
        for (unsigned s = 0; s < 32; ++s) {
            for (unsigned f = 0; f < 8; ++f) {
                if ((pci_cfg_read32(b,s,f,0) & 65535U) == 65535U) {
                    if (!f) break;
                    continue;
                }
                uint32_t type = pci_cfg_read32(b,s,f,8) >> 8;
                if ((type >> 8) == 0x0604U) {
                    unsigned bus = (pci_cfg_read32(b,s,f,24) >> 16) & 255U;
                    if (bus > last) last = bus;
                }
                if (type != class_code) continue;
                if (index) { --index; continue; }
                uint32_t low = pci_cfg_read32(b,s,f,16);
                if (low & 1U) return NULL;
                uint64_t addr = low & ~15U;
                if ((low & 6U) == 4U) addr |= (uint64_t)pci_cfg_read32(b,s,f,20) << 32;
                if (!addr) return NULL;
                void *base = map_device(addr, bytes);
                if (base) pci_cfg_write32(b,s,f,4,(pci_cfg_read32(b,s,f,4) & 65535U) | 6U);
                return base;
            }
        }
    }
    return NULL;
}
