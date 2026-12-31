#include "ncos_cap.h"

/*
 * NC-OS Capability-Enforced ELF64 Module
 *
 * Parses optional 12-byte "NCPA" trailers at the end of ELF64 images and
 * tracks the active task capability bitmask.
 */

static uint32_t g_current_cap = NCOS_CAP_ALL;

static uint32_t cap_read_le32(const uint8_t *p) {
    return ((uint32_t)p[0]) |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

uint32_t cap_parse_elf_trailer(const uint8_t *img, size_t img_len) {
    const uint8_t *trailer;
    uint32_t version;

    if (img == NULL || img_len < NCOS_CAP_TRAILER_SIZE) {
        return NCOS_CAP_ALL;
    }

    trailer = img + (img_len - NCOS_CAP_TRAILER_SIZE);
    if (trailer[0] != (uint8_t)NCOS_CAP_TRAILER_MAGIC_0 ||
        trailer[1] != (uint8_t)NCOS_CAP_TRAILER_MAGIC_1 ||
        trailer[2] != (uint8_t)NCOS_CAP_TRAILER_MAGIC_2 ||
        trailer[3] != (uint8_t)NCOS_CAP_TRAILER_MAGIC_3) {
        return NCOS_CAP_ALL;
    }

    version = cap_read_le32(trailer + 4U);
    if (version != NCOS_CAP_TRAILER_VERSION) {
        return NCOS_CAP_ALL;
    }

    return cap_read_le32(trailer + 8U);
}

void cap_set_current(uint32_t mask) {
    g_current_cap = mask;
}

uint32_t cap_get_current(void) {
    return g_current_cap;
}

bool cap_check(uint32_t required) {
    return (g_current_cap & required) == required;
}

void cap_reset_all(void) {
    g_current_cap = NCOS_CAP_ALL;
}

const char *cap_name(uint32_t cap_bit) {
    switch (cap_bit) {
        case NCOS_CAP_FS_READ:
            return "FS_READ";
        case NCOS_CAP_FS_WRITE:
            return "FS_WRITE";
        case NCOS_CAP_NET:
            return "NET";
        case NCOS_CAP_AI:
            return "AI";
        case NCOS_CAP_SPAWN:
            return "SPAWN";
        case NCOS_CAP_SHM:
            return "SHM";
        case NCOS_CAP_ALL:
            return "ALL";
        default:
            return "UNKNOWN";
    }
}
