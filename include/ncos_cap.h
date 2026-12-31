#ifndef NCOS_CAP_H
#define NCOS_CAP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * NC-OS Capability-Enforced ELF64 Interface
 *
 * Binaries may append an optional 12-byte little-endian trailer:
 *   offset 0..3 : magic    = "NCPA"
 *   offset 4..7 : version  = 1 (uint32_t LE)
 *   offset 8..11: cap_mask (uint32_t LE)
 *
 * Binaries without a valid trailer default to NCOS_CAP_ALL.
 */

#define NCOS_CAP_FS_READ   (1U << 0)
#define NCOS_CAP_FS_WRITE  (1U << 1)
#define NCOS_CAP_NET       (1U << 2)
#define NCOS_CAP_AI        (1U << 3)
#define NCOS_CAP_SPAWN     (1U << 4)
#define NCOS_CAP_SHM       (1U << 5)
#define NCOS_CAP_ALL       (0xFFFFFFFFU)

#define NCOS_CAP_TRAILER_MAGIC_0 'N'
#define NCOS_CAP_TRAILER_MAGIC_1 'C'
#define NCOS_CAP_TRAILER_MAGIC_2 'P'
#define NCOS_CAP_TRAILER_MAGIC_3 'A'
#define NCOS_CAP_TRAILER_VERSION 1U
#define NCOS_CAP_TRAILER_SIZE    12U

/* Parse optional 12-byte NCPA capability trailer from an ELF64 buffer. */
uint32_t    cap_parse_elf_trailer(const uint8_t *img, size_t img_len);

/* Manage the current task's active capability mask. */
void        cap_set_current(uint32_t mask);
uint32_t    cap_get_current(void);
bool        cap_check(uint32_t required);
void        cap_reset_all(void);

/* Human-readable name for a capability bit (or NCOS_CAP_ALL). */
const char *cap_name(uint32_t cap_bit);

#endif /* NCOS_CAP_H */
