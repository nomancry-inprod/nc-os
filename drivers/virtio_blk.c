#include "ncos.h"
#include "io.h"

/* Legacy VirtIO PCI Block Device (Vendor 0x1AF4, Device 0x1001) */
#define VIRTIO_PCI_VENDOR     0x1AF4U
#define VIRTIO_PCI_DEV_BLK    0x1001U

#define VIRTIO_REG_DEV_FEAT   0x00U
#define VIRTIO_REG_GST_FEAT   0x04U
#define VIRTIO_REG_Q_ADDR     0x08U
#define VIRTIO_REG_Q_SIZE     0x0CU
#define VIRTIO_REG_Q_SEL      0x0EU
#define VIRTIO_REG_Q_NOTIFY   0x10U
#define VIRTIO_REG_STATUS     0x12U
#define VIRTIO_REG_BLK_CAP_LO 0x14U
#define VIRTIO_REG_BLK_CAP_HI 0x18U

#define VIRTIO_STATUS_ACK       0x01U
#define VIRTIO_STATUS_DRIVER    0x02U
#define VIRTIO_STATUS_DRIVER_OK 0x04U

#define VRING_DESC_F_NEXT  1U
#define VRING_DESC_F_WRITE 2U

#define VIRTIO_BLK_T_IN  0U
#define VIRTIO_BLK_T_OUT 1U

#define VQ_MAX_SIZE 256U

typedef struct __attribute__((packed)) {
    uint64_t addr;
    uint32_t len;
    uint16_t flags;
    uint16_t next;
} vring_desc_t;

typedef struct __attribute__((packed)) {
    uint16_t flags;
    uint16_t idx;
    uint16_t ring[VQ_MAX_SIZE];
} vring_avail_t;

typedef struct __attribute__((packed)) {
    uint32_t id;
    uint32_t len;
} vring_used_elem_t;

typedef struct __attribute__((packed)) {
    uint16_t          flags;
    uint16_t          idx;
    vring_used_elem_t ring[VQ_MAX_SIZE];
} vring_used_t;

typedef struct __attribute__((packed)) {
    uint32_t type;
    uint32_t reserved;
    uint64_t sector;
} virtio_blk_hdr_t;

/* 32 KiB 4 KiB-aligned static DMA ring buffer (identity-mapped in first 1 GiB) */
static uint8_t  g_vq_mem[32768] __attribute__((aligned(4096)));
static virtio_blk_hdr_t g_req_hdr __attribute__((aligned(16)));
static uint8_t  g_req_data[512]   __attribute__((aligned(16)));
static volatile uint8_t g_req_status __attribute__((aligned(16)));

static uint16_t g_io_base       = 0U;
static uint16_t g_q_size        = 0U;
static uint16_t g_last_used_idx = 0U;
static uint64_t g_capacity      = 0U;
static bool     g_blk_ready     = false;

static volatile vring_desc_t  *g_desc  = NULL;
static volatile vring_avail_t *g_avail = NULL;
static volatile vring_used_t  *g_used  = NULL;

static size_t align_up_4k(size_t n) {
    return (n + 4095U) & ~(size_t)4095U;
}

