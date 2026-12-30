#include "ncos.h"
#include "io.h"

#define PCI_CONFIG_ADDR 0xCF8U
#define PCI_CONFIG_DATA 0xCFCU

static uint32_t pci_addr(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset) {
    return 0x80000000U
         | ((uint32_t)bus << 16)
         | ((uint32_t)(slot & 0x1FU) << 11)
         | ((uint32_t)(func & 0x07U) << 8)
         | ((uint32_t)offset & 0xFCU);
}

uint32_t pci_cfg_read32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset) {
    outl(PCI_CONFIG_ADDR, pci_addr(bus, slot, func, offset));
    return inl(PCI_CONFIG_DATA);
}

void pci_cfg_write32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint32_t val) {
    outl(PCI_CONFIG_ADDR, pci_addr(bus, slot, func, offset));
    outl(PCI_CONFIG_DATA, val);
}

bool pci_find_device(uint16_t vendor_id, uint16_t device_id, pci_device_t *out) {
    uint8_t slot;
    uint8_t func;
    for (slot = 0; slot < 32U; slot++) {
        for (func = 0; func < 8U; func++) {
            uint32_t id = pci_cfg_read32(0U, slot, func, 0x00U);
            uint16_t vid = (uint16_t)(id & 0xFFFFU);
            uint16_t did = (uint16_t)((id >> 16) & 0xFFFFU);
            if (vid == 0xFFFFU) {
                if (func == 0U) {
                    break;
                }
                continue;
            }
            if (vid == vendor_id && did == device_id) {
                if (out) {
                    out->bus       = 0U;
                    out->slot      = slot;
                    out->func      = func;
                    out->vendor_id = vid;
                    out->device_id = did;
                    out->bar0      = pci_cfg_read32(0U, slot, func, 0x10U);
                }
                return true;
            }
        }
    }
    return false;
}
