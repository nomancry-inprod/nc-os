#ifndef NC_PLATFORM_H
#define NC_PLATFORM_H
#include "ncos.h"
void *map_device(uint64_t phys, size_t size);
void *pci_controller(uint32_t class_code, unsigned index, size_t bytes);
#define NVME_LIMIT 8U
bool nvme_init(void);
unsigned nvme_count(void);
bool nvme_select(unsigned index);
bool block_select_nvme(unsigned index);
uint64_t nvme_capacity(unsigned index);
bool nvme_present(void);
uint64_t nvme_sectors(void);
const char *nvme_model(unsigned index);
const char *nvme_serial(unsigned index);
bool nvme_read(uint64_t sector, uint8_t data[512]);
bool nvme_write(uint64_t sector, const uint8_t data[512]);
bool nvme_erase(unsigned target);
bool nvme_flush(void);
bool usb_keyboard_init(void);
char usb_key(void);
void platform_acpi(uint32_t magic, uint64_t address);
void platform_shutdown(void);
void platform_reset(void);
bool block_init(void);
bool block_ready(void);
uint64_t block_capacity_sectors(void);
bool block_read_sector(uint64_t sector, uint8_t data[512]);
bool block_write_sector(uint64_t sector, const uint8_t data[512]);
#endif