bool virtio_blk_init(void) {
    pci_device_t dev;
    uint32_t cmd;
    uint16_t qsz;
    size_t desc_bytes;
    size_t avail_bytes;
    size_t used_off;

    g_blk_ready = false;
    if (!pci_find_device(VIRTIO_PCI_VENDOR, VIRTIO_PCI_DEV_BLK, &dev)) {
        return false;
    }
    if ((dev.bar0 & 0x1U) == 0U) {
        return false; /* Expect I/O BAR0 for legacy VirtIO */
    }

    g_io_base = (uint16_t)(dev.bar0 & ~0x3U);

    /* Enable PCI I/O Space (bit 0) and Bus Master (bit 2) */
    cmd = pci_cfg_read32(dev.bus, dev.slot, dev.func, 0x04U);
    pci_cfg_write32(dev.bus, dev.slot, dev.func, 0x04U, cmd | 0x05U);

    /* Reset device, then ACK | DRIVER */
    outb((uint16_t)(g_io_base + VIRTIO_REG_STATUS), 0x00U);
    outb((uint16_t)(g_io_base + VIRTIO_REG_STATUS), VIRTIO_STATUS_ACK);
    outb((uint16_t)(g_io_base + VIRTIO_REG_STATUS),
         (uint8_t)(VIRTIO_STATUS_ACK | VIRTIO_STATUS_DRIVER));

    /* Negotiate baseline feature set (0) */
    (void)inl((uint16_t)(g_io_base + VIRTIO_REG_DEV_FEAT));
    outl((uint16_t)(g_io_base + VIRTIO_REG_GST_FEAT), 0U);

    /* Setup queue 0 */
    outw((uint16_t)(g_io_base + VIRTIO_REG_Q_SEL), 0U);
    qsz = inw((uint16_t)(g_io_base + VIRTIO_REG_Q_SIZE));
    if (qsz == 0U || qsz > VQ_MAX_SIZE) {
        return false;
    }

    g_q_size = qsz;
    kmemset(g_vq_mem, 0, sizeof(g_vq_mem));

    desc_bytes  = (size_t)qsz * sizeof(vring_desc_t);
    avail_bytes = 6U + 2U * (size_t)qsz;
    used_off    = align_up_4k(desc_bytes + avail_bytes);
    if (used_off + 6U + 8U * (size_t)qsz > sizeof(g_vq_mem)) {
        return false;
    }

    g_desc  = (volatile vring_desc_t *)(void *)&g_vq_mem[0];
    g_avail = (volatile vring_avail_t *)(void *)&g_vq_mem[desc_bytes];
    g_used  = (volatile vring_used_t *)(void *)&g_vq_mem[used_off];
    g_last_used_idx = 0U;

    outl((uint16_t)(g_io_base + VIRTIO_REG_Q_ADDR),
         (uint32_t)((uintptr_t)&g_vq_mem[0] >> 12));

    outb((uint16_t)(g_io_base + VIRTIO_REG_STATUS),
         (uint8_t)(VIRTIO_STATUS_ACK | VIRTIO_STATUS_DRIVER | VIRTIO_STATUS_DRIVER_OK));

    {
        uint32_t cap_lo = inl((uint16_t)(g_io_base + VIRTIO_REG_BLK_CAP_LO));
        uint32_t cap_hi = inl((uint16_t)(g_io_base + VIRTIO_REG_BLK_CAP_HI));
        g_capacity = ((uint64_t)cap_hi << 32) | (uint64_t)cap_lo;
    }

    g_blk_ready = (g_capacity > 0U);
    return g_blk_ready;
}

bool virtio_blk_ready(void) {
    return g_blk_ready;
}

uint64_t virtio_blk_capacity_sectors(void) {
    return g_capacity;
}

static bool virtio_blk_io(uint64_t sector, bool is_write, uint8_t *buf) {
    uint32_t spin = 0U;
    uint16_t avail_idx;

    if (!g_blk_ready || !buf || sector >= g_capacity) {
        return false;
    }

    g_req_hdr.type     = is_write ? VIRTIO_BLK_T_OUT : VIRTIO_BLK_T_IN;
    g_req_hdr.reserved = 0U;
    g_req_hdr.sector   = sector;
    g_req_status       = 0xFFU;

    if (is_write) {
        kmemcpy(g_req_data, buf, 512U);
    } else {
        kmemset(g_req_data, 0, 512U);
    }

    /* 3-descriptor chain: header -> 512B sector -> 1B status */
    g_desc[0].addr  = (uint64_t)(uintptr_t)&g_req_hdr;
    g_desc[0].len   = (uint32_t)sizeof(virtio_blk_hdr_t);
    g_desc[0].flags = VRING_DESC_F_NEXT;
    g_desc[0].next  = 1U;

    g_desc[1].addr  = (uint64_t)(uintptr_t)&g_req_data[0];
    g_desc[1].len   = 512U;
    g_desc[1].flags = (uint16_t)(VRING_DESC_F_NEXT | (is_write ? 0U : VRING_DESC_F_WRITE));
    g_desc[1].next  = 2U;

    g_desc[2].addr  = (uint64_t)(uintptr_t)&g_req_status;
    g_desc[2].len   = 1U;
    g_desc[2].flags = VRING_DESC_F_WRITE;
    g_desc[2].next  = 0U;

    avail_idx = g_avail->idx;
    g_avail->ring[avail_idx % g_q_size] = 0U;
    cpu_mb();
    g_avail->idx = (uint16_t)(avail_idx + 1U);
    cpu_mb();

    outw((uint16_t)(g_io_base + VIRTIO_REG_Q_NOTIFY), 0U);

    while (g_used->idx == g_last_used_idx) {
        spin++;
        if (spin > 50000000U) {
            return false;
        }
    }
    cpu_mb();
    g_last_used_idx = g_used->idx;

    if (g_req_status != 0x00U) {
        return false;
    }
    if (!is_write) {
        kmemcpy(buf, g_req_data, 512U);
    }
    return true;
}

bool virtio_blk_read_sector(uint64_t sector, uint8_t out_buf[512]) {
    return virtio_blk_io(sector, false, out_buf);
}

bool virtio_blk_write_sector(uint64_t sector, const uint8_t in_buf[512]) {
    uint8_t tmp[512];
    if (!in_buf) {
        return false;
    }
    kmemcpy(tmp, in_buf, 512U);
    return virtio_blk_io(sector, true, tmp);
}
