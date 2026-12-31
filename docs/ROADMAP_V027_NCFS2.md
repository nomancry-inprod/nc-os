# NC-OS v0.27 Roadmap: NCFS v2 & Multiboot2 Linear Framebuffer

This document specifies the Track 4 (OSDev) engineering plan for NC-OS v0.27:
1. **NCFS v2** — a block-allocated, inode-based persistent filesystem supporting `>= 16 MiB` disks and nested directories.
2. **Multiboot2 Linear Framebuffer (LFB)** — transitioning bootstrap from Multiboot1 VGA text mode (`0xB8000`) to Multiboot2 graphics mode backed by `include/fb.h` and `drivers/fb.c`.

---

## Part 1: NCFS v2 Specification

### 1.1 Motivation & Constraints vs NCFS v1

| Property | NCFS v1 (`fs/ncfs.c`) | NCFS v2 (target) |
| --- | --- | --- |
| Magic / Version | `"NCFS"` (`0x4E434653`), v1 | `"NCF2"` (`0x4E434632`), v2 |
| Base offset | Sector 64 (512 B sectors) | Sector 2048 (1 MiB aligned) |
| Logical block size | 512 B (1 sector) | 4096 B (8 sectors) |
| Disk size target | ~100 KiB used (1 MiB img) | `>= 16 MiB` (scales to GiB) |
| Directory model | Flat table, 16 files max | Nested directories (`.` / `..`) |
| Max file size | 4 KiB (8 contiguous sectors) | Direct + single/double indirect (4+ MiB+) |
| Integrity | Superblock + dir + data CRC32 | Superblock + backup SB + inode/data CRC32 |

NCFS v1 MUST remain readable/mountable as a legacy fallback when the superblock at sector 64 carries `"NCFS"`, so existing `build/disk.img` images continue to boot cleanly.

### 1.2 Disk Layout (16 MiB Minimum Example)

With `BLOCK_SIZE = 4096` bytes (`8` 512-byte sectors per block) starting at LBA `2048` (1 MiB offset into the VirtIO-Blk device):

| Block Index (relative) | Count | Bytes | Region |
| --- | --- | --- | --- |
| `0` | `1` | 4 KiB | Primary Superblock (`NCF2`) |
| `1` | `1` | 4 KiB | Block Allocation Bitmap (covers up to 32,768 blocks = 128 MiB) |
| `2` | `1` | 4 KiB | Inode Allocation Bitmap (covers up to 32,768 inodes) |
| `3 .. 34` | `32` | 128 KiB | Inode Table (1024 inodes x 128 bytes/inode) |
| `35 .. 3828` | `3794` | ~14.8 MiB | Data Blocks (file contents & directory entry blocks) |
| `3829` (last block) | `1` | 4 KiB | Backup Superblock (mirror of block `0`) |

For disks larger than 16 MiB, `total_blocks` grows dynamically while keeping the same fixed metadata layout (`block_bitmap`, `inode_bitmap`, `inode_table`). Up to 128 MiB fits in a single 4 KiB block bitmap.

### 1.3 On-Disk Data Structures

All multi-byte integers are little-endian and packed. Structures must compile cleanly under strict ISO C99 freestanding flags with zero padding surprises (`_Static_assert` or compile-time array-size checks).

#### Superblock (`4096` bytes on disk, header fields below)

```c
#define NCFS2_MAGIC       0x4E434632U /* "NCF2" */
#define NCFS2_VERSION     2U
#define NCFS2_BLOCK_SIZE  4096U
#define NCFS2_BASE_SECTOR 2048U       /* 1 MiB aligned on disk */
#define NCFS2_ROOT_INO    1U          /* Inode 0 is reserved (invalid) */

typedef struct __attribute__((packed)) {
    uint32_t magic;            /* NCFS2_MAGIC */
    uint32_t version;          /* NCFS2_VERSION */
    uint32_t block_size;       /* 4096 */
    uint32_t total_blocks;     /* >= 3830 for 16 MiB */
    uint32_t total_inodes;     /* Default: 1024 */
    uint32_t free_blocks;
    uint32_t free_inodes;
    uint32_t block_bitmap_blk; /* 1 */
    uint32_t inode_bitmap_blk; /* 2 */
    uint32_t inode_table_blk;  /* 3 */
    uint32_t inode_table_blks; /* 32 */
    uint32_t data_start_blk;   /* 35 */
    uint32_t backup_sb_blk;    /* total_blocks - 1 */
    uint32_t root_ino;         /* 1 */
    uint32_t flags;            /* bit 0: clean unmount, bit 1: extents */
    uint32_t sb_crc32;         /* CRC32 of bytes [0 .. offsetof(sb_crc32)) */
    uint8_t  reserved[4032];
} ncfs2_super_t;               /* 4096 bytes */
```

#### Inode (`128` bytes, 32 inodes per 4 KiB block)

