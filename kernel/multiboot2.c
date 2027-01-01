#include "multiboot2.h"
#include "platform.h"
#include "fb.h"

typedef struct __attribute__((packed)) {
    uint32_t type;
    uint32_t size;
} mb2_tag_t;

typedef struct __attribute__((packed)) {
    uint32_t type;
    uint32_t size;
    uint64_t fb_addr;
    uint32_t fb_pitch;
    uint32_t fb_width;
    uint32_t fb_height;
    uint8_t  fb_bpp;
    uint8_t  fb_type;
    uint16_t reserved;
} mb2_tag_fb_t;

bool multiboot2_init_fb(uint32_t mb_magic, uint64_t mb_info_addr,
                        uint32_t *out_w, uint32_t *out_h, uint32_t *out_bpp) {
    const uint8_t *base;
    uint32_t total_size;
    uint32_t offset = 8U;

    if (out_w)   *out_w = 0U;
    if (out_h)   *out_h = 0U;
    if (out_bpp) *out_bpp = 0U;

    if (mb_magic != MULTIBOOT2_BOOTLOADER_MAGIC || mb_info_addr == 0U) {
        return false;
    }

    base = (const uint8_t *)(uintptr_t)mb_info_addr;
    total_size = *(const uint32_t *)(const void *)base;
    if (total_size < 16U || total_size > 1024U * 1024U) {
        return false;
    }

    while (offset + sizeof(mb2_tag_t) <= total_size) {
        const mb2_tag_t *tag = (const mb2_tag_t *)(const void *)(base + offset);
        if (tag->type == MULTIBOOT2_TAG_END || tag->size < sizeof(mb2_tag_t)) {
            break;
        }
        if (tag->type == MULTIBOOT2_TAG_FRAMEBUFFER && tag->size >= sizeof(mb2_tag_fb_t)) {
            const mb2_tag_fb_t *fbt = (const mb2_tag_fb_t *)(const void *)tag;
            if (fbt->fb_type == MULTIBOOT2_FB_TYPE_RGB &&
                fbt->fb_bpp == 32U &&
                fbt->fb_addr != 0U &&
                fbt->fb_height && fbt->fb_pitch >= fbt->fb_width * 4ULL) {
                void *pixels = map_device(fbt->fb_addr, (size_t)fbt->fb_pitch * fbt->fb_height);
                if (pixels && fb_init((uintptr_t)pixels, fbt->fb_width, fbt->fb_height, fbt->fb_pitch, fbt->fb_bpp)) {
                    if (out_w)   *out_w = fbt->fb_width;
                    if (out_h)   *out_h = fbt->fb_height;
                    if (out_bpp) *out_bpp = (uint32_t)fbt->fb_bpp;
                    return true;
                }
            }
        }
        offset += (tag->size + 7U) & ~7U;
    }
    kputs("[video] no compatible framebuffer\n");
    return false;
}
