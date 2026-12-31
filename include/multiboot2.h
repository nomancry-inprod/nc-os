#ifndef NCOS_MULTIBOOT2_H
#define NCOS_MULTIBOOT2_H

#include "ncos.h"

#define MULTIBOOT2_BOOTLOADER_MAGIC 0x36D76289U
#define MULTIBOOT2_TAG_END          0U
#define MULTIBOOT2_TAG_FRAMEBUFFER  8U
#define MULTIBOOT2_FB_TYPE_RGB      1U

bool multiboot2_init_fb(uint32_t mb_magic, uint64_t mb_info_addr,
                        uint32_t *out_w, uint32_t *out_h, uint32_t *out_bpp);

#endif /* NCOS_MULTIBOOT2_H */