```c
#define NCFS2_TYPE_FREE    0U
#define NCFS2_TYPE_FILE    1U
#define NCFS2_TYPE_DIR     2U
#define NCFS2_DIRECT_BLKS  12U

typedef struct __attribute__((packed)) {
    uint16_t mode;             /* Type (file/dir) + rwx permission bits */
    uint16_t link_count;       /* Hard link / dir child reference count */
    uint32_t size;             /* Logical byte size (up to 4 GiB - 1) */
    uint32_t blocks_used;      /* Allocated 4 KiB data blocks */
    uint32_t ctime_sec;        /* RTC epoch seconds (best-effort) */
    uint32_t mtime_sec;
    uint32_t data_crc32;       /* CRC32 of logical payload (optional verify) */
    uint32_t direct[NCFS2_DIRECT_BLKS]; /* 12 x 4 KiB = 48 KiB direct */
    uint32_t indirect1;        /* Single indirect: 1024 x 4 KiB = 4 MiB */
    uint32_t indirect2;        /* Double indirect: 1024 x 1024 x 4 KiB = 4 GiB */
    uint32_t flags;            /* Bit 0: extent-tree node (future upgrade) */
    uint32_t inode_crc32;      /* CRC32 over bytes [0 .. 96) */
    uint8_t  pad[28];
} ncfs2_inode_t;               /* 128 bytes */
```

**Block Addressing Capacity (4 KiB blocks, `uint32_t` block IDs):**
- **Direct (`12`)**: `12 * 4 KiB = 48 KiB`
- **Single Indirect (`1024` entries)**: `4 MiB` (cumulative `4,144 KiB`)
- **Double Indirect (`1024 * 1024` entries)**: capped by `uint32_t size` (`~4 GiB`)

*Optional Extent Extension (`flags & 1`):* When contiguous runs dominate (e.g., ELF binaries, model weights), `direct[0..11]` may instead hold 3 packed 16-byte extent headers `{ uint32_t logical_blk, uint32_t phys_blk, uint32_t block_count, uint32_t reserved }` or point to an extent tree block with magic `0x45585432`.

#### Directory Entry (`64` bytes, 64 entries per 4 KiB block)

```c
#define NCFS2_NAME_MAX 56U

typedef struct __attribute__((packed)) {
    uint32_t inode;            /* 0 = unused slot */
    uint16_t rec_len;          /* Fixed 64 bytes in baseline v2 */
    uint8_t  file_type;        /* NCFS2_TYPE_FILE or NCFS2_TYPE_DIR */
    uint8_t  name_len;         /* 1 .. NCFS2_NAME_MAX - 1 */
    char     name[NCFS2_NAME_MAX]; /* NUL-terminated UTF-8/ASCII segment */
} ncfs2_dirent_t;              /* 64 bytes */
```

### 1.4 Nested Directory & Path Resolution Rules

- Root directory inode is `NCFS2_ROOT_INO (1)` and always contains `.` (`1`) and `..` (`1`).
- Every subdirectory created via `ncfs2_mkdir(path)` allocates an inode and initializes `.` (self) and `..` (parent), incrementing the parent's `link_count`.
- Path resolution (`ncfs2_lookup(path)`) splits on `'/'`, skips redundant `'/'`, enforces max path depth (`16`) and rejects empty segments, `\` or control chars `< 0x20`.
- `ncfs2_rmdir(path)` succeeds only when the directory has no entries other than `.` and `..`, and never removes `/`.
- **Crash-safety order**:
  1. Write newly allocated data blocks first.
  2. Write updated indirect blocks and inode table block.
  3. Write updated block/inode bitmaps.
  4. Update primary superblock (and backup superblock) with `flags &= ~CLEAN` before mutation and `flags |= CLEAN` + recomputed `sb_crc32` on commit.
  5. If mount sees dirty `flags` or invalid primary `sb_crc32`, attempt recovery from `backup_sb_blk` and run bitmap consistency check.

### 1.5 NCFS v2 Verification Plan

1. **Makefile target**: grow default `build/disk.img` from 1 MiB to 16 MiB (`count=16`).
2. **Host unit tests (`tests/host_tests.c`)**:
   - Format a 16 MiB in-memory block device, mount/unmount round-trip.
   - Nested directory tree: `/etc/net`, `/var/log/boot`, `/models/q16`.
   - Large file crossing direct -> single indirect (`> 48 KiB`, e.g., 128 KiB) and double indirect boundary smoke test (sparse or small check).
   - Delete + block reuse verification (confirm `free_blocks` returns to baseline).
   - Corrupted sector CRC32 detection and backup superblock recovery.
3. **QEMU E2E (`tests/qemu_e2e.py`)**:
   - Write nested files in Boot 1, cold reboot, verify contents and CRC32 in Boot 2.

---

## Part 2: Multiboot2 Linear Framebuffer Bootstrap Transition

### 2.1 Current State

- `arch/x86_64/boot.S` emits a **Multiboot1** header (`0x1BADB002`) with page-align + memory-map flags (`0x00000003`).
- `Makefile` generates `grub.cfg` with `multiboot /boot/ncos.elf`.
- Boot page tables identity-map the first **1 GiB** (`512 x 2 MiB` supervisor-only huge pages in `pd_table`).
- Display output uses legacy **VGA text mode** (`0xB8000`, 80x25) in `kernel/vga.c` mirrored to COM1 serial.

### 2.2 Target Multiboot2 Header (`arch/x86_64/boot.S`)

Replace the `.multiboot` section (8-byte aligned per Multiboot2 spec):

```asm
.set MB2_MAGIC,    0xE85250D6
.set MB2_ARCH,     0                    /* i386 protected mode entry */
.set MB2_LENGTH,   mb2_hdr_end - mb2_hdr_start
.set MB2_CHECKSUM, -(MB2_MAGIC + MB2_ARCH + MB2_LENGTH)

.section .multiboot, "a"
.align 8
mb2_hdr_start:
    .long MB2_MAGIC
    .long MB2_ARCH
    .long MB2_LENGTH
    .long MB2_CHECKSUM

    /* Information request tag (type 1): request mmap (6) + framebuffer (8) */
    .align 8
    .short 1, 0
    .long 16
    .long 6, 8

    /* Framebuffer request tag (type 5): 1024x768x32 preferred */
    .align 8
    .short 5, 1                         /* Optional flag = 1 (serial fallback ok) */
    .long 20
    .long 1024                          /* width */
    .long 768                           /* height */
    .long 32                            /* depth (bpp) */

    /* End tag (type 0) */
    .align 8
    .short 0, 0
    .long 8
mb2_hdr_end:
```

Update `grub.cfg` in `Makefile`:
```text
multiboot2 /boot/ncos.elf
```
Update `linker.ld` `.multiboot` alignment from `ALIGN(4)` to `ALIGN(8)`.

### 2.3 Parsing the Multiboot2 Boot Information Structure

In `kernel_main(uint32_t mb_magic, uint64_t mb_info)`:
- Verify `mb_magic == 0x36D76289U` (Multiboot2 bootloader magic).
- Skip the 8-byte header (`total_size`, `reserved`).
- Walk tags aligned up to 8-byte boundaries (`(size + 7U) & ~7U`) until `type == 0`:
  - **Tag type 6 (`memory map`)**: feed available RAM regions into `pmm_init`.
  - **Tag type 8 (`framebuffer info`)**: extract:
    - `uint64_t addr` (physical base of linear framebuffer)
    - `uint32_t pitch` (bytes per scanline)
    - `uint32_t width`, `uint32_t height`
    - `uint8_t bpp`, `uint8_t fb_type` (`1` = direct RGB)

### 2.4 Mapping the High-Memory LFB Address

Under QEMU/OVMF/GRUB, the PCI linear framebuffer BAR is commonly placed above 1 GiB (e.g., `0xE0000000` or `0xFD000000`, sometimes above 4 GiB). The current 1 GiB identity map does **not** cover those addresses.

**Required VMM step before calling `fb_init()`:**
1. Compute `fb_size = (uint64_t)pitch * (uint64_t)height`, round down start to 2 MiB and round up end to 2 MiB.
2. Reserve a dedicated virtual window (e.g., `0xFFFFFFFFC0000000` or an unmapped PDPT slot `pdpt[3]` at `0xC0000000..0xFFFFFFFF` / identity-map the 2 MiB pages covering `[addr, addr + fb_size)`).
3. Map each 2 MiB huge page with flags `P | RW | PS | NX | PWT` (write-through / uncached-safe until PAT write-combining is added).
4. Flush TLB for the mapped range (`invlpg` or reload `CR3`).
5. Pass the mapped virtual address to `fb_init(mapped_addr, w, h, pitch, bpp)`.

### 2.5 Console & Driver Rollout Plan

1. **Phase A (Starter — Done)**:
   - Standalone `include/fb.h` and `drivers/fb.c` (strict C99 freestanding, 8x8 ASCII font, safe no-op when uninitialized).
2. **Phase B (Bootloader + Tag Parser)**:
   - Switch `arch/x86_64/boot.S`, `linker.ld`, and `Makefile` `grub.cfg` to Multiboot2.
   - Add `kernel/mb2.c` tag parser keeping Multiboot1 compatibility behind a magic check if desired.
   - Map the LFB range in `mm/vmm.c` and call `fb_init(...)` during `kernel_main`.
3. **Phase C (Framebuffer Console Shim)**:
   - Add `fb_console.c` maintaining cursor `(col, row)`, cell grid `(width/8) x (height/8)`, and newline scrolling using `fb_draw_char` + `fb_fill_rect`.
   - Route `kputc` to `fb_console` when `fb_ready()` is true, otherwise fall back seamlessly to `vga_putc`.
   - Keep COM1 serial output active unconditionally for headless CI (`-nographic`).
4. **Phase D (Visual Polish & Verification)**:
   - Add optional RAM shadow buffer for flicker-free scrolling and dirty-rect blitting.
   - Verify boot screen via QEMU framebuffer dump (`-vga std` + monitor `screendump`) while keeping `tests/qemu_e2e.py` passing in `-nographic` mode.
